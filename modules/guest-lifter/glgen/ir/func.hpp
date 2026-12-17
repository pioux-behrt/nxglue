// glgen IR: one guest function as blocks (lifter stage S3.1, research/lifter-s3-plan-20261211.md).
// SPDX-License-Identifier: MIT. guest-lifter's own code.
//
// A Func is built once per function (ir/cfg.cpp: from the lifted kind and target of each instruction, ir::effects of its
// decode, the FP/SIMD operands, and the function's jump tables) and is read by every register-local analysis: the
// nonabi questions (rl_abi), the IPA masks, the regcall plan and rl_emit (reglocal.cpp), so a function is analysed once.
// It holds no C text: rl_emit lifts each instruction's text again as it prints it.
//
// Instructions are kept in address order (index i), each with its own effects. Blocks are runs of instructions with one
// entry and one exit, and each block carries its own pc (instructions of a block sit at pc + 4k), so a block may come
// from another function's code. A block ends at a branch, a jump, a return, a trap, a call (bl / blr) and an SVC, so
// every call or exit node of the analyses is the last instruction of its block, and the instructions before it compose
// into one use/def pair. Register sets are the 64-bit MREGS layout (x0-x30 = bits 0-30, sp = bit 31, v0-v31 = bits
// 32-63); NZCV is one flag bit (ir::effects reads and writes the flags as a unit) and FPCR writes are one bit.
#pragma once

#include "../glgen_internal.hpp"
#include "inst.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace glgen {
struct RlModule;
struct RlOpts;
struct Table;
using JTables = std::map<uint64_t, Table>;
}  // namespace glgen

namespace glgen::ir {

// per-instruction flag bits (FIns::fl)
enum : uint16_t {
    F_SAVE = 1 << 0,     // a 64-bit store of x registers to [sp] (the callee-saved spill)
    F_FUSE = 1 << 1,     // reads NZCV
    F_FDEF = 1 << 2,     // may write NZCV
    F_SVC = 1 << 3,      // rt_svc (all state through the Cpu struct)
    F_CTL = 1 << 4,      // writes under a condition (CCMP / CCMN): out of the must-defs
    F_VREF = 1 << 5,     // FP/SIMD C that touches V state
    F_VOP = 1 << 6,      // its V operands are known (--vlocal: from the asm form)
    F_FPCRW = 1 << 7,    // an MSR FPCR
    F_ALL = 1 << 8,      // a br whose table is 'all' (any instruction of the function may follow)
    F_VSTRUCT = 1 << 9,  // the IPA view: V state touched with no V operands known (uses and defs every V register)
};

struct FIns {           // 32 bytes
    uint64_t use, def;  // registers read / written (the emit view; F_VSTRUCT adds every V register for the IPA)
    uint64_t target;    // b / b.cond / bl: the target
    Kind kind;
    uint16_t fl;
};

struct Block {
    uint64_t pc;               // the first instruction's address (instruction first + k sits at pc + 4k)
    uint32_t first, n;         // the instructions [first, first + n) of Func::ins
    uint32_t s0, ns, p0, np;   // successors / predecessors: Func::succ_e[s0, s0 + ns), Func::pred_e[p0, p0 + np)
    uint64_t gen, kill;        // the IPA view over the block: upward-exposed reads, writes
    uint64_t mdef;             // the IPA must-write view: x0..x(ret_x - 1) written unconditionally in the block
    uint32_t last() const { return first + n - 1; }
};

struct Func {
    uint64_t entry = 0, end = 0;
    std::vector<FIns> ins;           // in address order
    std::vector<Block> blocks;       // in address order; block 0 starts at the entry
    std::vector<uint32_t> succ_e, pred_e, all_preds;  // (all_preds: blocks ending in a F_ALL br, which reach every block)
    std::vector<uint32_t> block_of;  // instruction -> its block
    uint64_t vdefs = 0;              // V registers surely written (--vlocal)
    uint64_t refs = 0, alldefs = 0;  // every register named / written (emit view)
    uint64_t ipa_wbase = 0;          // the IPA may-write base: every write (IPA view), plus x30 if the function calls
    uint64_t vsaved = 0;             // v8-v15 stored with base sp (callee-saved FP spills)
    bool full = false;               // an SVC or a jump table: strict register sync
    bool vlocal = false;             // --vlocal applies (V state is never touched where the decode sees none)
    bool any_vop = false;
    bool any_all = false;            // some br has an 'all' table
    bool falls_off = false;          // the last instruction does not end the flow (the code after `end` follows)

    size_t n() const { return ins.size(); }
    uint64_t pc(uint32_t i) const {
        const Block &b = blocks[block_of[i]];
        return b.pc + 4 * (uint64_t)(i - b.first);
    }
    bool inside(uint64_t t) const { return entry <= t && t < end; }
    std::span<const uint32_t> succ(const Block &b) const { return {succ_e.data() + b.s0, b.ns}; }
    std::span<const uint32_t> preds(const Block &b) const { return {pred_e.data() + b.p0, b.np}; }
    uint64_t ipa_use(uint32_t i) const { return ins[i].use | (ins[i].fl & F_VSTRUCT ? ~0xFFFFFFFFull : 0); }
    uint64_t ipa_def(uint32_t i) const { return ins[i].def | (ins[i].fl & F_VSTRUCT ? ~0xFFFFFFFFull : 0); }
};

// ir/cfg.cpp: the Func of [entry, end) (o.vlocal, o.ret_x and the lifter's form come from the module and options)
Func build_func(const RlModule &m, const RlOpts &o, uint64_t entry, uint64_t end, const JTables &tables);

// Operands of an asm-form instruction (--simd asm, --vlocal), shared by build_func and reglocal's asm batches.
bool asm_is_mem(uint32_t w);
// V registers (masks of V numbers): read, written, read and written
void asm_v_du(const AsmInsn &a, uint32_t &u, uint32_t &d, uint32_t &io);
struct GDu {
    int g, pos;
    bool use, def;
};
// general operands: (guest register or GPR_SP, bit position, read, written)
std::vector<GDu> asm_g_du(const AsmInsn &a);

// ---- ir/live.cpp: the analyses over a Func, at block granularity (each gives what the per-instruction form gave)

// A call or exit node at a block's last instruction, as the IPA sees it: 'c' a direct call to a local function,
// 't' a direct tail to t, 'u' an unknown callee (blr, br, svc, a call or tail to a non-local function), 'x' a trap or
// the end of the text, 'r' a return (exits only).
struct Node {
    char k = 0;
    uint64_t t = 0;
};
struct Term {
    Node n1, n2;  // liveness nodes: the first, then (n2) the fall-through out of the function's end
    Node e1, e2;  // exits (the must-write and the result-demand passes)
};
// The Term of every block (is_local: the IPA's set of local functions; text_hi: the end of the text)
template <class IsLocal> std::vector<Term> terms(const Func &f, IsLocal is_local, uint64_t text_hi);

// Forward may-analysis: registers written since the Cpu struct last held them, at every instruction ({false, _}: not
// reached from the entry). kills: what a call without a site record clears; sites: bl instruction -> (touch, written,
// the call's store set), the masked form of the call.
struct DirtySite {
    uint32_t i;
    uint64_t touch, written, stores;
};
std::vector<std::pair<bool, uint64_t>> dirty_in(const Func &f, uint64_t kills, std::span<const DirtySite> sites);

// The nonabi questions of gen.main: a temporary (x9-x17, or x19-x28 unsaved) read before it is written; a callee-saved
// register written without a save; the callees whose x8-x17 / NZCV results are read after their call.
bool exposed_temps(const Func &f);
bool clobbered_callee(const Func &f);
std::vector<uint64_t> result_temp_calls(const Func &f);

// The out-set of block b: the union of its successors' live-in ('all' blocks: of every block)
inline uint64_t block_out(const Func &f, const std::vector<uint64_t> &in, uint32_t b) {
    uint64_t out = 0;
    for (uint32_t s : f.succ(f.blocks[b])) out |= in[s];
    if (f.ins[f.blocks[b].last()].fl & F_ALL)
        for (uint64_t v : in) out |= v;
    return out;
}

// Backward liveness at block granularity, the least fixpoint: in[b] = gen(b) | (xfer(b, out(b)) & ~kill(b)), where
// xfer is what the node at the block's last instruction makes of its live-out (identity for a block without one).
template <class Gen, class Kill, class Xfer>
void live_blocks(const Func &f, std::vector<uint64_t> &in, Gen gen, Kill kill, Xfer xfer) {
    const size_t nb = f.blocks.size();
    in.assign(nb, 0);
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t b = nb; b-- > 0;) {
            uint64_t nw = gen(b) | (xfer(b, block_out(f, in, (uint32_t)b)) & ~kill(b));
            if (nw != in[b]) in[b] = nw, changed = true;
        }
    }
}
// the same over the IPA view (Block::gen / kill)
template <class Xfer> void live_blocks(const Func &f, std::vector<uint64_t> &in, Xfer xfer) {
    live_blocks(
        f, in, [&](size_t b) { return f.blocks[b].gen; }, [&](size_t b) { return f.blocks[b].kill; }, xfer);
}

template <class IsLocal> std::vector<Term> terms(const Func &f, IsLocal is_local, uint64_t text_hi) {
    std::vector<Term> T(f.blocks.size());
    auto loc = [&](uint64_t t, char k) { return is_local(t) ? Node{k, t} : Node{'u', 0}; };
    for (size_t b = 0; b < f.blocks.size(); b++) {
        const uint32_t i = f.blocks[b].last();
        const FIns &in = f.ins[i];
        Term &t = T[b];
        switch (in.kind) {
        case Kind::op:
            if (in.fl & F_SVC) t.n1 = {'u', 0};
            break;
        case Kind::trap: t.n1 = {'x', 0}; break;
        case Kind::bl: t.n1 = loc(in.target, 'c'); break;
        case Kind::blr: t.n1 = {'u', 0}; break;
        case Kind::br: t.n1 = {'u', 0}, t.e1 = {'u', 0}; break;
        case Kind::ret: t.e1 = {'r', 0}; break;
        case Kind::b:
        case Kind::bcond:
            if (!f.inside(in.target)) t.n1 = t.e1 = loc(in.target, 't');
            break;
        default: break;
        }
        if (i + 1 == f.n() && f.falls_off) {  // (the fall-through out of the end: a tail to the next function)
            Node nx = f.end >= text_hi ? Node{'x', 0} : loc(f.end, 't');
            (t.n1.k ? t.n2 : t.n1) = nx;
            if (f.end < text_hi) (t.e1.k ? t.e2 : t.e1) = nx;
        }
    }
    return T;
}

}  // namespace glgen::ir
