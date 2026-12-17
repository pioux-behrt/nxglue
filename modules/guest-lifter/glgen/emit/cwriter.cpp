// Emit: CWriter, the register text of the printed C in the policy's form (design 1.3). SPDX-License-Identifier: MIT.
// guest-lifter's own code. The memory form is the lifter's (derived from LASRecomp runtime/gen/lifter.cpp at 3dcde482,
// Copyright (c) 2026 Peiikai, MIT License: see tools/guest-lifter/LICENSE and cpp/NOTICE); the local form names the
// locals a register-local function declares (reglocal.cpp), so the same characters are printed once instead of the
// memory form being rewritten afterwards.
#include "../glgen_internal.hpp"

namespace glgen {

const CWriter &CWriter::mem() {
    static const CWriter w(Mem);
    return w;
}
const CWriter &CWriter::local() {
    static const CWriter w(Local);
    return w;
}

std::string CWriter::X(int r) const {
    if (r == 31) return "0ull";
    return form_ == Local ? cat("x", r) : cat("c->x[", r, "]");
}
std::string CWriter::xd(int r) const {
    if (r == 31) return form_ == Local ? "sp_" : "c->sp";
    return form_ == Local ? cat("x", r) : cat("c->x[", r, "]");
}
std::string CWriter::XS(int r) const { return xd(r); }
std::string CWriter::W(int r) const { return r == 31 ? "0u" : "(uint32_t)" + X(r); }
std::string CWriter::WS(int r) const { return "(uint32_t)" + XS(r); }

std::string CWriter::R(int sf, int r, bool sp) const {
    if (sf) return sp ? XS(r) : X(r);
    return sp ? WS(r) : W(r);
}

std::string CWriter::set_reg(int sf, int r, const std::string &expr, bool sp) const {
    if (r == 31 && !sp) return "(void)(" + expr + ");";
    return xd(r) + (sf ? " = (uint64_t)(" : " = (uint32_t)(") + expr + ");";
}

std::string CWriter::extend_expr(int r, int option, int shift) const {
    std::string base = X(r), e;
    switch (option) {
        case 0: e = "(uint64_t)(uint8_t)" + base; break;
        case 1: e = "(uint64_t)(uint16_t)" + base; break;
        case 2: e = "(uint64_t)(uint32_t)" + base; break;
        case 4: e = "(uint64_t)(int64_t)(int8_t)" + base; break;
        case 5: e = "(uint64_t)(int64_t)(int16_t)" + base; break;
        case 6: e = "(uint64_t)(int64_t)(int32_t)" + base; break;
        default: e = base; break;
    }
    return shift ? cat("(", e, " << ", shift, ")") : e;
}

static const char *const COND_UPPER[16] = {"EQ", "NE", "CS", "CC", "MI", "PL", "VS", "VC",
                                           "HI", "LS", "GE", "LT", "GT", "LE", "AL", "NV"};

std::string CWriter::cond_expr(int cond) const {
    if (cond >= 14) return "1";
    return form_ == Local ? cat("LCOND_", COND_UPPER[cond], "(nzcv)") : cat("COND_", COND_UPPER[cond], "(c)");
}

// the flag helpers of cpu.h (adds/subs/logic/adcs/sbcs/adc/sbc 32/64) and their cpu_local.h twins
std::string CWriter::flagfn(const std::string &fn) const { return form_ == Local ? "l_" + fn + "(&nzcv, " : fn + "(c, "; }

std::string CWriter::vslot(int v) const { return form_ == Local ? cat("v", v) : cat("c->v[", v, "]"); }

std::string shift_expr(int sf, const std::string &val, int typ, int amt) {
    if (amt == 0 && typ != 3) return val;
    if (typ == 0) return cat("(", val, " << ", amt, ")");
    if (typ == 1) return cat("(", val, " >> ", amt, ")");
    if (typ == 2)
        return sf ? cat("(uint64_t)((int64_t)", val, " >> ", amt, ")") : cat("(uint32_t)((int32_t)", val, " >> ", amt, ")");
    return cat("ROR", sf ? 64 : 32, "(", val, ", ", amt, ")");
}

}  // namespace glgen
