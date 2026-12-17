// glgen/a32/vfp32.cpp: guestlifter/a32/vfp32.py line by line: VFP and Advanced SIMD (NEON) lowering on capstone's
// decoding (capstone is BSD-licensed; linked from the same libcapstone the Python binding loads, so the mnemonics,
// operand lists and op_str texts are the same). SPDX-License-Identifier: MIT
//
// Python's dynamic errors inside lower() are part of the output (vfp32.lift turns KeyError / IndexError /
// AttributeError / TypeError into Unsupported('<mnemonic> <op_str>: <Type> <text>')), so each Python lookup that
// can fail has its own check here, in Python's evaluation order.
#include "a32.hpp"

#include <capstone/capstone.h>

#include <cmath>
#include <cstring>

namespace glgen32 {

namespace {

int core_index(const std::string &name) {  // vfp32.CORE (-1: not a key)
    static const char *const nm[] = {"r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "r12"};
    for (int i = 0; i < 13; i++)
        if (name == nm[i]) return i;
    if (name == "sb") return 9;
    if (name == "sl") return 10;
    if (name == "fp") return 11;
    if (name == "ip") return 12;
    if (name == "sp") return 13;
    if (name == "lr") return 14;
    if (name == "pc") return 15;
    return -1;
}

struct Name {  // a capstone register name, or None
    bool none = true;
    std::string s;
};
[[noreturn]] void key_error_name(const Name &n) {
    if (n.none) throw PyErr{"KeyError", "None"};
    key_error(n.s);
}
int CORE(const Name &n) {
    int r = n.none ? -1 : core_index(n.s);
    if (r < 0) key_error_name(n);
    return r;
}

struct Reg {
    std::string kind;
    int n = -1, lane = -1;
    bool core = false;
    int unit() const {
        if (kind == "s") return 4;
        if (kind == "d") return 8;
        if (kind == "q") return 16;
        key_error(kind);
    }
    long off() const { return (long)unit() * n; }
    int size() const { return unit(); }
};
Reg make_reg(const char *cname, int lane) {
    if (!cname) throw PyFatal("TypeError", "reg_name None");
    std::string name = cname;
    Reg r;
    r.lane = lane;
    int ci = core_index(name);
    if (ci >= 0) { r.kind = "r", r.n = ci, r.core = true; return r; }
    if (name.empty()) throw PyFatal("IndexError", "string index out of range");
    bool digits = name.size() > 1;
    for (size_t i = 1; i < name.size(); i++) digits &= name[i] >= '0' && name[i] <= '9';
    if ((name[0] == 's' || name[0] == 'd' || name[0] == 'q') && digits) {
        r.kind = name.substr(0, 1), r.n = std::stoi(name.substr(1));
        return r;
    }
    r.kind = name;
    return r;
}

struct Mem {
    Name base, index;
    long disp;
    bool sub;
};
struct Val {  // a Python value of an operand: None, int or float
    int t = 0;  // 0 None, 1 int, 2 float
    int64_t i = 0;
    double f = 0;
    bool truthy() const { return t == 1 ? i != 0 : t == 2 ? f != 0 : false; }
    std::string str() const { return t == 1 ? std::to_string(i) : t == 2 ? py_float_repr(f) : "None"; }
    double as_float() const { return t == 1 ? (double)i : f; }
    int64_t as_int() const {  // int(v)
        if (t == 1) return i;
        if (std::isnan(f) || std::isinf(f)) throw PyFatal("ValueError", "int(float)");
        return (int64_t)std::trunc(f);
    }
};
[[noreturn]] void type_error_bin(const char *op, const Val &a, const char *b) {
    const char *ta = a.t == 0 ? "NoneType" : a.t == 1 ? "int" : "float";
    throw PyErr{"TypeError", cat("unsupported operand type(s) for ", op, ": '", ta, "' and '", b, "'")};
}
int64_t need_int(const Val &v) {  // the int arithmetic below; a float here is outside what we lift
    if (v.t == 1) return v.i;
    if (v.t == 0) throw PyErr{"TypeError", "'NoneType' operand"};
    throw PyFatal("TypeError", "float operand");
}

enum OpT { O_REG, O_IMM, O_FP, O_MEM, O_SYS, O_OTHER };
struct Op {
    OpT t;
    Reg reg;
    Val v;
    Mem mem;
};

struct DTI {
    const char *ct;
    int lb;
    const char *view;
};
bool dt_find(const std::string &dt, DTI &o) {
    static const struct { const char *k; DTI v; } T[] = {
        {"f32", {"float", 4, "VF32"}}, {"f64", {"double", 8, "VF64"}},
        {"i8", {"uint8_t", 1, "VU8"}}, {"u8", {"uint8_t", 1, "VU8"}}, {"s8", {"int8_t", 1, "VS8"}}, {"8", {"uint8_t", 1, "VU8"}},
        {"p8", {"uint8_t", 1, "VU8"}},
        {"i16", {"uint16_t", 2, "VU16"}}, {"u16", {"uint16_t", 2, "VU16"}}, {"s16", {"int16_t", 2, "VS16"}},
        {"16", {"uint16_t", 2, "VU16"}},
        {"i32", {"uint32_t", 4, "VU32"}}, {"u32", {"uint32_t", 4, "VU32"}}, {"s32", {"int32_t", 4, "VS32"}},
        {"32", {"uint32_t", 4, "VU32"}},
        {"i64", {"uint64_t", 8, "VU64"}}, {"u64", {"uint64_t", 8, "VU64"}}, {"s64", {"int64_t", 8, "VS64"}},
        {"64", {"uint64_t", 8, "VU64"}},
    };
    for (auto &e : T)
        if (dt == e.k) { o = e.v; return true; }
    return false;
}
DTI DT(const std::string &dt) {
    DTI o;
    if (!dt_find(dt, o)) key_error(dt);
    return o;
}
struct TV {
    const char *t, *v;
};
TV UNSIGNED(long lb) {
    switch (lb) {
    case 1: return {"uint8_t", "VU8"};
    case 2: return {"uint16_t", "VU16"};
    case 4: return {"uint32_t", "VU32"};
    case 8: return {"uint64_t", "VU64"};
    }
    key_error_int(lb);
}
TV SIGNED(long lb) {
    switch (lb) {
    case 1: return {"int8_t", "VS8"};
    case 2: return {"int16_t", "VS16"};
    case 4: return {"int32_t", "VS32"};
    case 8: return {"int64_t", "VS64"};
    }
    key_error_int(lb);
}

bool one_of(const std::string &s, std::initializer_list<const char *> l) {
    for (const char *x : l)
        if (s == x) return true;
    return false;
}
std::string py_replace(const std::string &s, const std::string &from, const std::string &to) {
    std::string o;
    size_t p = 0;
    while (true) {
        size_t q = s.find(from, p);
        if (q == std::string::npos) break;
        o.append(s, p, q - p);
        o += to;
        p = q + from.size();
    }
    o.append(s, p, std::string::npos);
    return o;
}
std::string join(const std::vector<std::string> &v, const char *sep) {
    std::string s;
    for (size_t i = 0; i < v.size(); i++) s += (i ? sep : "") + v[i];
    return s;
}
template <class T> void unpack(const std::vector<T> &v, size_t n) {
    if (v.size() != n) value_error_unpack();
}

std::string sv(const Reg &r) { return r.kind == "s" ? cat("c->v.f[", r.n, "]") : cat("c->v.df[", r.n, "]"); }
std::string bitsv(const Reg &r) { return r.kind == "s" ? cat("c->v.s[", r.n, "]") : cat("c->v.d[", r.n, "]"); }
std::string corev(const Reg &r, uint32_t a) { return r.n == 15 ? hx((int64_t)a + 8) : cat("c->r[", r.n, "]"); }

std::string loop(const Reg &d, const std::string &ct, long lb, const std::string &e, long L = 0) {
    if (!L) L = d.size() / lb;
    return cat("{ ", ct, " t_[", L, "]; for (int i = 0; i < ", L, "; i++) t_[i] = ", e, "; memcpy(VB(", d.off(), "), t_, ", L * lb, "); }");
}

struct Ctx {
    std::string base;
    std::vector<std::string> dts;
    std::vector<Op> ops;
    std::vector<Reg> regs;
    cs_insn *ins;
    uint32_t w, a;
    bool neon;
    std::vector<int64_t> lits;
};

std::string mem_ea(const Mem &m, uint32_t a, bool &has_lit, int64_t &lit) {
    has_lit = false;
    if (!m.base.none && m.base.s == "pc") {
        has_lit = true;
        lit = (int64_t)a + 8 + m.disp;
        return hx(lit);
    }
    std::string b = cat("c->r[", CORE(m.base), "]");
    if (m.disp) return m.disp > 0 ? cat("(", b, " + ", hx(m.disp), ")") : cat("(", b, " - ", hx(-m.disp), ")");
    return b;
}

const Mem &as_mem(const Op &o) {  // `base, idx, disp, sub = m` on a non-tuple operand value
    if (o.t == O_MEM) return o.mem;
    const char *tn = o.t == O_REG ? "Reg" : o.t == O_FP ? "float" : "int";
    throw PyErr{"TypeError", cat("cannot unpack non-iterable ", tn, " object")};
}

std::string vldm(Ctx &c) {
    int rn;
    std::vector<Reg> lst;
    bool wb, db, load;
    if (c.base == "vpush" || c.base == "vpop") {
        rn = 13, lst = c.regs, wb = true;
        db = c.base == "vpush";
        load = c.base == "vpop";
    } else {
        rn = at(c.regs, 0).n;
        lst.assign(c.regs.begin() + 1, c.regs.end());
        wb = c.ins->detail->arm.writeback;
        db = c.base.size() >= 2 && c.base.compare(c.base.size() - 2, 2, "db") == 0;
        load = c.base.compare(0, 3, "vld") == 0;
    }
    int sz = at(lst, 0).size();
    long total = (long)sz * (long)lst.size();
    if (rn == 15 && wb) throw Unsupported{cat(c.base, " pc with writeback")};
    std::string basev = rn == 15 ? hx((int64_t)c.a + 8) : cat("c->r[", rn, "]");
    std::vector<std::string> st{cat("uint32_t b_ = ", basev, db ? cat(" - ", total) : std::string(), ";")};
    for (size_t i = 0; i < lst.size(); i++) {
        const Reg &r = lst[i];
        if (sz == 4)
            st.push_back(load ? cat("c->v.s[", r.n, "] = LD32(b_ + ", 4 * i, ");") : cat("ST32(b_ + ", 4 * i, ", c->v.s[", r.n, "]);"));
        else
            st.push_back(load ? cat("c->v.d[", r.n, "] = LD64(b_ + ", 8 * i, ");") : cat("ST64(b_ + ", 8 * i, ", c->v.d[", r.n, "]);"));
    }
    if (wb) st.push_back(cat("c->r[", rn, "] = b_", db ? std::string() : cat(" + ", total), ";"));
    return "{ " + join(st, " ") + " }";
}

std::string vmov_lane(Ctx &c, const Reg &d, const Reg &s) {
    std::string dt = c.dts.empty() ? "32" : c.dts.back();
    DTI t = DT(dt);
    if (d.lane >= 0 && s.core) {
        TV u = UNSIGNED(t.lb);
        return cat(u.v, "(", d.off(), ")[", d.lane, "] = (", u.t, ")", corev(s, c.a), ";");
    }
    if (s.lane >= 0 && d.core)
        return cat("c->r[", d.n, "] = (uint32_t)(", sat(dt, 0) == 's' ? "int32_t" : "uint32_t", ")", t.view, "(", s.off(), ")[", s.lane, "];");
    throw Unsupported{"vmov lane form"};
}

std::string vmov(Ctx &c) {
    auto &ops = c.ops;
    auto &regs = c.regs;
    if (ops.size() == 2 && (at(ops, 1).t == O_FP || at(ops, 1).t == O_IMM) && py_in(at(regs, 0).kind, "sd")) {
        Val v = ops[1].v;
        if (ops[1].t == O_IMM) {
            if (regs[0].kind == "d" && c.dts.empty()) throw Unsupported{"vmov d, #imm int"};
        }
        std::string r = py_float_repr(v.as_float());
        if (regs[0].kind == "s") return cat("c->v.f[", regs[0].n, "] = ", r, "f;");
        return cat("c->v.df[", regs[0].n, "] = ", r, ";");
    }
    if (regs.size() == 2) {
        const Reg &d = regs[0], &s = regs[1];
        if (d.lane >= 0 || s.lane >= 0) return vmov_lane(c, d, s);
        if (d.core && s.kind == "s") return cat("c->r[", d.n, "] = c->v.s[", s.n, "];");
        if (d.kind == "s" && s.core) return cat("c->v.s[", d.n, "] = ", corev(s, c.a), ";");
        if (d.kind == s.kind && py_in(d.kind, "sd")) return cat(bitsv(d), " = ", bitsv(s), ";");
    }
    if (regs.size() == 3) {
        if (regs[0].kind == "d" && regs[1].core)
            return cat("c->v.d[", regs[0].n, "] = (uint64_t)", corev(regs[2], c.a), " << 32 | ", corev(regs[1], c.a), ";");
        if (regs[0].core && regs[2].kind == "d")
            return cat("{ uint64_t t_ = c->v.d[", regs[2].n, "]; c->r[", regs[0].n, "] = (uint32_t)t_; c->r[", regs[1].n,
                       "] = (uint32_t)(t_ >> 32); }");
    }
    if (regs.size() == 4) {
        if (regs[0].kind == "s" && regs[2].core)
            return cat("{ uint32_t a_ = ", corev(regs[2], c.a), ", b_ = ", corev(regs[3], c.a), "; c->v.s[", regs[0].n,
                       "] = a_; c->v.s[", regs[1].n, "] = b_; }");
        if (regs[0].core && regs[2].kind == "s")
            return cat("{ uint32_t a_ = c->v.s[", regs[2].n, "], b_ = c->v.s[", regs[3].n, "]; c->r[", regs[0].n,
                       "] = a_; c->r[", regs[1].n, "] = b_; }");
    }
    throw Unsupported{"vmov form"};
}

std::string vmrs(Ctx &c) {
    auto &regs = c.regs;
    if (c.base == "fmstat" || (!regs.empty() && regs[0].kind == "apsr_nzcv")) return "c->nzcv = c->fpscr & 0xF0000000u;";
    if (c.base == "vmrs") {
        if (!regs.empty() && regs[0].core && (regs.size() < 2 || regs[1].kind == "fpscr")) return cat("c->r[", regs[0].n, "] = c->fpscr;");
        throw Unsupported{"vmrs other system register"};
    }
    if (!regs.empty() && regs.back().core && regs[0].kind == "fpscr") return cat("c->fpscr = c->r[", regs.back().n, "];");
    throw Unsupported{"vmsr other system register"};
}

Val first_val(const Ctx &c, bool with_fp) {
    for (auto &o : c.ops)
        if (o.t == O_IMM || (with_fp && o.t == O_FP)) return o.v;
    return Val{};
}

std::string vcvt(Ctx &c) {
    const Reg &d = at(c.regs, 0), &m = at(c.regs, 1);
    const std::string &to = at(c.dts, 0), &frm = at(c.dts, 1);
    Val fb = first_val(c, false);
    const std::string &base = c.base;
    if (base == "vcvtb" || base == "vcvtt") {
        bool hi = base == "vcvtt";
        if (to == "f32" && frm == "f16") return cat("c->v.f[", d.n, "] = h2f((uint16_t)(c->v.s[", m.n, "] >> ", hi ? 16 : 0, "));");
        if (to == "f16" && frm == "f32") {
            const char *mask = hi ? "0x0000FFFFu" : "0xFFFF0000u";
            return cat("c->v.s[", d.n, "] = (c->v.s[", d.n, "] & ", mask, ") | ((uint32_t)f2h(c->v.f[", m.n, "]) << ", hi ? 16 : 0, ");");
        }
        throw Unsupported{"vcvtb/t f64"};
    }
    if (fb.t != 0) {
        int64_t fbits = fb.i;
        if (!(0 <= fbits && fbits <= 32)) throw Unsupported{cat("vcvt fixed fbits ", fbits)};
        std::string scale = py_float_repr((double)((int64_t)1 << fbits));
        if (to == "f32" && (frm == "s32" || frm == "u32"))
            return cat("c->v.f[", d.n, "] = (float)((", frm == "s32" ? "int32_t" : "uint32_t", ")c->v.s[", m.n, "]) / ", scale, "f;");
        if ((to == "s32" || to == "u32") && frm == "f32")
            return cat("c->v.s[", d.n, "] = (uint32_t)", to == "s32" ? "f2s32" : "f2u32", "((double)c->v.f[", m.n, "] * ", scale, ");");
        if (to == "f32" && (frm == "s16" || frm == "u16"))
            return cat("c->v.f[", d.n, "] = (float)((", frm == "s16" ? "int16_t" : "uint16_t", ")c->v.s[", m.n, "]) / ", scale, "f;");
        if ((to == "s16" || to == "u16") && frm == "f32") {
            if (to == "s16")
                return cat("{ int32_t t_ = f2s32((double)c->v.f[", m.n, "] * ", scale, "); c->v.s[", d.n,
                           "] = (uint32_t)(t_ > 32767 ? 32767 : t_ < -32768 ? -32768 : t_); }");
            return cat("{ uint32_t t_ = f2u32((double)c->v.f[", m.n, "] * ", scale, "); c->v.s[", d.n, "] = t_ > 65535u ? 65535u : t_; }");
        }
        throw Unsupported{cat("vcvt fixed ", to, ".", frm)};
    }
    if ((to == "f32" || to == "f64") && (frm == "s32" || frm == "u32")) {
        std::string src = cat("(", frm == "s32" ? "int32_t" : "uint32_t", ")c->v.s[", m.n, "]");
        return cat(sv(d), " = (", to == "f32" ? "float" : "double", ")", src, ";");
    }
    if ((to == "s32" || to == "u32") && (frm == "f32" || frm == "f64")) {
        const char *rnd;
        if (base == "vcvt" || base == "vcvta" || base == "vcvtp" || base == "vcvtm") rnd = "";
        else if (base == "vcvtr" || base == "vcvtn") rnd = "_rn";
        else key_error(base);
        std::string src = sv(m);
        if (base == "vcvta") src = cat("round(", src, ")");
        else if (base == "vcvtp") src = cat("ceil(", src, ")");
        else if (base == "vcvtm") src = cat("floor(", src, ")");
        return cat("c->v.s[", d.n, "] = (uint32_t)", to == "s32" ? "f2s32" : "f2u32", rnd, "((double)", src, ");");
    }
    if (to == "f64" && frm == "f32") return cat("c->v.df[", d.n, "] = (double)c->v.f[", m.n, "];");
    if (to == "f32" && frm == "f64") return cat("c->v.f[", d.n, "] = (float)c->v.df[", m.n, "];");
    throw Unsupported{cat("vcvt ", to, ".", frm)};
}

std::string vfp_arith(Ctx &c) {
    const std::string &base = c.base;
    auto &regs = c.regs;
    if (base == "vdup" || base == "vmov") throw Unsupported{cat(base, " scalar form")};
    if (one_of(base, {"vadd", "vsub", "vmul", "vdiv", "vnmul"})) {
        unpack(regs, 3);
        const Reg &d = regs[0], &n = regs[1], &m = regs[2];
        const char *opr = base == "vadd" ? "+" : base == "vsub" ? "-" : base == "vdiv" ? "/" : "*";
        std::string e = cat(sv(n), " ", opr, " ", sv(m));
        return cat(sv(d), " = ", base == "vnmul" ? "-(" + e + ")" : e, ";");
    }
    if (one_of(base, {"vmla", "vmls", "vnmla", "vnmls"})) {
        unpack(regs, 3);
        const Reg &d = regs[0], &n = regs[1], &m = regs[2];
        std::string p = cat("(", sv(n), " * ", sv(m), ")"), e;
        if (base == "vmla") e = cat(sv(d), " + ", p);
        else if (base == "vmls") e = cat(sv(d), " - ", p);
        else if (base == "vnmla") e = cat("-", sv(d), " - ", p);
        else e = cat("-", sv(d), " + ", p);
        return cat(sv(d), " = ", e, ";");
    }
    if (one_of(base, {"vfma", "vfms", "vfnma", "vfnms"})) {
        unpack(regs, 3);
        const Reg &d = regs[0], &n = regs[1], &m = regs[2];
        const char *fn = d.kind == "s" ? "fmaf" : "fma";
        std::string nn = (base == "vfma" || base == "vfnms") ? sv(n) : "-" + sv(n);
        std::string dd = (base == "vfma" || base == "vfms") ? sv(d) : "-" + sv(d);
        return cat(sv(d), " = ", fn, "(", nn, ", ", sv(m), ", ", dd, ");");
    }
    if (one_of(base, {"vneg", "vabs", "vsqrt"})) {
        unpack(regs, 2);
        const Reg &d = regs[0], &m = regs[1];
        bool f = d.kind == "s";
        std::string e = base == "vneg" ? "-" + sv(m)
                      : base == "vabs" ? cat(f ? "fabsf" : "fabs", "(", sv(m), ")")
                                       : cat(f ? "vsqrt32" : "vsqrt64", "(", sv(m), ")");
        return cat(sv(d), " = ", e, ";");
    }
    if (base == "vcmp" || base == "vcmpe") {
        const Reg &d = at(regs, 0);
        std::string other = regs.size() > 1 ? sv(regs[1]) : "0.0";
        return cat("vfp_cmp(c, ", sv(d), ", ", other, ");");
    }
    if (base.compare(0, 4, "vsel") == 0) {
        unpack(regs, 3);
        const Reg &d = regs[0], &n = regs[1], &m = regs[2];
        std::string k = base.substr(4), cc;
        if (k == "eq") cc = "COND_EQ(c)";
        else if (k == "ge") cc = "COND_GE(c)";
        else if (k == "gt") cc = "COND_GT(c)";
        else if (k == "vs") cc = "COND_VS(c)";
        else key_error(k);
        return cat(bitsv(d), " = ", cc, " ? ", bitsv(n), " : ", bitsv(m), ";");
    }
    if (base == "vmaxnm" || base == "vminnm") {
        unpack(regs, 3);
        const Reg &d = regs[0], &n = regs[1], &m = regs[2];
        const char *fn = d.kind == "s" ? (base == "vmaxnm" ? "fmaxf" : "fminf") : (base == "vmaxnm" ? "fmax" : "fmin");
        return cat(sv(d), " = ", fn, "(", sv(n), ", ", sv(m), ");");
    }
    if (base.compare(0, 5, "vrint") == 0) {
        unpack(regs, 2);
        const Reg &d = regs[0], &m = regs[1];
        bool f = d.kind == "s";
        char k = sat(base, 5);
        const char *fn = k == 'a' ? "round" : k == 'n' ? "nearbyint" : k == 'p' ? "ceil" : k == 'm' ? "floor" : k == 'z' ? "trunc"
                       : k == 'r' ? "nearbyint" : k == 'x' ? "rint" : nullptr;
        if (!fn) key_error(std::string(1, k));
        return cat(sv(d), " = ", fn, f ? "f" : "", "(", sv(m), ");");
    }
    if (base.compare(0, 4, "vcvt") == 0) return vcvt(c);
    throw Unsupported{cat("vfp ", base)};
}

std::string neon_imm(Ctx &c, const std::string &dt, const Reg &d, const Val &imm) {
    std::string ct;
    long lb;
    unsigned long long v;
    if (dt == "f32") {
        float f = (float)imm.as_float();
        uint32_t u;
        memcpy(&u, &f, 4);
        v = u, ct = "uint32_t", lb = 4;
    } else {
        DTI t = DT(dt.empty() ? "i32" : dt);
        ct = t.ct, lb = t.lb;
        int64_t iv = imm.as_int();
        v = lb == 8 ? (unsigned long long)iv : (unsigned long long)iv & ((1ull << (8 * lb)) - 1);
        if (c.base == "vmov" && dt == "i64") v = (unsigned long long)iv;
    }
    TV u = UNSIGNED(lb);
    std::string X = cat(u.v, "(", d.off(), ")[i]"), e;
    if (c.base == "vmov") e = cat("(", ct, ")", v, "ull");
    else if (c.base == "vmvn") e = cat("(", ct, ")~", v, "ull");
    else if (c.base == "vorr") e = cat(X, " | (", ct, ")", v, "ull");
    else e = cat(X, " & (", ct, ")~", v, "ull");
    return loop(d, ct, lb, e);
}

std::string permute(Ctx &c, const std::string &dt, const std::vector<Reg> &vr) {
    unpack(vr, 2);
    const Reg &d = vr[0], &m = vr[1];
    long lb = DT(dt).lb;
    long L = d.size() / lb;
    TV u = UNSIGNED(lb);
    std::string ct = u.t;
    std::string pre = cat(ct, " a_[", L, "], b_[", L, "], x_[", L, "], y_[", L, "]; memcpy(a_, VB(", d.off(), "), ", d.size(),
                          "); memcpy(b_, VB(", m.off(), "), ", d.size(), ");");
    std::string body;
    if (c.base == "vzip")
        body = cat("for (int i = 0; i < ", L / 2, "; i++) { x_[2 * i] = a_[i]; x_[2 * i + 1] = b_[i]; y_[2 * i] = a_[i + ", L / 2,
                   "]; y_[2 * i + 1] = b_[i + ", L / 2, "]; }");
    else if (c.base == "vuzp")
        body = cat("for (int i = 0; i < ", L, "; i++) { ", ct, " s0_ = i < ", L / 2, " ? a_[2 * i] : b_[2 * (i - ", L / 2, ")]; ", ct,
                   " s1_ = i < ", L / 2, " ? a_[2 * i + 1] : b_[2 * (i - ", L / 2, ") + 1]; x_[i] = s0_; y_[i] = s1_; }");
    else
        body = cat("for (int i = 0; i < ", L, "; i += 2) { x_[i] = a_[i]; x_[i + 1] = b_[i]; y_[i] = a_[i + 1]; y_[i + 1] = b_[i + 1]; }");
    return cat("{ ", pre, " ", body, " memcpy(VB(", d.off(), "), x_, ", d.size(), "); memcpy(VB(", m.off(), "), y_, ", d.size(), "); }");
}

std::string shift_imm(Ctx &c, const std::string &dt, const std::vector<Reg> &vr, const Val &immv) {
    const Reg &d = at(vr, 0), &m = at(vr, -1);
    DTI t = DT(dt);
    std::string ct = t.ct, view = t.view;
    long lb = t.lb;
    TV u = UNSIGNED(lb);
    SIGNED(lb);
    std::string X = cat(view, "(", m.off(), ")[i]");
    std::string D = cat(view, "(", d.off(), ")[i]");
    long bitsz = 8 * lb;
    int64_t imm = need_int(immv);
    const std::string &base = c.base;
    if (base == "vshl") return loop(d, u.t, lb, imm < bitsz ? cat("(", u.t, ")(", u.v, "(", m.off(), ")[i] << ", imm, ")") : std::string("0"));
    if (one_of(base, {"vshr", "vsra", "vrshr", "vrsra"})) {
        bool sg = sat(dt, 0) == 's';
        std::string wt = lb == 8 ? (sg ? "__int128" : "unsigned __int128") : (sg ? "int64_t" : "uint64_t");
        std::string rnd = (base == "vrshr" || base == "vrsra") ? cat(" + ((", wt, ")1 << ", imm - 1, ")") : std::string();
        std::string e;
        if (sg) e = cat("(", ct, ")(((", wt, ")", X, rnd, ") >> ", !rnd.empty() ? imm : std::min<int64_t>(imm, bitsz - 1), ")");
        else e = (imm < bitsz || !rnd.empty()) ? cat("(", ct, ")(((", wt, ")", X, rnd, ") >> ", imm, ")") : std::string("0");
        if (base == "vsra" || base == "vrsra") e = cat("(", ct, ")(", D, " + ", e, ")");
        return loop(d, ct, lb, e);
    }
    using u128 = unsigned __int128;
    u128 full = bitsz >= 64 ? (u128)~0ull : (((u128)1 << bitsz) - 1);
    if (base == "vsli") {
        unsigned long long mask = 0;
        if (imm) {
            if (bitsz - imm < 0) throw PyFatal("ValueError", "negative shift count");
            mask = (unsigned long long)(bitsz - imm >= 128 ? 0 : full >> (bitsz - imm));
        }
        return loop(d, u.t, lb, cat("(", u.t, ")((", u.v, "(", m.off(), ")[i] << ", imm, ") | (", u.v, "(", d.off(), ")[i] & ", mask, "ull))"));
    }
    if (base == "vsri") {
        unsigned long long keep = 0;
        if (imm) {
            if (bitsz - imm < 0) throw PyFatal("ValueError", "negative shift count");
            keep = (unsigned long long)(bitsz - imm >= 64 ? 0 : ((full << (bitsz - imm)) & full));
        }
        return loop(d, u.t, lb, cat("(", u.t, ")((", u.v, "(", m.off(), ")[i] >> ", imm, ") | (", u.v, "(", d.off(), ")[i] & ", keep, "ull))"));
    }
    throw Unsupported{cat("neon shift ", base)};
}

std::string widen_narrow(Ctx &c, const std::string &dt, const std::vector<Reg> &vr, const Val &immv) {
    DTI t = DT(dt);
    std::string view = t.view;
    long lb = t.lb;
    bool sg = sat(dt, 0) == 's';
    bool has_wide = lb < 8;
    TV wide{};
    if (has_wide) wide = sg ? SIGNED(lb * 2) : UNSIGNED(lb * 2);
    if (lb > 1) (void)(sg ? SIGNED(lb / 2) : UNSIGNED(lb / 2));
    auto W = [&]() -> const TV & {
        if (!has_wide) none_subscript();
        return wide;
    };
    const std::string &base = c.base;
    if (base == "vmovl" || base == "vshll") {
        unpack(vr, 2);
        const Reg &d = vr[0], &m = vr[1];
        std::string sh = immv.truthy() ? cat(" << ", immv.str()) : std::string();
        std::string w0 = W().t;
        return loop(d, w0, lb * 2, cat("(", w0, ")((", w0, ")", view, "(", m.off(), ")[i]", sh, ")"), 8 / lb);
    }
    if (one_of(base, {"vaddl", "vsubl", "vmull", "vmlal", "vmlsl"})) {
        unpack(vr, 3);
        const Reg &d = vr[0], &n = vr[1], &m = vr[2];
        std::string M = m.lane >= 0 ? cat(view, "(", m.off(), ")[", m.lane, "]") : cat(view, "(", m.off(), ")[i]");
        std::string N = cat("(", W().t, ")", view, "(", n.off(), ")[i]");
        std::string Mw = cat("(", W().t, ")", M);
        std::string Dd = cat(W().v, "(", d.off(), ")[i]");
        std::string e = base == "vaddl" ? cat(N, " + ", Mw) : base == "vsubl" ? cat(N, " - ", Mw) : base == "vmull" ? cat(N, " * ", Mw)
                      : base == "vmlal" ? cat(Dd, " + ", N, " * ", Mw) : cat(Dd, " - ", N, " * ", Mw);
        if (base == "vmull" && dt == "p8") e = cat("pmull8(", N, ", ", Mw, ")");
        return loop(d, W().t, lb * 2, cat("(", W().t, ")(", e, ")"), 8 / lb);
    }
    if (base == "vaddw" || base == "vsubw") {
        unpack(vr, 3);
        const Reg &d = vr[0], &n = vr[1], &m = vr[2];
        const char *opn = base == "vaddw" ? "+" : "-";
        std::string w0 = W().t;
        return loop(d, w0, lb * 2, cat("(", w0, ")(", W().v, "(", n.off(), ")[i] ", opn, " (", w0, ")", view, "(", m.off(), ")[i])"), 8 / lb);
    }
    if (base == "vpaddl") {
        unpack(vr, 2);
        const Reg &d = vr[0], &m = vr[1];
        long L = d.size() / (lb * 2);
        std::string w0 = W().t;
        return loop(d, w0, lb * 2, cat("(", w0, ")((", w0, ")", view, "(", m.off(), ")[2 * i] + (", w0, ")", view, "(", m.off(), ")[2 * i + 1])"), L);
    }
    unpack(vr, 2);
    const Reg &d = vr[0], &m = vr[1];
    std::string nt = (!sg || one_of(base, {"vmovn", "vshrn", "vrshrn"})) ? UNSIGNED(lb / 2).t : SIGNED(lb / 2).t;
    std::string X = cat(view, "(", m.off(), ")[i]");
    int64_t sh = immv.truthy() ? need_int(immv) : 0;
    std::string rnd = (one_of(base, {"vrshrn", "vqrshrn", "vqrshrun"}) && sh) ? cat(" + ((int64_t)1 << ", sh - 1, ")") : std::string();
    std::string val = (sg || base == "vqshrun" || base == "vqrshrun")
                          ? cat("(((int64_t)", X, rnd, ") >> ", sh, ")")
                          : cat("(int64_t)(((uint64_t)", X, py_replace(rnd, "int64_t", "uint64_t"), ") >> ", sh, ")");
    if (one_of(base, {"vmovn", "vshrn", "vrshrn"})) return loop(d, nt, lb / 2, cat("(", nt, ")", val), d.size() / (lb / 2));
    long bitsn = 4 * lb;
    long long lo, hi;
    if (one_of(base, {"vqmovun", "vqshrun", "vqrshrun"})) {
        lo = 0, hi = (1ll << bitsn) - 1;
        nt = UNSIGNED(lb / 2).t;
    } else if (sg) {
        lo = -(1ll << (bitsn - 1)), hi = (1ll << (bitsn - 1)) - 1;
    } else {
        lo = 0, hi = (1ll << bitsn) - 1;
    }
    return loop(d, nt, lb / 2, cat("(", nt, ")sat_i64(", val, ", ", lo, "ll, ", hi, "ll)"), d.size() / (lb / 2));
}

std::string vldst(Ctx &c) {
    const std::string &dt = at(c.dts, -1);
    long lb = DT(dt).lb;
    const std::string &base = c.base;
    bool load = base.compare(0, 3, "vld") == 0;
    int nstruct = sat(base, 3) - '0';
    const Mem *mem = nullptr;
    for (auto &o : c.ops)
        if (o.t == O_MEM) { mem = &o.mem; break; }
    if (!mem) throw PyFatal("StopIteration", "no memory operand");
    int rn = CORE(mem->base);
    if (rn == 15) throw Unsupported{cat(base, " with pc base")};
    std::vector<const Reg *> post;
    for (auto &r : c.regs)
        if (r.core) post.push_back(&r);
    std::vector<long> dl;
    long lane = -1;
    bool alllanes = false;
    const char *os = c.ins->op_str;
    const char *lb_ = strchr(os, '{');
    const char *rb_ = lb_ ? strchr(lb_ + 1, '}') : nullptr;
    if (!lb_ || !rb_) throw PyErr{"AttributeError", "'NoneType' object has no attribute 'group'"};
    std::string inner(lb_ + 1, rb_);
    size_t p = 0;
    while (true) {
        size_t q = inner.find(',', p);
        std::string it = inner.substr(p, q == std::string::npos ? std::string::npos : q - p);
        // it.strip(), then ([dq])(\d+)(?:\[(\d*)\])?$
        size_t b = 0, e = it.size();
        auto ws = [](char ch) { return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f' || (ch >= 0x1c && ch <= 0x1f); };
        while (b < e && ws(it[b])) b++;
        while (e > b && ws(it[e - 1])) e--;
        std::string s = it.substr(b, e - b);
        bool ok = s.size() >= 2 && (s[0] == 'd' || s[0] == 'q');
        size_t k = 1;
        while (ok && k < s.size() && s[k] >= '0' && s[k] <= '9') k++;
        ok = ok && k > 1;
        bool has_ln = false;
        std::string ln;
        if (ok && k < s.size()) {
            if (s[k] != '[') ok = false;
            else {
                size_t j = k + 1;
                while (j < s.size() && s[j] >= '0' && s[j] <= '9') j++;
                if (j + 1 == s.size() && s[j] == ']') { has_ln = true; ln = s.substr(k + 1, j - k - 1); }
                else ok = false;
            }
        }
        if (!ok) throw Unsupported{cat(base, " list item ", py_repr_str(it))};
        long n = std::stol(s.substr(1, k - 1));
        if (has_ln) {
            if (ln.empty()) alllanes = true;
            else lane = std::stol(ln);
        }
        if (s[0] == 'q') { dl.push_back(2 * n); dl.push_back(2 * n + 1); }
        else dl.push_back(n);
        if (q == std::string::npos) break;
        p = q + 1;
    }
    TV u = UNSIGNED(lb);
    std::vector<std::string> st{cat("uint32_t b_ = c->r[", rn, "];")};
    long total;
    if (alllanes) {
        for (size_t k = 0; k < dl.size(); k++) {
            long e = nstruct == 1 ? 0 : (long)k;
            st.push_back(cat("{ ", u.t, " t_; memcpy(&t_, (void *)GP(b_ + ", e * lb, "), ", lb, "); for (int i = 0; i < ", 8 / lb, "; i++) ",
                             u.v, "(", 8 * dl[k], ")[i] = t_; }"));
        }
        total = lb * nstruct;
    } else if (lane >= 0) {
        if ((long)dl.size() != nstruct) throw Unsupported{cat(base, " lane list of ", dl.size())};
        for (size_t k = 0; k < dl.size(); k++) {
            if (load) st.push_back(cat("memcpy(&", u.v, "(", 8 * dl[k], ")[", lane, "], (void *)GP(b_ + ", (long)k * lb, "), ", lb, ");"));
            else st.push_back(cat("memcpy((void *)GP(b_ + ", (long)k * lb, "), &", u.v, "(", 8 * dl[k], ")[", lane, "], ", lb, ");"));
        }
        total = lb * nstruct;
    } else if (nstruct == 1) {
        for (size_t k = 0; k < dl.size(); k++)
            st.push_back(load ? cat("memcpy(VB(", 8 * dl[k], "), (void *)GP(b_ + ", 8 * k, "), 8);")
                              : cat("memcpy((void *)GP(b_ + ", 8 * k, "), VB(", 8 * dl[k], "), 8);"));
        total = 8 * (long)dl.size();
    } else {
        long L = 8 / lb;
        if ((long)dl.size() != nstruct && !((long)dl.size() == 2 * nstruct && nstruct == 2))
            throw Unsupported{cat(base, " register list of ", dl.size())};
        long per = nstruct;
        if (dl.size() == 4 && nstruct == 2) dl = {dl[0], dl[2], dl[1], dl[3]};
        for (long g = 0; g < (long)dl.size() / per; g++)
            for (long k = 0; k < per; k++) {
                long dn = dl[(size_t)(g * per + k)];
                if (load)
                    st.push_back(cat("for (int j = 0; j < ", L, "; j++) memcpy(VB(", 8 * dn, ") + j * ", lb, ", (void *)GP(b_ + ", g * 8 * per,
                                     " + (j * ", per, " + ", k, ") * ", lb, "), ", lb, ");"));
                else
                    st.push_back(cat("for (int j = 0; j < ", L, "; j++) memcpy((void *)GP(b_ + ", g * 8 * per, " + (j * ", per, " + ", k,
                                     ") * ", lb, "), VB(", 8 * dn, ") + j * ", lb, ", ", lb, ");"));
            }
        total = 8 * (long)dl.size();
    }
    if (!post.empty()) st.push_back(cat("c->r[", rn, "] = b_ + c->r[", post[0]->n, "];"));
    else if (c.ins->detail->arm.writeback) st.push_back(cat("c->r[", rn, "] = b_ + ", total, ";"));
    return "{ " + join(st, " ") + " }";
}

std::string neon(Ctx &c) {
    const std::string &base = c.base;
    auto &regs = c.regs;
    std::string dt = c.dts.empty() ? "" : c.dts.back();
    // crypto: mnemonic -> (helper, op, shape)
    static const struct { const char *k, *fn; int op; bool dnm; } CRYPTO[] = {
        {"aese", "sv_aes", 0, false}, {"aesd", "sv_aes", 1, false}, {"aesmc", "sv_aes", 2, false}, {"aesimc", "sv_aes", 3, false},
        {"sha1c", "sv_sha1hash", 0, true}, {"sha1p", "sv_sha1hash", 1, true}, {"sha1m", "sv_sha1hash", 2, true},
        {"sha256h", "sv_sha256hash", 1, true}, {"sha256h2", "sv_sha256hash", 0, true}, {"sha1su0", "sv_sha_misc", 0, true},
        {"sha1su1", "sv_sha_misc", 1, false}, {"sha256su0", "sv_sha_misc", 2, false}, {"sha256su1", "sv_sha_misc", 3, true},
        {"sha1h", "sv_sha_misc", 4, false}};
    for (auto &cr : CRYPTO) {
        if (base != cr.k) continue;
        std::vector<Reg> q;
        for (auto &r : regs)
            if (r.kind == "q") q.push_back(r);
        std::string fn = cr.fn;
        if (!cr.dnm) {
            unpack(q, 2);
            return cat(fn, "(c->v.b, ", cr.op, ", ", q[0].n, ", ", q[1].n, fn != "sv_aes" ? cat(", ", q[1].n, ");") : std::string(");"));
        }
        unpack(q, 3);
        return cat(fn, "(c->v.b, ", cr.op, ", ", q[0].n, ", ", q[1].n, ", ", q[2].n, ");");
    }
    std::vector<Reg> vr;
    auto make_vr = [&]() {
        vr.clear();
        for (auto &r : regs)
            if (py_in(r.kind, "dq")) vr.push_back(r);
    };
    if (base == "vqdmulh" || base == "vqrdmulh") {
        make_vr();
        unpack(vr, 3);
        const Reg &d = vr[0], &n = vr[1], &m = vr[2];
        DTI t = DT(dt);
        long bits_ = 8 * t.lb;
        std::string M = m.lane >= 0 ? cat(t.view, "(", m.off(), ")[", m.lane, "]") : cat(t.view, "(", m.off(), ")[i]");
        std::string rnd = base == "vqrdmulh" ? cat(" + ((int64_t)1 << ", bits_ - 1, ")") : std::string();
        long long lo = -(1ll << (bits_ - 1)), hi = (long long)((1ull << (bits_ - 1)) - 1);
        std::string e = cat("(", t.ct, ")sat_i64((2 * (int64_t)", t.view, "(", n.off(), ")[i] * (int64_t)", M, rnd, ") >> ", bits_, ", ", lo,
                            "ll, ", hi, "ll)");
        return loop(d, t.ct, t.lb, e);
    }
    if (one_of(base, {"vabdl", "vabal", "vpadal", "vaba"})) {
        make_vr();
        DTI t = DT(dt);
        bool sg = sat(dt, 0) == 's';
        std::string view = t.view, ct = t.ct;
        long lb = t.lb;
        if (base == "vaba") {
            unpack(vr, 3);
            const Reg &d = vr[0], &n = vr[1], &m = vr[2];
            std::string N = cat(view, "(", n.off(), ")[i]"), M = cat(view, "(", m.off(), ")[i]"), D = cat(view, "(", d.off(), ")[i]");
            return loop(d, ct, lb, cat("(", ct, ")(", D, " + (", N, " > ", M, " ? (int64_t)", N, " - ", M, " : (int64_t)", M, " - ", N, "))"));
        }
        TV wv = sg ? SIGNED(lb * 2) : UNSIGNED(lb * 2);
        if (base == "vpadal") {
            unpack(vr, 2);
            const Reg &d = vr[0], &m = vr[1];
            long L = d.size() / (lb * 2);
            return loop(d, wv.t, lb * 2, cat("(", wv.t, ")(", wv.v, "(", d.off(), ")[i] + (", wv.t, ")", view, "(", m.off(), ")[2 * i] + (", wv.t,
                                              ")", view, "(", m.off(), ")[2 * i + 1])"), L);
        }
        unpack(vr, 3);
        const Reg &d = vr[0], &n = vr[1], &m = vr[2];
        std::string N = cat("(int64_t)", view, "(", n.off(), ")[i]"), M = cat("(int64_t)", view, "(", m.off(), ")[i]");
        std::string ab = cat("(", N, " > ", M, " ? ", N, " - ", M, " : ", M, " - ", N, ")");
        std::string e = base == "vabal" ? cat("(", wv.t, ")(", wv.v, "(", d.off(), ")[i] + ", ab, ")") : cat("(", wv.t, ")", ab);
        return loop(d, wv.t, lb * 2, e, 8 / lb);
    }
    if (one_of(base, {"vld1", "vst1", "vld2", "vst2", "vld3", "vst3", "vld4", "vst4"})) return vldst(c);
    make_vr();
    Val imm = first_val(c, true);
    if (one_of(base, {"vmov", "vmvn", "vorr", "vbic"}) && imm.t != 0 && vr.size() == 1) {
        uint32_t w_;
        memcpy(&w_, c.ins->bytes, 4);
        if (base == "vmov" && dt == "i64") {
            uint32_t i8 = (w_ >> 24 & 1) << 7 | (w_ >> 16 & 7) << 4 | (w_ & 15);
            uint64_t s = 0;
            for (int k = 0; k < 8; k++)
                if (i8 >> k & 1) s += 0xFFull << (8 * k);
            imm = Val{1, (int64_t)s, 0};
        }
        return neon_imm(c, dt, vr[0], imm);
    }
    if (base == "vdup") {
        const Reg &d = at(vr, 0);
        DTI t = DT(dt);
        std::string src;
        if (regs.size() == 2 && regs[1].core) src = cat("(", t.ct, ")", corev(regs[1], c.a));
        else {
            const Reg &s = at(regs, 1);
            src = cat(t.view, "(", s.off(), ")[", s.lane, "]");
        }
        return cat("{ ", t.ct, " t_ = ", src, "; for (int i = 0; i < ", d.size() / t.lb, "; i++) ", t.view, "(", d.off(), ")[i] = t_; }");
    }
    if ((base == "vmov" || base == "vswp") && vr.size() == 2 && imm.t == 0) {
        const Reg &d = vr[0], &m = vr[1];
        if (base == "vswp")
            return cat("{ uint8_t t_[", d.size(), "]; memcpy(t_, VB(", d.off(), "), ", d.size(), "); memmove(VB(", d.off(), "), VB(", m.off(), "), ",
                       d.size(), "); memcpy(VB(", m.off(), "), t_, ", d.size(), "); }");
        return cat("memmove(VB(", d.off(), "), VB(", m.off(), "), ", d.size(), ");");
    }
    if (one_of(base, {"vand", "vorr", "veor", "vbic", "vorn", "vbsl", "vbit", "vbif"}) && vr.size() == 3) {
        const Reg &d = vr[0], &n = vr[1], &m = vr[2];
        std::string N = cat("VU64(", n.off(), ")[i]"), M = cat("VU64(", m.off(), ")[i]"), D = cat("VU64(", d.off(), ")[i]"), e;
        if (base == "vand") e = cat(N, " & ", M);
        else if (base == "vorr") e = cat(N, " | ", M);
        else if (base == "veor") e = cat(N, " ^ ", M);
        else if (base == "vbic") e = cat(N, " & ~", M);
        else if (base == "vorn") e = cat(N, " | ~", M);
        else if (base == "vbsl") e = cat("(", D, " & ", N, ") | (~", D, " & ", M, ")");
        else if (base == "vbit") e = cat("(", N, " & ", M, ") | (", D, " & ~", M, ")");
        else e = cat("(", D, " & ", M, ") | (", N, " & ~", M, ")");
        return loop(d, "uint64_t", 8, e);
    }
    if (base == "vmvn" && vr.size() == 2) return loop(vr[0], "uint64_t", 8, cat("~VU64(", vr[1].off(), ")[i]"));
    if (base == "vext") {
        unpack(vr, 3);
        const Reg &d = vr[0], &n = vr[1], &m = vr[2];
        DTI t;
        long lb = dt_find(dt, t) ? t.lb : 1;
        if (imm.t == 0) type_error_bin("*", imm, "int");
        std::string k = imm.t == 1 ? std::to_string(imm.i * lb) : py_float_repr(imm.f * lb);
        return cat("{ uint8_t s_[", 2 * d.size(), "], t_[", d.size(), "]; memcpy(s_, VB(", n.off(), "), ", d.size(), "); memcpy(s_ + ", d.size(),
                   ", VB(", m.off(), "), ", d.size(), "); memcpy(t_, s_ + ", k, ", ", d.size(), "); memcpy(VB(", d.off(), "), t_, ", d.size(), "); }");
    }
    if (one_of(base, {"vzip", "vuzp", "vtrn"})) return permute(c, dt, vr);
    if (base == "vtbl" || base == "vtbx") {
        const Reg &d = at(vr, 0), &m = at(vr, -1);
        std::vector<std::string> l;
        for (size_t i = 1; i + 1 < vr.size(); i++) l.push_back(cat("memcpy(t_ + ", 8 * (i - 1), ", VB(", vr[i].off(), "), 8);"));
        long n = 8 * (long)l.size();
        std::string miss = base == "vtbx" ? cat("VU8(", d.off(), ")[i]") : "0";
        return cat("{ uint8_t t_[", n, "], r_[8]; ", join(l, " "), " for (int i = 0; i < 8; i++) { uint8_t x_ = VU8(", m.off(), ")[i]; r_[i] = x_ < ",
                   n, " ? t_[x_] : ", miss, "; } memcpy(VB(", d.off(), "), r_, 8); }");
    }
    if (one_of(base, {"vrev16", "vrev32", "vrev64"})) {
        unpack(vr, 2);
        const Reg &d = vr[0], &m = vr[1];
        long grp = std::stol(base.substr(4)) / 8;
        long lb = DT(dt).lb;
        long per = grp / lb;
        return cat("{ uint8_t t_[", d.size(), "]; for (int g = 0; g < ", d.size(), "; g += ", grp, ") for (int e = 0; e < ", per,
                   "; e++) memcpy(t_ + g + e * ", lb, ", VB(", m.off(), ") + g + (", per, " - 1 - e) * ", lb, ", ", lb, "); memcpy(VB(", d.off(),
                   "), t_, ", d.size(), "); }");
    }
    if (base == "vcvt" && vr.size() == 2) {
        const Reg &d = vr[0], &m = vr[1];
        const std::string &to = at(c.dts, 0), &frm = at(c.dts, 1);
        long L = d.size() / 4;
        std::string sc, dv;
        if (imm.truthy()) {
            int64_t fb = need_int(imm);
            if (fb < 0) throw PyFatal("ValueError", "negative shift count");
            std::string f = py_float_repr(std::ldexp(1.0, (int)fb));
            sc = " * " + f, dv = " / " + f + "f";
        }
        if (to == "f32" && (frm == "s32" || frm == "u32")) return loop(d, "float", 4, cat("(float)", DT(frm).view, "(", m.off(), ")[i]", dv), L);
        if ((to == "s32" || to == "u32") && frm == "f32")
            return loop(d, "uint32_t", 4, cat("(uint32_t)", to == "s32" ? "f2s32" : "f2u32", "((double)VF32(", m.off(), ")[i]", sc, ")"), L);
        if (to == "f16" && frm == "f32")
            return cat("{ uint16_t t_[4]; for (int i = 0; i < 4; i++) t_[i] = f2h(VF32(", m.off(), ")[i]); memcpy(VB(", d.off(), "), t_, 8); }");
        if (to == "f32" && frm == "f16")
            return cat("{ float t_[4]; for (int i = 0; i < 4; i++) t_[i] = h2f(VU16(", m.off(), ")[i]); memcpy(VB(", d.off(), "), t_, 16); }");
        throw Unsupported{cat("neon vcvt ", to, ".", frm)};
    }
    if (one_of(base, {"vmovl", "vmovn", "vqmovn", "vqmovun", "vshll", "vshrn", "vrshrn", "vqshrn", "vqrshrn", "vqshrun", "vqrshrun",
                      "vaddl", "vsubl", "vaddw", "vsubw", "vmull", "vmlal", "vmlsl", "vpaddl"}))
        return widen_narrow(c, dt, vr, imm);
    if (one_of(base, {"vshl", "vshr", "vsra", "vrshr", "vrsra", "vsli", "vsri", "vqshl"}) && imm.t != 0) return shift_imm(c, dt, vr, imm);
    if (one_of(base, {"vpadd", "vpmax", "vpmin"})) {
        unpack(vr, 3);
        const Reg &d = vr[0], &n = vr[1], &m = vr[2];
        DTI t = DT(dt);
        std::string ct = t.ct;
        long L = 8 / t.lb;
        std::string fn = base == "vpadd" ? "x_ + y_" : base == "vpmax" ? "x_ > y_ ? x_ : y_" : "x_ < y_ ? x_ : y_";
        if (ct == "float") fn = base == "vpadd" ? std::string("neon_f(neon_z(x_) + neon_z(y_))") : cat("neon_f(neon_", base.substr(2), "f(x_, y_))");
        return cat("{ ", ct, " t_[", L, "]; for (int i = 0; i < ", L, "; i++) { const ", ct, " *s_ = i < ", L / 2, " ? ", t.view, "(", n.off(), ") : ",
                   t.view, "(", m.off(), "); int j = (i % ", L / 2, ") * 2; ", ct, " x_ = s_[j], y_ = s_[j + 1]; t_[i] = ", fn,
                   "; } memcpy(VB(", d.off(), "), t_, 8); }");
    }
    static const struct { const char *k, *e; } UNARY[] = {{"vneg", "-X"}, {"vabs", "ABS"}, {"vrecpe", "frecpe32(X)"}, {"vrsqrte", "frsqrte32(X)"},
                                                         {"vcnt", "CNT"}, {"vclz", "CLZ"}, {"vqabs", "ABS"}, {"vqneg", "-X"}};
    for (auto &un : UNARY) {
        if (base != un.k || vr.size() != 2) continue;
        const Reg &d = vr[0], &m = vr[1];
        DTI t = DT(dt);
        std::string ct = t.ct;
        std::string X = cat(t.view, "(", m.off(), ")[i]");
        std::string e = un.e;
        if ((base == "vrecpe" || base == "vrsqrte") && ct != "float") e = base == "vrecpe" ? "urecpe32(X)" : "ursqrte32(X)";
        if (e == "ABS") e = ct == "float" ? cat("fabsf(", X, ")") : cat("(", X, " < 0 ? -", X, " : ", X, ")");
        else if (e == "CNT") e = cat("(uint8_t)__builtin_popcount(", X, ")");
        else if (e == "CLZ") e = cat("(", X, " ? __builtin_clz((uint32_t)", X, ") - ", 32 - 8 * t.lb, " : ", 8 * t.lb, ")");
        else e = py_replace(e, "X", X);
        return loop(d, ct, t.lb, e);
    }
    if (one_of(base, {"vceq", "vcge", "vcgt", "vcle", "vclt", "vtst"}) && vr.size() >= 1) {
        const Reg &d = vr[0];
        const Reg &n = at(vr, 1);
        DTI t = DT(dt);
        std::string ct = t.ct, ut = UNSIGNED(t.lb).t;
        std::string N = cat(t.view, "(", n.off(), ")[i]");
        std::string M = vr.size() > 2 ? cat(t.view, "(", vr[2].off(), ")[i]") : std::string("0");
        if (ct == "float") {
            N = "neon_z(" + N + ")";
            M = vr.size() > 2 ? "neon_z(" + M + ")" : std::string("0");
        }
        const char *opr = base == "vceq" ? "==" : base == "vcge" ? ">=" : base == "vcgt" ? ">" : base == "vcle" ? "<=" : base == "vclt" ? "<" : "None";
        std::string e = base == "vtst" ? cat("((", N, " & ", M, ") ? (", ut, ")~0ull : 0)") : cat("(", N, " ", opr, " ", M, " ? (", ut, ")~0ull : 0)");
        return loop(d, ut, t.lb, e);
    }
    static const struct { const char *k, *e; } BINARY[] = {
        {"vadd", "N + M"}, {"vsub", "N - M"}, {"vmul", "N * M"}, {"vmax", "MAX"}, {"vmin", "MIN"}, {"vabd", "ABD"},
        {"vrecps", "frecps32(N, M)"}, {"vrsqrts", "frsqrts32(N, M)"}, {"vmla", "D + N * M"}, {"vmls", "D - N * M"},
        {"vfma", "fmaf(N, M, D)"}, {"vfms", "fmaf(-N, M, D)"}, {"vhadd", "HADD"}, {"vrhadd", "RHADD"},
        {"vmaxnm", "fmaxf(N, M)"}, {"vminnm", "fminf(N, M)"}, {"vqadd", "QADD"}, {"vqsub", "QSUB"},
        {"vshl", "SHL"}, {"vrshl", "RSHL"}, {"vhsub", "HSUB"}};
    for (auto &bi : BINARY) {
        if (base != bi.k || vr.size() != 3) continue;
        const Reg &d = vr[0], &n = vr[1], &m = vr[2];
        DTI t = DT(dt);
        std::string ct = t.ct, view = t.view;
        long lb = t.lb;
        std::string N = cat(view, "(", n.off(), ")[i]");
        std::string M = m.lane >= 0 ? cat(view, "(", m.off(), ")[", m.lane, "]") : cat(view, "(", m.off(), ")[i]");
        std::string D = cat(view, "(", d.off(), ")[i]");
        std::string e = bi.e;
        if (ct == "float" && one_of(base, {"vadd", "vsub", "vmul", "vabd", "vrecps", "vrsqrts", "vmla", "vmls", "vfma", "vfms"})) {
            N = "neon_z(" + N + ")", M = "neon_z(" + M + ")", D = "neon_z(" + D + ")";
            if (base == "vmul") e = "neon_mulf(N, M)";
            else if (base == "vmla") e = "D + neon_f(neon_mulf(N, M))";
            else if (base == "vmls") e = "D - neon_f(neon_mulf(N, M))";
            else if (base == "vfma") e = "neon_fmaf(N, M, D)";
            else if (base == "vfms") e = "neon_fmaf(-N, M, D)";
        }
        if ((e == "MAX" || e == "MIN") && ct == "float") e = cat("neon_", e == "MAX" ? "max" : "min", "f(", N, ", ", M, ")");
        else if (e == "MAX") e = cat("(", N, " > ", M, " ? ", N, " : ", M, ")");
        else if (e == "MIN") e = cat("(", N, " < ", M, " ? ", N, " : ", M, ")");
        else if (e == "ABD") e = ct == "float" ? cat("fabsf(", N, " - ", M, ")") : cat("(", ct, ")(", N, " > ", M, " ? (int64_t)", N, " - ", M, " : (int64_t)", M, " - ", N, ")");
        else if (base == "vmul" && dt == "p8") e = cat("pmul8(", N, ", ", M, ")");
        else if (e == "HADD") e = cat("(", ct, ")(((int64_t)", N, " + (int64_t)", M, ") >> 1)");
        else if (e == "HSUB") e = cat("(", ct, ")(((int64_t)", N, " - (int64_t)", M, ") >> 1)");
        else if (e == "RHADD") e = cat("(", ct, ")(((int64_t)", N, " + (int64_t)", M, " + 1) >> 1)");
        else if (e == "QADD" || e == "QSUB") {
            if (lb == 8) throw Unsupported{"vqadd 64"};
            long bl = DT(dt).lb * 8;
            long long lo, hi;
            if (sat(dt, 0) == 'u') lo = 0, hi = (1ll << bl) - 1;
            else lo = -(1ll << (bl - 1)), hi = (1ll << (bl - 1)) - 1;
            e = cat("(", ct, ")sat_i64((int64_t)", N, " ", e == "QADD" ? "+" : "-", " (int64_t)", M, ", ", lo, "ll, ", hi, "ll)");
        } else if (e == "SHL" || e == "RSHL") {
            e = cat("(", ct, ")", e == "SHL" ? "vshl_lane" : "vrshl_lane", "((uint64_t)", N, ", (int8_t)VU8(", m.off(), ")[i * ", lb, "], ", 8 * lb, ", ",
                    sat(dt, 0) == 's' ? 1 : 0, ")");
        } else {
            if (e.find('D') != std::string::npos) e = py_replace(py_replace(py_replace(e, "N", N), "M", M), "D", D);
            else e = py_replace(py_replace(e, "N", N), "M", M);
        }
        if (ct == "float") e = "neon_f(" + e + ")";
        return loop(d, ct, lb, e);
    }
    throw Unsupported{cat("neon ", base, ".", join(c.dts, "."))};
}

std::string lower(Ctx &c) {
    const std::string &base = c.base;
    auto &regs = c.regs;
    if (base == "vldr" || base == "vstr") {
        const Reg &r = at(regs, 0);
        bool hl;
        int64_t lit = 0;
        std::string ea = mem_ea(as_mem(at(c.ops, 1)), c.a, hl, lit);
        bool s = r.kind == "s";
        if (hl) {
            c.lits.push_back(lit);
            if (!s) c.lits.push_back(lit + 4);
        }
        if (base == "vldr") return cat(bitsv(r), " = ", s ? "LD32" : "LD64", "(", ea, ");");
        return cat(s ? "ST32" : "ST64", "(", ea, ", ", bitsv(r), ");");
    }
    if (one_of(base, {"vpush", "vpop", "vldmia", "vstmia", "vldmdb", "vstmdb"})) return vldm(c);
    if (base == "vmov" && !c.neon && !(regs.size() == 2 && regs[0].kind == "q")) return vmov(c);
    if (base == "vmrs" || base == "vmsr" || base == "fmstat") return vmrs(c);
    if (base == "vdup") return neon(c);
    if (!c.neon && one_of(base, {"vadd", "vsub", "vmul", "vdiv", "vnmul", "vmla", "vmls", "vnmla", "vnmls", "vfma", "vfms", "vfnma", "vfnms",
                                 "vneg", "vabs", "vsqrt", "vcmp", "vcmpe", "vcvt", "vcvtr", "vcvtb", "vcvtt", "vseleq", "vselge", "vselgt",
                                 "vselvs", "vmaxnm", "vminnm", "vrinta", "vrintn", "vrintp", "vrintm", "vrintz", "vrintr", "vrintx", "vcvta",
                                 "vcvtn", "vcvtp", "vcvtm", "vdup", "vmov"})) {
        bool all = true;
        for (auto &r : regs) all &= py_in(r.kind, "sdr");
        if (all) return vfp_arith(c);
    }
    return neon(c);
}

}  // namespace

VfpLifter::VfpLifter() {
    csh h;
    if (cs_open(CS_ARCH_ARM, (cs_mode)(CS_MODE_ARM | CS_MODE_V8), &h) != CS_ERR_OK) throw std::runtime_error("cs_open failed");
    cs_option(h, CS_OPT_DETAIL, CS_OPT_ON);
    md_ = h;
    insn_ = cs_malloc(h);
}
VfpLifter::~VfpLifter() {
    csh h = md_;
    cs_free((cs_insn *)insn_, 1);
    cs_close(&h);
}

Insn VfpLifter::lift(uint32_t w, uint32_t a, const std::string &cond) {
    uint8_t buf[4];
    memcpy(buf, &w, 4);
    const uint8_t *code = buf;
    size_t n = 4;
    uint64_t addr = a;
    cs_insn *ins = (cs_insn *)insn_;
    if (!cs_disasm_iter(md_, &code, &n, &addr, ins)) {
        char b[16];
        snprintf(b, sizeof b, "%08x", w);
        throw Unsupported{cat("capstone cannot decode ", b)};
    }
    Ctx c;
    c.ins = ins;
    c.w = w, c.a = a;
    std::string mn = ins->mnemonic;
    size_t dot = mn.find('.');
    c.base = mn.substr(0, dot);
    while (dot != std::string::npos) {
        size_t nx = mn.find('.', dot + 1);
        c.dts.push_back(mn.substr(dot + 1, nx == std::string::npos ? std::string::npos : nx - dot - 1));
        dot = nx;
    }
    const cs_arm &arm = ins->detail->arm;
    for (int i = 0; i < arm.op_count; i++) {
        const cs_arm_op &o = arm.operands[i];
        Op op{};
        if (o.type == ARM_OP_REG) {
            op.t = O_REG;
            op.reg = make_reg(cs_reg_name(md_, o.reg), o.vector_index);
            c.regs.push_back(op.reg);
        } else if (o.type == ARM_OP_IMM) {
            op.t = O_IMM, op.v = Val{1, (int64_t)o.imm, 0};
        } else if (o.type == ARM_OP_FP) {
            op.t = O_FP, op.v = Val{2, 0, o.fp};
        } else if (o.type == ARM_OP_MEM) {
            op.t = O_MEM;
            const char *bn = cs_reg_name(md_, o.mem.base);
            if (bn) op.mem.base = Name{false, bn};
            if (o.mem.index) {
                const char *xn = cs_reg_name(md_, o.mem.index);
                if (xn) op.mem.index = Name{false, xn};
            }
            op.mem.disp = o.mem.disp;
            op.mem.sub = o.subtracted;
        } else if (o.type == ARM_OP_SYSREG) {
            op.t = O_SYS, op.v = Val{1, (int64_t)o.reg, 0};
        } else {
            op.t = O_OTHER, op.v = Val{1, (int64_t)o.type, 0};
        }
        c.ops.push_back(std::move(op));
    }
    c.neon = ((w >> 28) == 0xF && (w & 0xFE000000) == 0xF2000000) || (w & 0xFF100000) == 0xF4000000;
    if (!c.neon && !cond.empty() && c.base.size() > 2) {
        std::string t = c.base.substr(c.base.size() - 2);
        if (one_of(t, {"eq", "ne", "cs", "hs", "cc", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le"}) &&
            c.base.compare(0, 4, "vsel") != 0)
            c.base = c.base.substr(0, c.base.size() - 2);
    }
    std::string lcode;
    try {
        lcode = lower(c);
    } catch (const PyErr &e) {
        throw Unsupported{cat(ins->mnemonic, " ", ins->op_str, ": ", e.type, " ", e.msg)};
    }
    Insn r;
    r.kind = K_OP;
    r.code = wrap(cond, lcode);
    r.lits = c.lits;
    r.name = c.base;
    return r;
}

}  // namespace glgen32
