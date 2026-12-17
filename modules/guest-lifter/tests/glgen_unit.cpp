// tests/glgen_unit.cpp: unit tests of the generator's parts, no Python (glgen rewrite step 2). SPDX-License-Identifier: MIT
// Hand-written AArch64 words only, no game bytes. make test-native builds and runs it (build/glgen-unit).
//   jtemu      the jump-table interpreter: FMOV (scalar, immediate) stores exact constants; FMADD / FMSUB in a table's
//              guard window step through; a reserved FP 3-source type stops with EmuError
//   lift_elem  by-element FP/SIMD: where the lane index is H:L:M (16-bit integer and FP16 lanes, FMLAL/FMLSL(2), BFMLAL)
//              Rm is v0-v15; where it is H:L or H (32/64-bit lanes, BFDOT, FCMLA, (SU|US|S|U)DOT) Rm is M:Rm (ddebc64,
//              fp16-elem-rm); no phantom V operands from bits 14:10 or 20:16 where they are no register (powf-a64)
//   regcall    the regcall stage-A plan (reglocal.cpp regcall_plan, analysis only): the tail rule (indirect br, tail to
//              a demoted function, tail out of the text), exact vs trust argument masks across a blr, the RD result
//              demand through a bl, WIDE_IND, and a --regcall-exact function keeping its exact mask
//   asmflags   asm_flags_reg: an asm batch whose 8th operand is on x16 takes x8 for NZCV in both emitters (struct form
//              emit_asm_batch, register-local rl_emit); 7 operands + flags keep x16, the struct text equal to main's
//   expected   glgen::Expected (expected.hpp): std::expected where the library has it, else the own class; the
//              build/glgen-unit-shim arm compiles everything with GLGEN_EXPECTED_SHIM=1 (the g++ 11 container's branch)
#include "gen_parts.hpp"
#include "expected.hpp"
#include "jtemu.hpp"

#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <set>
#include <vector>

using namespace glgen;

// (reglocal.cpp's rl_emit names functions through names.cpp, which the unit binary does not link; the plan test never emits)
std::string glgen::fname(uint64_t a) { return "f_" + hexs(a); }
bool glgen::is_setjmp_fn(uint64_t) { return false; }  // (no guest names here)

static int fails = 0, oks = 0;
#define CHECK(cond, ...)                                                   \
    do {                                                                   \
        if (cond) oks++;                                                   \
        else {                                                             \
            fails++;                                                       \
            printf("glgen_unit: FAIL %s:%d: ", __FILE__, __LINE__);        \
            printf(__VA_ARGS__);                                           \
            printf("\n");                                                  \
        }                                                                  \
    } while (0)

static const uint64_t CODE = 0x10000, STACK = 0x80000;

static void load(Emu &e, const std::vector<uint32_t> &words, const std::vector<uint8_t> &data = {}) {
    std::vector<uint8_t> b(words.size() * 4);
    memcpy(b.data(), words.data(), b.size());
    b.insert(b.end(), data.begin(), data.end());
    e.mem_map(CODE, 0x1000);
    e.mem_write(CODE, b.data(), b.size());
}

static void run_to(Emu &e, uint64_t until, int steps = 64) {
    uint64_t pc = CODE;
    for (int i = 0; i < steps && pc != until; i++) {
        e.emu_start(pc, 0, 1);
        pc = e.reg_read(Emu::PC);
    }
}

static void test_fmov_imm_stored() {
    std::vector<uint32_t> w = {
        0x1E2C1000,  // fmov s0, #0.5
        0xBD0023E0,  // str  s0, [sp, #0x20]
        0xB94023E8,  // ldr  w8, [sp, #0x20]
        0x1E7E1001,  // fmov d1, #-1.0
        0xFD0017E1,  // str  d1, [sp, #0x28]
        0xF94017E9,  // ldr  x9, [sp, #0x28]
        0x1EEE1002,  // fmov h2, #1.0
        0x7D0063E2,  // str  h2, [sp, #0x30]
        0x794063EA,  // ldrh w10, [sp, #0x30]
        0x1E2FD003,  // fmov s3, #1.875 (imm8 0x7e)
        0x1E260064,  // fmov w4, s3
    };
    Emu e;
    load(e, w);
    e.mem_map(STACK, 0x1000);
    e.reg_write(Emu::SP, STACK + 0x800);
    run_to(e, CODE + 4 * w.size());
    CHECK(e.reg_read(8) == 0x3F000000, "fmov s: %llx", (unsigned long long)e.reg_read(8));
    CHECK(e.reg_read(9) == 0xBFF0000000000000ull, "fmov d: %llx", (unsigned long long)e.reg_read(9));
    CHECK(e.reg_read(10) == 0x3C00, "fmov h: %llx", (unsigned long long)e.reg_read(10));
    CHECK(e.reg_read(4) == 0x3FF00000, "fmov s 1.875: %llx", (unsigned long long)e.reg_read(4));
}

static void test_fmadd_in_table_window() {
    // cmp w0, #3 ; b.hi out ; fmadd ; fmsub ; adr x9, table ; ldrsw x8, [x9, x0, lsl #2] ; add x8, x8, x9 ; br x8
    std::vector<uint32_t> w = {0x71000C1F, 0x540000E8, 0x1F020020, 0x1F459883, 0x10000189, 0xB8A07928, 0x8B090108, 0xD61F0100};
    for (int i = 0; i < 8; i++) w.push_back(0xD503201F);  // nop
    const int32_t table[4] = {-0x40, -0x3C, -0x38, -0x30};  // at 0x40: targets 0x00, 0x04, 0x08, 0x10
    std::vector<uint8_t> t((const uint8_t *)table, (const uint8_t *)table + sizeof table);
    const uint64_t want[4] = {0x00, 0x04, 0x08, 0x10};
    for (int i = 0; i < 4; i++) {
        Emu e;
        load(e, w, t);
        e.reg_write(0, (uint64_t)i);
        run_to(e, CODE + 0x1C, 1000);
        CHECK(e.reg_read(8) - CODE == want[i], "table index %d: %llx", i, (unsigned long long)(e.reg_read(8) - CODE));
    }
}

static void test_fmadd_reserved_ptype() {
    Emu e;
    load(e, {0x1F820020});  // ptype 10: unallocated
    e.mem_map(STACK, 0x1000);
    bool stopped = false;
    try {
        e.emu_start(CODE, 0, 1);
    } catch (const EmuError &) {
        stopped = true;
    }
    CHECK(stopped, "reserved FP 3-source ran");
}

static void test_lift_elem() {
    const uint64_t BASE = 0x7100000000ull;
    Lifter lif(BASE, "asm");
    auto check = [&](const char *name, uint32_t w, std::initializer_list<int> want, std::initializer_list<int> absent) {
        Insn i = lif.lift(w, BASE);
        CHECK(i.kind == Kind::asm_, "%s: %08x not the asm form", name, w);
        if (i.kind != Kind::asm_) return;
        const uint32_t got = i.asm_.vregs;
        bool ok = true;
        for (int v : want) ok &= (got >> v & 1) == 1;
        for (int v : absent) ok &= (got >> v & 1) == 0;
        CHECK(ok, "%s: %08x V regs wrong", name, w);
    };
    for (uint32_t m = 0; m < 2; m++) {  // MUL Vd.8H, Vn.8H, Vm.H[idx] (size 01): M = bit 20 is an index bit
        check("MUL .8h", 0x4F408000 | (m << 20) | (2 << 16) | (1 << 5) | 0, {0, 1, 2}, {18});
        check("SQDMULH h", 0x5F40C000 | (m << 20) | (3 << 16) | (4 << 5) | 5, {5, 4, 3}, {19});  // scalar, size 01
    }
    check("MUL .4s M=1", 0x4F808000 | (1 << 20) | (2 << 16) | (1 << 5) | 0, {0, 1, 18}, {});  // size 10: v16-v31 valid

    // Every "x indexed element" form (fp16-elem-rm): index H:L:M -> Rm is v0-v15 (M never selects v16-v31);
    // index H:L or H -> Rm is M:Rm. Each at the index edges 0 and max, Rm 15 with M set (v31 if misread).
    // vec: 0 Q=1 U 01111 size L M Rm opc H 0 Rn=1 Rd=0; sca: 01 U 11111 size L M Rm opc H 0 Rn=1 Rd=0
    auto vec = [](int U, int sz, int opc, int L, int M, int H, int rm) -> uint32_t {
        return 0x4F000000u | (uint32_t)U << 29 | (uint32_t)sz << 22 | (uint32_t)L << 21 | (uint32_t)M << 20 |
               (uint32_t)(rm & 15) << 16 | (uint32_t)opc << 12 | (uint32_t)H << 11 | 1u << 5;
    };
    auto sca = [&](int U, int sz, int opc, int L, int M, int H, int rm) { return vec(U, sz, opc, L, M, H, rm) | 0x10000000u; };
    struct F { const char *name; int U, sz, opc; bool scalar_ok; };
    const F rm4[] = {  // index H:L:M, Rm v0-v15
        {"FMLA .8h", 0, 0, 1, true},    {"FMLS .8h", 0, 0, 5, true},      {"FMUL .8h", 0, 0, 9, true},
        {"FMULX .8h", 1, 0, 9, true},   {"FMLAL .4s", 0, 2, 0, false},    {"FMLSL .4s", 0, 2, 4, false},
        {"FMLAL2 .4s", 1, 2, 8, false}, {"FMLSL2 .4s", 1, 2, 12, false},  {"BFMLALT", 0, 3, 15, false},
        {"MLA .8h", 1, 1, 0, false},    {"SQDMULH .8h", 0, 1, 12, true},  {"SQRDMLAH .8h", 1, 1, 13, true},
        {"SQRDMLSH .8h", 1, 1, 15, true}, {"SMLAL .4s", 0, 1, 2, false},  {"SQDMLAL .4s", 0, 1, 3, true},
    };
    for (const F &f : rm4)
        for (int x = 0; x < 8; x += 7) {  // index 0 and 7 (H:L:M)
            const int H = x >> 2, L = x >> 1 & 1, M = x & 1;
            check(f.name, vec(f.U, f.sz, f.opc, L, M, H, 15), {0, 1, 15}, {31});
            check(f.name, vec(f.U, f.sz, f.opc, L, M, H, 3), {0, 1, 3}, {19});
            if (f.scalar_ok) check(f.name, sca(f.U, f.sz, f.opc, L, M, H, 15), {0, 1, 15}, {31});
        }
    const F rm5[] = {  // index H:L (32-bit lanes, BFDOT, FCMLA .8h, dot products) or H (64-bit lanes, FCMLA .4s): M:Rm
        {"FMLA .4s", 0, 2, 1, true},    {"FMUL .4s", 0, 2, 9, true},      {"FMULX .4s", 1, 2, 9, true},
        {"FMLA .2d", 0, 3, 1, true},    {"FMLS .2d", 0, 3, 5, true},      {"MUL .4s", 0, 2, 8, false},
        {"SQRDMLAH .4s", 1, 2, 13, true}, {"SDOT", 0, 2, 14, false},      {"UDOT", 1, 2, 14, false},
        {"SUDOT", 0, 0, 15, false},     {"USDOT", 0, 2, 15, false},       {"BFDOT", 0, 1, 15, false},
        {"FCMLA .8h", 1, 1, 1, false},  {"FCMLA .8h rot270", 1, 1, 7, false}, {"FCMLA .4s", 1, 2, 3, false},
    };
    for (const F &f : rm5)
        for (int x = 0; x < 4; x += 3) {  // index 0 and max: H:L, or H alone (L = 0) for 64-bit lanes and FCMLA .4s
            const bool honly = f.sz == 3 || (f.U && (f.opc & 9) == 1 && f.sz == 2);
            const int H = honly ? x & 1 : x >> 1, L = honly ? 0 : x & 1;
            check(f.name, vec(f.U, f.sz, f.opc, L, 1, H, 15), {0, 1, 31}, {15});
            check(f.name, vec(f.U, f.sz, f.opc, L, 0, H, 15), {0, 1, 15}, {31});
            if (f.scalar_ok) check(f.name, sca(f.U, f.sz, f.opc, L, 1, H, 15), {0, 1, 31}, {15});
        }
    check("fmla v14.8h,v23.8h,v10.h[5]", 0x4F1A1AEE, {14, 23, 10}, {26});  // the T0 case that found it (a_simd_245)

    // No phantom V operands (powf-a64): bits 14:10 name a register only in FP 3-source / crypto 4-register, bits 20:16
    // none in two-register misc, across lanes, shift by immediate, AES/SHA two-register, DUP/INS element; modified
    // immediate names Rd alone. A phantom is an asm in/out that reglocal stores back stale after a call (libc powf).
    check("mov v9.16b, v0.16b", 0x4EA01C09, {9, 0}, {7});  // ORR (vector): bits 14:10 = 00111 read as v7 (powf)
    check("fadd v0.4s, v1.4s, v2.4s", 0x4E22D420, {0, 1, 2}, {21});
    check("fneg v2.4s, v3.4s", 0x6EA0F862, {2, 3}, {0, 30});
    check("ushr v2.4s, v3.4s, #3", 0x6F3D0462, {2, 3}, {29, 1});
    check("movi v4.4s, #0", 0x4F000404, {4}, {0, 1});
    check("addv s2, v3.4s", 0x4EB1B862, {2, 3}, {17, 14});
    check("mov v1.s[1], v2.s[0]", 0x6E0C0441, {1, 2}, {12});
    check("mov s2, v3.s[1]", 0x5E0C0462, {2, 3}, {12, 1});
    check("aese v2.16b, v3.16b", 0x4E284862, {2, 3}, {8, 18});
    check("fmadd s0, s1, s2, s3", 0x1F020C20, {0, 1, 2, 3}, {});  // Ra stays a register
}

static Expected<int, std::string> parse_digit(char ch) {
    if (ch < '0' || ch > '9') return Unexpected(std::string("not a digit: ") + ch);
    return ch - '0';
}

// (lifter S3.1) the block IR: leaders, own pcs, edges, and the per-function passes at block granularity
static void test_block_ir() {
    const uint64_t B = 0x7100000000ull;
    auto bl = [](int from, int to) { return 0x94000000u | ((uint32_t)(to - from) & 0x3FFFFFFu); };
    auto b = [](int from, int to) { return 0x14000000u | ((uint32_t)(to - from) & 0x3FFFFFFu); };
    const uint32_t RET = 0xD65F03C0;
    std::vector<uint32_t> w = {
        0xD2800022,   // 0 movz x2, #1
        0xB4000060,   // 1 cbz x0, 4
        bl(2, 6),     // 2 bl 6 (another function)
        b(3, 1),      // 3 b 1 (back edge)
        0x8B020000,   // 4 add x0, x0, x2
        RET,          // 5 ret
        RET,          // 6 (the callee)
        bl(7, 6),     // 7 bl 6       second function: reads the callee's x8 after the call
        0x8B000100,   // 8 add x0, x8, x0
        RET,          // 9
    };
    Lifter lif(B, "asm");
    RlModule m;
    m.lift = [&](uint64_t a) { return lif.lift(w[(a - B) / 4], a, CWriter::local()); };
    m.text = TextView{B, B + 4 * w.size(), &w};
    RlOpts o;
    JTables none;
    const ir::Func f = ir::build_func(m, o, B, B + 24, none);
    CHECK(f.n() == 6 && f.blocks.size() == 5, "blocks: %zu instructions, %zu blocks", f.n(), f.blocks.size());
    CHECK(f.blocks[4].first == 4 && f.blocks[4].n == 2 && f.blocks[4].pc == B + 16 && f.pc(5) == B + 20, "block 4 = add, ret at its own pc");
    auto sv = [&](std::span<const uint32_t> s) { return std::vector<uint32_t>(s.begin(), s.end()); };
    CHECK(sv(f.succ(f.blocks[1])) == std::vector<uint32_t>({2, 4}) && sv(f.preds(f.blocks[1])) == std::vector<uint32_t>({0, 3}),
          "cbz block: succ 2 4, preds 0 3");
    CHECK(f.succ(f.blocks[4]).empty() && !f.falls_off, "ret block: no successor");
    auto din = ir::dirty_in(f, ~0ull, {});
    CHECK(din[4].first && (din[4].second & 0x4) && din[3].first && din[3].second == 0,
          "dirty: x2 reaches the add from the entry; after the call (kills all) nothing is dirty");
    CHECK(!ir::exposed_temps(f) && !ir::clobbered_callee(f) && ir::result_temp_calls(f).empty(), "first function: abi");
    const ir::Func g = ir::build_func(m, o, B + 28, B + 40, none);
    CHECK(g.blocks.size() == 2 && ir::result_temp_calls(g) == std::vector<uint64_t>({B + 24}), "x8 read after bl 6: result temp callee");
}

static void test_regcall_plan() {
    const uint64_t B = 0x7100000000ull;
    auto bl = [](int from, int to) { return 0x94000000u | ((uint32_t)(to - from) & 0x3FFFFFFu); };
    auto b = [](int from, int to) { return 0x14000000u | ((uint32_t)(to - from) & 0x3FFFFFFu); };
    const uint32_t RET = 0xD65F03C0, STP = 0xA9BF7BFD, LDP = 0xA8C17BFD, ADD_X0_X0_X2 = 0x8B020000;
    std::vector<uint32_t> w = {
        0xD2800022, 0xAA0303E0, RET,                 // 0  A: movz x2, #1; mov x0, x3; ret
        STP, bl(4, 0), ADD_X0_X0_X2, LDP, RET,      // 3  Bc: bl A, then reads x2 (RD(A) = x2)
        0xD63F0120, ADD_X0_X0_X2, RET,               // 8  C: blr x9; add x0, x0, x2; ret (WIDE_IND x2)
        0xD61F0200,                                  // 11 D: br x16 (indirect_br)
        b(12, 11),                                   // 12 E: b D (tail_to_demoted)
        b(13, 0x400),                                // 13 Fo: b out of the text (tail_out_of_text)
        b(14, 0),                                    // 14 G: b A (v2)
    };
    const int starts[] = {0, 3, 8, 11, 12, 13, 14};
    const int n = (int)(sizeof starts / sizeof *starts);
    Lifter lif(B, "asm");
    RlModule m;
    m.lift = [&](uint64_t a) { return lif.lift(w[(a - B) / 4], a, CWriter::local()); };
    m.text = TextView{B, B + 4 * w.size(), &w};
    RlOpts o;
    JTables none;
    std::vector<uint64_t> local;
    std::vector<RegcallIn> in;
    auto end_of = [&](uint64_t a) {
        int i = (int)((a - B) / 4);
        for (int k = 0; k < n; k++)
            if (starts[k] == i) return k + 1 < n ? B + 4 * starts[k + 1] : B + 4 * w.size();
        return a;
    };
    std::map<uint64_t, ir::Func> funcs;
    for (int k = 0; k < n; k++) {
        uint64_t a = B + 4 * starts[k];
        local.push_back(a);
        funcs.emplace(a, ir::build_func(m, o, a, end_of(a), none));
    }
    for (uint64_t a : local) in.push_back(RegcallIn{a, end_of(a), &funcs.at(a), false, false, false, false});
    long steps = 0;
    IpaMap ipa = ipa_masks(m, o, local, [&](uint64_t a) -> const ir::Func & { return funcs.at(a); }, 0, steps);
    auto at = [&](int i) { return B + 4 * i; };
    for (int pass = 0; pass < 2; pass++) {
        RegcallCfg cfg;
        cfg.quiet = true;
        if (pass) cfg.exact.insert(at(8));
        RegcallPlan p = regcall_plan(m, o, in, ipa, cfg, "unit");
        auto st = [&](int i) { return std::string(p.fns.at(at(i)).state); };
        CHECK(st(0) == "v2" && st(3) == "v2" && st(8) == "v2" && st(14) == "v2", "v2 states: %s %s %s %s", st(0).c_str(), st(3).c_str(), st(8).c_str(), st(14).c_str());
        CHECK(st(11) == "indirect_br", "br x16: %s", st(11).c_str());
        CHECK(st(12) == "tail_to_demoted", "b to the br function: %s", st(12).c_str());
        CHECK(st(13) == "tail_out_of_text", "b out of the text: %s", st(13).c_str());
        CHECK(p.n_v2 == 4 && p.n_local == 7, "v2 %ld of %ld", p.n_v2, p.n_local);
        const RegcallFn &A = p.fns.at(at(0)), &C = p.fns.at(at(8));
        CHECK((A.r_exact & 0xFF) == 0x08 && A.r_trust == A.r_exact, "A reads x3: exact %s trust %s", mtext(A.r_exact).c_str(), mtext(A.r_trust).c_str());
        CHECK(A.rd == 0x04 && A.rd_exact == 0x04 && A.rd_trust == 0x04, "RD(A) = x2: %s", mtext(A.rd).c_str());
        CHECK(C.r_exact == MALL, "C exact: an unknown callee reads everything: %s", mtext(C.r_exact).c_str());
        CHECK(p.cls_of(at(0)) == 'v' && p.cls_of(at(11)) == 'd' && p.cls_of(B + 0x1000) == 'o', "call-graph classes");
        CHECK(p.wide_ind == 0x04, "WIDE_IND x2: %s", mtext(p.wide_ind).c_str());
        if (!pass) {
            CHECK(C.r_trust != MALL && (C.r_trust >> 9 & 1) && (C.r_trust & 0xFA) == 0, "C trust = what it gives the blr (x0, x2, x9): %s", mtext(C.r_trust).c_str());
            CHECK(C.a == C.r_trust && !C.forced_exact, "C passes its trust mask");
        } else {
            CHECK(C.forced_exact && C.a == MALL && C.r_trust == MALL, "--regcall-exact C keeps the exact mask: %s", mtext(C.a).c_str());
        }
        RegcallCfg ec;
        ec.trust = false, ec.quiet = true;
        RegcallPlan pe = regcall_plan(m, o, in, ipa, ec, "unit");
        CHECK(pe.fns.at(at(8)).a == MALL, "--regcall-abi exact passes R");
    }
}

static void test_expected() {
    auto a = parse_digit('7'), b = parse_digit('x');
    CHECK(a.has_value() && *a == 7 && a.value() == 7, "expected value 7");
    CHECK(!b && b.error() == "not a digit: x", "expected error text");
    Expected<std::string, int> s = std::string("abc"), t = s;  // copy, then move-assign an error over it
    t = Unexpected(5);
    CHECK(s->size() == 3 && !t.has_value() && t.error() == 5, "copy / assign");
    Expected<std::vector<int>, int> v = std::vector<int>{1, 2, 3}, w = std::move(v);
    CHECK(w && w->size() == 3, "move");
    enum class E8 : uint8_t { A = 3 };
    static_assert(std::is_same_v<decltype(to_underlying(E8::A)), uint8_t> && to_underlying(E8::A) == 3);
    printf("glgen_unit: expected.hpp %s\n", GLGEN_STD_EXPECTED ? "std::expected" : "own class (shim)");
}


// asm_flags_reg (glgen-flags-reg): an asm batch maps guest registers and constants onto x9..x17 in order, so the 8th
// operand takes x16. The NZCV temp is x16 only when no operand holds x16, else x8: in the struct form (emit_asm_batch)
// the flags word must not overwrite the 8th operand's value; in the register-local form (rl_emit's asm batch) fl and
// g16 must not both be bound to x16. A batch with 7 operands + flags keeps x16 (its text is main's, byte for byte).
// fmov d<i>, x<i+1> for i < n; fccmp d5, d6, #4, ne (reads + writes NZCV); fcsel d0, d6, d5, gt (reads it); fmov x<n>, d0.
static std::vector<uint32_t> flags_batch_words(int n, bool cst) {
    std::vector<uint32_t> w;
    for (int i = 0; i < n; i++) w.push_back(0x9E670000u | (uint32_t)(i + 1) << 5 | (uint32_t)i);  // fmov d<i>, x<i+1>
    if (cst) w.push_back(0x5C000007u | 4u << 5);  // ldr d7, #16 (literal: a constant operand)
    w.push_back(0x1E6614A4);                       // fccmp d5, d6, #4, ne
    w.push_back(0x1E65CCC0);                       // fcsel d0, d6, d5, gt
    w.push_back(0x9E660000u | (uint32_t)n);        // fmov x<n>, d0
    return w;
}

static void test_asm_flags_reg() {
    const uint64_t B = 0x7100000000ull;
    Lifter lif(B, "asm");
    // main's text of the 7-operand batches (struct and register-local form), from glgen on 3cee0c51b
    const std::string main7_struct =
        "__asm__ volatile(\"ldr x9, [%0, #8]\\n\\tldr x10, [%0, #16]\\n\\tldr x11, [%0, #24]\\n\\tldr x12, [%0, #32]\\n\\t"
        "ldr x13, [%0, #40]\\n\\tldr x14, [%0, #48]\\n\\tldr x15, [%0, #56]\\n\\tldr q0, [%0, #512]\\n\\tldr q1, [%0, #528]\\n\\t"
        "ldr q2, [%0, #544]\\n\\tldr q3, [%0, #560]\\n\\tldr q4, [%0, #576]\\n\\tldr q5, [%0, #592]\\n\\tldr q6, [%0, #608]\\n\\t"
        "ldr x16, [%0, #272]\\n\\tmsr nzcv, x16\\n\\t.inst 0x9e670120\\n\\t.inst 0x9e670141\\n\\t.inst 0x9e670162\\n\\t"
        ".inst 0x9e670183\\n\\t.inst 0x9e6701a4\\n\\t.inst 0x9e6701c5\\n\\t.inst 0x9e6701e6\\n\\t.inst 0x1e6614a4\\n\\t"
        ".inst 0x1e65ccc0\\n\\t.inst 0x9e66000f\\n\\tmrs x16, nzcv\\n\\tstr x16, [%0, #272]\\n\\tstr q0, [%0, #512]\\n\\t"
        "str q1, [%0, #528]\\n\\tstr q2, [%0, #544]\\n\\tstr q3, [%0, #560]\\n\\tstr q4, [%0, #576]\\n\\tstr q5, [%0, #592]\\n\\t"
        "str q6, [%0, #608]\\n\\tstr x9, [%0, #8]\\n\\tstr x10, [%0, #16]\\n\\tstr x11, [%0, #24]\\n\\tstr x12, [%0, #32]\\n\\t"
        "str x13, [%0, #40]\\n\\tstr x14, [%0, #48]\\n\\tstr x15, [%0, #56]\" :: \"r\"(c) : \"v0\", \"v1\", \"v2\", \"v3\", "
        "\"v4\", \"v5\", \"v6\", \"x9\", \"x10\", \"x11\", \"x12\", \"x13\", \"x14\", \"x15\", \"x16\", \"cc\", \"memory\");";
    auto has = [](const std::string &s, const char *t) { return s.find(t) != std::string::npos; };
    // struct form
    for (int n : {7, 8, 9}) {
        for (bool cst : {false, true}) {
            if (cst && n != 7) continue;  // 7 GPRs + a constant: the constant is the 8th operand (x16)
            std::vector<uint32_t> w = flags_batch_words(n, cst);
            std::vector<Insn> ins;
            for (size_t i = 0; i < w.size(); i++) ins.push_back(lif.lift(w[i], B + 4 * i));
            std::vector<const AsmInsn *> p;
            bool all_asm = true;
            for (auto &i : ins) {
                all_asm &= i.kind == Kind::asm_;
                p.push_back(&i.asm_);
            }
            CHECK(all_asm, "struct %d%s: not all asm", n, cst ? "+const" : "");
            if (!all_asm) continue;
            std::string t = emit_asm_batch(p);
            const bool x16_op = n >= 8 || cst;
            if (!x16_op) {
                CHECK(t == main7_struct, "struct 7: text differs from main: %s", t.c_str());
                continue;
            }
            CHECK(has(t, "ldr x8, [%0, #272]") && has(t, "msr nzcv, x8") && has(t, "mrs x8, nzcv") &&
                      has(t, "str x8, [%0, #272]") && has(t, "\"x8\""),
                  "struct %d%s: flags not on x8: %s", n, cst ? "+const" : "", t.c_str());
            CHECK(!has(t, "x16, [%0, #272]") && !has(t, "nzcv, x16") && !has(t, "x16, nzcv"),
                  "struct %d%s: flags still on x16: %s", n, cst ? "+const" : "", t.c_str());
            CHECK(cst ? has(t, "mov x16, %1") : has(t, "ldr x16, [%0, #64]") && has(t, "str x16, [%0, #64]"),
                  "struct %d%s: operand 8 not on x16: %s", n, cst ? "+const" : "", t.c_str());
        }
    }
    // register-local form: one function (the batch + ret) through rl_emit
    for (int n : {7, 8, 9}) {
        std::vector<uint32_t> w = flags_batch_words(n, false);
        w.push_back(0xD65F03C0);  // ret
        RlModule m;
        m.lift = [&](uint64_t a) { return lif.lift(w[(a - B) / 4], a, CWriter::local()); };
        m.text = TextView{B, B + 4 * w.size(), &w};
        RlOpts o;
        JTables none;
        std::vector<uint64_t> refs;
        RlStats st;
        std::vector<std::string> out = rl_emit(m, o, ir::build_func(m, o, B, B + 4 * w.size(), none), {}, none, false, {}, nullptr, refs, st);
        std::string t;
        for (auto &l : out)
            if (has(l, "__asm__ volatile(\"")) t = l;
        CHECK(!t.empty(), "local %d: no asm batch", n);
        if (n == 7) {
            CHECK(has(t, "register uint64_t fl __asm__(\"x16\") = nzcv;") && has(t, "msr nzcv, x16") &&
                      has(t, "mrs x16, nzcv") && !has(t, "x8"),
                  "local 7: flags left x16: %s", t.c_str());
            continue;
        }
        CHECK(has(t, "register uint64_t fl __asm__(\"x8\") = nzcv;") && has(t, "msr nzcv, x8") && has(t, "mrs x8, nzcv"),
              "local %d: flags not on x8: %s", n, t.c_str());
        CHECK(has(t, "register uint64_t g16 __asm__(\"x16\")") && !has(t, "fl __asm__(\"x16\")") && !has(t, "nzcv, x16"),
              "local %d: x16 not the operand's alone: %s", n, t.c_str());
    }
}

int main() {
    test_expected();
    test_fmov_imm_stored();
    test_fmadd_in_table_window();
    test_fmadd_reserved_ptype();
    test_lift_elem();
    test_block_ir();
    test_regcall_plan();
    test_asm_flags_reg();
    printf("glgen_unit: %s (%d checks, %d failure(s))\n", fails ? "FAIL" : "ok", oks + fails, fails);
    return fails ? 1 : 0;
}
