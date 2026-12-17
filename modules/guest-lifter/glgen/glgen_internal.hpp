// guest-lifter C++ generator internals: the lifter, simd_c and NSO interfaces (port of guestlifter/lifter.py,
// simd_c.py, nso.py).
//
// Vendored from LASRecomp runtime/gen/gen_internal.hpp at 3dcde482 (PR #861), Copyright (c) 2026 Peiikai, MIT License
// (see tools/guest-lifter/LICENSE and cpp/NOTICE): the interface of the three vendored files (lifter.cpp, simd_c.cpp,
// nso.cpp). Modified for guest-lifter (owner 11-20): namespace glgen, the game-version / patch / Module parts dropped
// (gen.cpp is our own driver), Nso::gnu_hash_count added; step 3 of the rewrite (11-21): the Lifter's integer decode
// and print moved to a64/decode.cpp and emit/int.cpp (the register text helpers below are defined there).
//
// A change that is meant to keep the generated C must keep it byte for byte: glgen's own output is the oracle (tools/glgen-corpus.sh: base vs tip, every output file compared).
#pragma once

#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace glgen {

// lifter.Unsupported: an encoding the lifter does not handle (the instruction becomes a trap)
struct Unsupported : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Anything else that stops the generator (bad input, a patch whose instruction does not match).
struct GenError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Cpu struct offsets (must match runtime/cpu.h)
constexpr int OFF_X = 0, OFF_SP = 256, OFF_PC = 264, OFF_NZCV = 272, OFF_V = 512;

extern const char *const COND_NAMES[16];
extern const int SCRATCH[9];
// The NZCV temp of an asm batch (both emitters): x16 when no batch operand (guest register or constant) is mapped to
// x16, else x8, which is never in SCRATCH, so a batch with all nine scratch registers and flags still has its own temp.
// xs: the scratch registers the batch maps (bit s = xs).
int asm_flags_reg(uint32_t xs);

// lifter.CANON / WINDOW / DYN_BASE (--dyn-base). Per thread: setup runs the sdk and main generators side by side.
constexpr uint64_t CANON = 0x7000000000ull;
constexpr uint64_t WINDOW = 0x320000000ull;
extern thread_local bool DYN_BASE;

constexpr uint64_t bits(uint64_t w, int lo, int n) { return (w >> lo) & (n >= 64 ? ~0ull : ((1ull << n) - 1)); }
constexpr int64_t sext(uint64_t v, int n) {
    return (v & (1ull << (n - 1))) ? (int64_t)v - (int64_t)(1ull << n) : (int64_t)v;
}
constexpr uint64_t ones(int n) { return n >= 64 ? ~0ull : ((1ull << n) - 1); }

// ---------------------------------------------------------------- text helpers (Python f-string pieces)

inline std::string D(int64_t v) { return std::to_string(v); }  // {v} of a Python int
std::string hexs(uint64_t v);                                    // f'{v:x}'
std::string hx(uint64_t v);                                      // lifter.hx: 0x..ull
std::string hx_signed(int64_t v);                                // hx() of a value that may be negative
std::string gaddr(uint64_t v);                                   // lifter.gaddr
std::string hex08(uint32_t v);                                   // f'{v:08x}'

namespace detail {
inline void app(std::string &s, const std::string &v) { s += v; }
inline void app(std::string &s, const char *v) { s += v; }
inline void app(std::string &s, char v) { s += v; }
inline void app(std::string &s, int v) { s += std::to_string(v); }
inline void app(std::string &s, unsigned v) { s += std::to_string(v); }
inline void app(std::string &s, long v) { s += std::to_string(v); }
inline void app(std::string &s, unsigned long v) { s += std::to_string(v); }
inline void app(std::string &s, long long v) { s += std::to_string(v); }
inline void app(std::string &s, unsigned long long v) { s += std::to_string(v); }
}  // namespace detail

// Concatenate strings and integers (integers in decimal, as in an f-string).
template <class... A> std::string cat(const A &...a) {
    std::string s;
    (detail::app(s, a), ...);
    return s;
}

std::string join(std::span<const std::string> v, const std::string &sep);

// ---------------------------------------------------------------- CWriter: register text (design 1.3)

// The register policy at emit: the form the guest register state takes in the printed C. Mem: the Cpu struct
// (c->x[3], c->sp, c->nzcv, COND_EQ(c), adds64(c, ...)). Local: C locals of a register-local function (x3, sp_,
// nzcv, LCOND_EQ(nzcv), l_adds64(&nzcv, ...)); --regs lazy and strict print the same instruction text (they differ in
// the stores and loads around calls, which reglocal prints). Every register name in an instruction's C comes from
// here, so one lift prints the form the function needs (no rewriting of printed text).
class CWriter {
  public:
    enum Form : uint8_t { Mem, Local };
    explicit constexpr CWriter(Form f) : form_(f) {}
    static const CWriter &mem();
    static const CWriter &local();
    bool is_local() const { return form_ == Local; }

    std::string X(int r) const;   // source x<r>; register 31 is zr (0ull)
    std::string XS(int r) const;  // source x<r>; register 31 is sp
    std::string W(int r) const;   // (uint32_t) of X
    std::string WS(int r) const;  // (uint32_t) of XS
    std::string R(int sf, int r, bool sp = false) const;
    std::string xd(int r) const;  // destination x<r>; register 31 is sp
    // statement writing expr to Rd (zero-extending 32-bit results); register 31 is sp when sp, else expr is dropped
    std::string set_reg(int sf, int r, const std::string &expr, bool sp = false) const;
    std::string extend_expr(int r, int option, int shift) const;
    std::string cond_expr(int cond) const;          // condition 14/15 (al/nv): "1"
    std::string flagfn(const std::string &fn) const;  // a flag helper's call up to its operands: "adds64(c, "
    const char *nzcv() const { return form_ == Local ? "nzcv" : "c->nzcv"; }
    std::string vslot(int v) const;  // V register v as reglocal names it (Mem: c->v[v], Local: v<v>)

  private:
    Form form_;
};

std::string shift_expr(int sf, const std::string &val, int typ, int amt);

// ---------------------------------------------------------------- lifted instructions

constexpr int GPR_SP = 32;  // lifter AsmInsn.gprs: 'sp'

// lifter.AsmInsn: an FP/SIMD instruction passed through as inline asm. The counts are bounded by the encodings: at
// most 3 general registers (CRC32: Rd, Rn, Rm) and one constant (a literal load's address).
struct AsmInsn {
    struct Gpr {
        uint8_t pos, reg;  // bit position in the word; guest x0-x30 or GPR_SP
    };
    uint32_t word = 0;
    uint32_t vregs = 0;  // V registers named (bit v)
    Gpr gprs[4] = {};
    uint8_t ngprs = 0;
    bool flags = false;
    bool has_const = false;   // a constant loaded into scratch, at bit const_pos
    uint8_t const_pos = 0;
    uint64_t const_val = 0;
    void add_gpr(int pos, int reg) { gprs[ngprs++] = {(uint8_t)pos, (uint8_t)reg}; }
    const Gpr *begin() const { return gprs; }  // (the general operands, in order)
    const Gpr *end() const { return gprs + ngprs; }
};

// The FP/SIMD asm form of a word a64::decode files as Op::Simd (sub: ir::Crc, ir::SimdLdSt or data processing):
// throws Unsupported where the asm form has none. --simd asm lifts with it; --vlocal under --simd c reads V operands
// from it (one function for both, no second Lifter).
AsmInsn simd_asm(uint32_t w, uint64_t pc, int sub);

// The general registers and flags the C of one FP/SIMD instruction (--simd c) reads and writes, recorded by SimdC as
// it prints them: bit n = x<n> (0-30), bit 31 = sp, reglocal's order.
struct SimdFx {
    uint64_t use = 0, def = 0;
    bool flags_use = false, flags_def = false;
};

enum class Kind { op, asm_, b, bcond, bl, blr, br, ret, trap };

// lifter.Insn. target is an int (b/bcond/bl: target_int) or a register expression (blr/br: target_expr).
struct Insn {
    Kind kind = Kind::op;
    std::string code;
    bool has_int_target = false;
    uint64_t target = 0;
    std::string target_expr;
    std::string cond;
    AsmInsn asm_;  // (kind asm_)
    SimdFx fx;     // (an FP/SIMD op under --simd c)

    static Insn op(std::string code) {
        Insn i;
        i.kind = Kind::op;
        i.code = std::move(code);
        return i;
    }
    static Insn trap(std::string code) {
        Insn i;
        i.kind = Kind::trap;
        i.code = std::move(code);
        return i;
    }
    static Insn jump(Kind k, uint64_t t, std::string cond = {}) {
        Insn i;
        i.kind = k;
        i.has_int_target = true;
        i.target = t;
        i.cond = std::move(cond);
        return i;
    }
    static Insn reg(Kind k, std::string expr) {
        Insn i;
        i.kind = k;
        i.target_expr = std::move(expr);
        return i;
    }
    static Insn as(AsmInsn a) {
        Insn i;
        i.kind = Kind::asm_;
        i.asm_ = a;
        return i;
    }
    // C for the target, as Python's f'{ins.target}' prints it
    std::string target_text() const { return has_int_target ? D((int64_t)target) : target_expr; }
};

std::string emit_asm_batch(const std::vector<const AsmInsn *> &batch);

// The scratch registers an asm batch uses so far (emit_asm_batch's limit, counted instead of printing the batch)
struct AsmScratch {
    uint64_t mapped = 0;  // guest registers mapped (bit g; GPR_SP = bit 32)
    int n = 0;            // scratch registers taken (mapped registers + constants)
    bool add(const AsmInsn &a);  // false: a does not fit (the state is unchanged)
};

// simd_c.SimdC: FP/SIMD lowered to portable C (runtime/simd.h). Its state is the writer of the register text and
// the effects of what it printed (one SimdC per lift): every general register, sp and NZCV goes through the
// wrappers below, which print it and record it in fx.
class SimdC {
  public:
    explicit SimdC(const CWriter &cw) : cw(cw) {}
    std::string dp(uint32_t w, uint64_t pc);
    std::string ldst(uint32_t w, uint64_t pc);
    std::string crc(uint32_t w);
    SimdFx fx;

  private:
    const CWriter &cw;
    void use(int r, bool sp) {
        if (r != 31) fx.use |= 1ull << r;
        else if (sp) fx.use |= 1ull << 31;
    }
    std::string X(int r) { return use(r, false), cw.X(r); }
    std::string XS(int r) { return use(r, true), cw.XS(r); }
    std::string W(int r) { return use(r, false), cw.W(r); }
    std::string xd(int r) {  // destination; register 31 is sp
        fx.def |= 1ull << r;
        return cw.xd(r);
    }
    std::string set_reg(int sf, int r, const std::string &e) {
        if (r != 31) fx.def |= 1ull << r;
        return cw.set_reg(sf, r, e);
    }
    std::string extend_expr(int r, int option, int shift) { return use(r, false), cw.extend_expr(r, option, shift); }
    std::string cond(int c) {
        if (c < 14) fx.flags_use = true;
        return cw.cond_expr(c);
    }
    const char *nzcv_def() {
        fx.flags_def = true;
        return cw.nzcv();
    }
    std::string crypto_aes(uint32_t w);
    std::string crypto_sha3(uint32_t w);
    std::string crypto_sha2(uint32_t w);
    std::string scalar_copy(uint32_t w);
    std::string copy(uint32_t w);
    std::string permute(uint32_t w);
    std::string ext(uint32_t w);
    std::string tbl(uint32_t w);
    std::string three_same(uint32_t w, bool scalar = false);
    std::string three_same_scalar(int U, int sz, int opc, int d, int n, int m);
    std::string three_same_fp(uint32_t w, bool scalar);
    std::string three_diff(uint32_t w, bool scalar = false);
    std::string misc2(uint32_t w, bool scalar = false);
    std::string misc2_scalar(int U, int sz, int opc, int d, int n);
    std::string misc2_fp(uint32_t w, bool scalar);
    std::string across(uint32_t w);
    std::string scalar_pairwise(uint32_t w);
    std::string modimm(uint32_t w);
    std::string shift_imm(uint32_t w, bool scalar = false);
    std::string indexed(uint32_t w, bool scalar = false);
    std::string fp_dp3(uint32_t w);
    std::string fp_dp2(uint32_t w);
    std::string fp_dp1(uint32_t w);
    std::string fp_cmp(uint32_t w);
    std::string fp_ccmp(uint32_t w);
    std::string fp_csel(uint32_t w);
    std::string fp_imm(uint32_t w);
    std::string fp_fixed(uint32_t w);
    std::string fp_int(uint32_t w);
    std::string ldst_pair(uint32_t w);
    std::string ldst_reg(uint32_t w);
    std::string ldst_struct(uint32_t w);
};

// lifter.Lifter
class Lifter {
  public:
    Lifter(uint64_t base, const std::string &simd);
    // the instruction in C, its registers in cw's form
    Insn lift(uint32_t w, uint64_t pc, const CWriter &cw = CWriter::mem()) const;
    bool simd_c() const { return sc; }

  private:
    [[maybe_unused]] uint64_t base;  // (the module's load address; lifter.py keeps it too)
    bool sc = false;                 // --simd c
};

// ---------------------------------------------------------------- NSO (nso.py)

constexpr uint32_t R_AARCH64_RELATIVE = 1027;

struct NsoSym {
    std::string name;
    uint8_t info;
    uint16_t shndx;
    uint64_t value, size;
};

struct NsoReloc {
    uint64_t off;
    uint32_t type, sym;
    int64_t add;
};

class Nso {
  public:
    explicit Nso(const std::string &path);
    Nso() = default;  // (an empty module: glgen lift-block lifts loose words)
    std::string build_id;  // hex, trailing zero bytes stripped
    std::pair<uint64_t, uint64_t> text, rodata, data;
    uint64_t bss_size = 0, size = 0;
    std::vector<uint8_t> image;
    uint64_t dynamic = 0, eh_start = 0, eh_end = 0, bss_start = 0, bss_end = 0, module_obj = 0;  // MOD0
    std::map<uint64_t, uint64_t> dyn;  // the dynamic table (the first entry of a tag wins)
    std::vector<NsoSym> syms;
    std::vector<NsoReloc> relocs;
    uint32_t u32(uint64_t off) const;
    uint64_t u64(uint64_t off) const;
    std::string cstr(uint64_t off) const;
    int64_t gnu_hash_count(uint64_t off) const;
};

// Decode one LZ4 block (nso.py: lz4.block.decompress). Throws GenError on malformed input.
std::vector<uint8_t> lz4_block_decompress(const uint8_t *src, size_t n, size_t out_size);

// analyze.eh_frame_functions
std::vector<int64_t> eh_frame_functions(const Nso &n);

}  // namespace glgen
