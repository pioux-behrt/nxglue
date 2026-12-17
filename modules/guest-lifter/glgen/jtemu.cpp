// A small AArch64 integer interpreter for the generator's jump-table resolution (port of guestlifter/jtemu.py).
// SPDX-License-Identifier: MIT. guest-lifter's own code (first written from the retired jtemu.py). Python ints were
// unbounded: where an intermediate can pass 64 bits (carries, products, EXTR) this uses 128-bit arithmetic.
#include "jtemu.hpp"

#include <cstdio>
#include <cstring>

namespace glgen {

namespace {

const uint64_t M64 = ~0ull, M32 = 0xFFFFFFFFull;

inline uint64_t B(uint64_t w, int lo, int n) { return (w >> lo) & ((n >= 64) ? ~0ull : ((1ull << n) - 1)); }
inline u128 mask128(int n) { return n >= 128 ? ~(u128)0 : (((u128)1 << n) - 1); }
inline uint64_t mask64(int n) { return n >= 64 ? ~0ull : ((1ull << n) - 1); }

// jtemu._sext (on a value of at most 128 bits)
inline i128 sx(u128 v, int n) {
    v &= mask128(n);
    if (v & ((u128)1 << (n - 1))) return (i128)v - (i128)((u128)1 << (n - 1)) - (i128)((u128)1 << (n - 1));
    return (i128)v;
}

// jtemu._ror
inline uint64_t ror(uint64_t v, int r, int n) {
    r %= n;
    uint64_t m = mask64(n);
    return r ? (((v >> r) | (v << (n - r))) & m) : (v & m);
}

inline int bit_length(u128 v) {
    int n = 0;
    while (v) v >>= 1, n++;
    return n;
}

// jtemu._decode_bitmask: false for a reserved encoding
bool decode_bitmask(int n, int imms, int immr, int width, uint64_t &out) {
    int combined = (n << 6) | (~imms & 0x3F);
    if (combined == 0) return false;
    int length = bit_length((u128)combined) - 1;
    if (length < 1 || (1 << length) > width) return false;
    int esize = 1 << length, levels = esize - 1;
    int s = imms & levels, r = immr & levels;
    if (s == levels) return false;
    uint64_t welem = mask64(s + 1);
    welem = ror(welem, r, esize);
    uint64_t o = 0;
    for (int i = 0; i < width / esize; i++) o |= welem << (i * esize);
    out = o & mask64(width);
    return true;
}

// jtemu._fp_imm
u128 fp_imm(int imm8, int n) {
    int e = n == 16 ? 5 : n == 32 ? 8 : 11;
    int f = n - e - 1;
    int b6 = (imm8 >> 6) & 1;
    uint64_t exp = ((uint64_t)(b6 ^ 1) << (e - 1)) | ((b6 ? mask64(e - 3) : 0) << 2) | ((imm8 >> 4) & 3);
    return ((u128)(imm8 >> 7) << (n - 1)) | ((u128)exp << f) | ((u128)(imm8 & 15) << (f - 4));
}

std::string hexmsg(const char *fmt, uint64_t a, uint64_t b = 0) {
    char buf[96];
    snprintf(buf, sizeof buf, fmt, (unsigned long long)a, (unsigned long long)b);
    return buf;
}

}  // namespace

// ------------------------------------------------------------ memory

void Emu::mem_map(uint64_t base, uint64_t size) { regions.push_back({base, std::vector<uint8_t>(size)}); }

uint8_t *Emu::find(uint64_t addr, uint64_t n, bool autom) {
    for (auto &rg : regions)
        if (rg.base <= addr && (u128)addr + n <= (u128)rg.base + rg.buf.size()) return &rg.buf[addr - rg.base];
    if (autom && zero_unmapped) {  // as the Unicorn hook did: map 1 page (2 if the access crosses it), zeroed, and retry
        uint64_t page = addr & ~0xFFFull;
        uint64_t size = ((u128)addr + n > (u128)page + 0x1000) ? 0x2000 : 0x1000;
        bool overlap = false;
        for (auto &rg : regions)
            if ((u128)rg.base < (u128)page + size && (u128)page < (u128)rg.base + rg.buf.size()) overlap = true;
        if ((u128)page + size <= ((u128)1 << 64) && !overlap) {  // (Unicorn's mem_map refuses a range that wraps)
            regions.push_back({page, std::vector<uint8_t>(size)});
            return find(addr, n);
        }
    }
    throw EmuError(hexmsg("unmapped access 0x%llx", addr));
}

void Emu::mem_write(uint64_t addr, const uint8_t *data, size_t n) {
    uint8_t *p = find(addr, n);
    memcpy(p, data, n);
}

u128 Emu::read(uint64_t addr, int n, bool autom) {
    uint8_t *p = find(addr, n, autom);
    u128 v = 0;
    for (int i = n - 1; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}

void Emu::write(uint64_t addr, int n, u128 v) {
    uint8_t *p = find(addr, n, true);
    for (int i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i));
}

// ------------------------------------------------------------ registers

void Emu::reg_write(int reg, uint64_t v) {
    if (reg < 31) x[reg] = v;
    else if (reg == SP) sp = v;
    else if (reg == PC) pc = v;
    // (CPACR_EL1: FP access - no FP here)
}

uint64_t Emu::reg_read(int reg) const {
    if (reg < 31) return x[reg];
    if (reg == SP) return sp;
    if (reg == PC) return pc;
    return 0;
}

uint64_t Emu::r(int n, int sf, bool usesp) const {  // read Rn: 31 = SP or ZR
    uint64_t v = n == 31 ? (usesp ? sp : 0) : x[n];
    return sf ? v : (v & M32);
}

void Emu::wr(int n, uint64_t v, int sf, bool usesp) {  // write Rd: 32-bit results zero-extend
    v &= sf ? M64 : M32;
    if (n == 31) {
        if (usesp) sp = v;
    } else {
        x[n] = v;
    }
}

// ------------------------------------------------------------ flags

bool Emu::cond(int c) const {
    int n = (nzcv >> 3) & 1, z = (nzcv >> 2) & 1, cf = (nzcv >> 1) & 1, v = nzcv & 1;
    bool res;
    switch (c >> 1) {
    case 0: res = z == 1; break;
    case 1: res = cf == 1; break;
    case 2: res = n == 1; break;
    case 3: res = v == 1; break;
    case 4: res = cf == 1 && z == 0; break;
    case 5: res = n == v; break;
    case 6: res = n == v && z == 0; break;
    default: res = true; break;
    }
    if ((c & 1) && c != 15) res = !res;
    return res;
}

uint64_t Emu::addc(uint64_t a, uint64_t b, uint64_t carry, int sf, uint64_t &fl) const {
    int nb = sf ? 64 : 32;
    uint64_t m = mask64(nb);
    a &= m;
    b &= m;
    u128 u = (u128)a + b + carry;
    uint64_t res = (uint64_t)(u & m);
    i128 s = sx(a, nb) + sx(b, nb) + (i128)carry;
    uint64_t n = res >> (nb - 1);
    uint64_t z = res == 0 ? 1 : 0;
    uint64_t c = u > m ? 1 : 0;
    uint64_t v = sx(res, nb) != s ? 1 : 0;
    fl = (n << 3) | (z << 2) | (c << 1) | v;
    return res;
}

uint64_t Emu::shift(uint64_t v, int typ, int amt, int sf) const {
    int nb = sf ? 64 : 32;
    uint64_t m = mask64(nb);
    if (typ == 0) return amt >= 64 ? 0 : ((v << amt) & m);
    if (typ == 1) return amt >= 64 ? 0 : (v >> amt);
    if (typ == 2) return (uint64_t)(sx(v, nb) >> amt) & m;
    return ror(v, amt, nb);
}

uint64_t Emu::extend(uint64_t v, int option, int sh, int sf) const {
    int size = option & 3;
    v &= mask64(8 << size);
    if (option & 4) v = (uint64_t)sx(v, 8 << size);
    return (v << sh) & (sf ? M64 : M32);
}

// ------------------------------------------------------------ execution

void Emu::emu_start(uint64_t begin, uint64_t, int count) {
    pc = begin;
    for (int i = 0; i < count; i++) step();
}

u128 Emu::vget(int rr) const {
    if (!vv[rr].known) throw EmuError("FP/SIMD value not followed");
    return vv[rr].val;
}

uint64_t Emu::logic(int opc, uint64_t a, uint64_t b, int sf) {
    uint64_t m = sf ? M64 : M32;
    if (opc == 0) return a & b;
    if (opc == 1) return a | b;
    if (opc == 2) return a ^ b;
    uint64_t res = a & b & m;
    int nb = sf ? 64 : 32;
    nzcv = ((res >> (nb - 1)) << 3) | ((res == 0 ? 1ull : 0ull) << 2);
    return res;
}

void Emu::step() {
    uint64_t pc0 = pc;
    uint32_t wd = (uint32_t)read(pc0, 4, false);
    uint64_t w = wd;

    uint64_t nxt = pc0 + 4;
    int sf = (int)(w >> 31);
    int rd = (int)(w & 31), rn = (int)((w >> 5) & 31);

    if ((w & 0x1F000000) == 0x10000000) {  // ADR / ADRP
        int64_t imm = (int64_t)sx((B(w, 5, 19) << 2) | B(w, 29, 2), 21);
        wr(rd, sf ? (pc0 & ~0xFFFull) + ((uint64_t)imm << 12) : pc0 + (uint64_t)imm, 1);
    } else if ((w & 0x1F800000) == 0x11000000) {  // ADD/SUB (immediate)
        int op = (int)B(w, 30, 1), s = (int)B(w, 29, 1), sh = (int)B(w, 22, 1);
        uint64_t imm = B(w, 10, 12) << (sh ? 12 : 0);
        uint64_t a = r(rn, sf, true), fl;
        uint64_t res = addc(a, op ? ~imm : imm, op, sf, fl);
        if (s) nzcv = fl;
        wr(rd, res, sf, !s);
    } else if ((w & 0x1F200000) == 0x0B000000) {  // ADD/SUB (shifted register)
        int op = (int)B(w, 30, 1), s = (int)B(w, 29, 1), typ = (int)B(w, 22, 2), amt = (int)B(w, 10, 6);
        if (typ == 3 || (!sf && amt >= 32)) throw EmuError("reserved add/sub");
        uint64_t b = shift(r((int)B(w, 16, 5), sf), typ, amt, sf), fl;
        uint64_t res = addc(r(rn, sf), op ? ~b : b, op, sf, fl);
        if (s) nzcv = fl;
        wr(rd, res, sf);
    } else if ((w & 0x1F200000) == 0x0B200000) {  // ADD/SUB (extended register)
        int op = (int)B(w, 30, 1), s = (int)B(w, 29, 1), option = (int)B(w, 13, 3), imm3 = (int)B(w, 10, 3);
        if (imm3 > 4 || B(w, 22, 2)) throw EmuError("reserved add/sub ext");
        int rm = (int)B(w, 16, 5);
        uint64_t b = extend(rm != 31 ? x[rm] : 0, option, imm3, sf), fl;
        uint64_t res = addc(r(rn, sf, true), op ? ~b : b, op, sf, fl);
        if (s) nzcv = fl;
        wr(rd, res, sf, !s);
    } else if ((w & 0x1F800000) == 0x12000000) {  // logical (immediate)
        int opc = (int)B(w, 29, 2), n = (int)B(w, 22, 1);
        if (!sf && n) throw EmuError("reserved logical imm");
        uint64_t imm;
        if (!decode_bitmask(n, (int)B(w, 10, 6), (int)B(w, 16, 6), sf ? 64 : 32, imm)) throw EmuError("reserved bitmask");
        uint64_t res = logic(opc, r(rn, sf), imm, sf);
        wr(rd, res, sf, opc != 3);
    } else if ((w & 0x1F000000) == 0x0A000000) {  // logical (shifted register)
        int opc = (int)B(w, 29, 2), typ = (int)B(w, 22, 2), n = (int)B(w, 21, 1), amt = (int)B(w, 10, 6);
        if (!sf && amt >= 32) throw EmuError("reserved logical");
        uint64_t b = shift(r((int)B(w, 16, 5), sf), typ, amt, sf);
        if (n) b = ~b & (sf ? M64 : M32);
        wr(rd, logic(opc, r(rn, sf), b, sf), sf);
    } else if ((w & 0x1F800000) == 0x12800000) {  // move wide
        int opc = (int)B(w, 29, 2), hw = (int)B(w, 21, 2);
        uint64_t imm = B(w, 5, 16);
        if (opc == 1 || (!sf && hw > 1)) throw EmuError("reserved move wide");
        int sh = hw * 16;
        uint64_t res;
        if (opc == 0) res = ~(imm << sh);
        else if (opc == 2) res = imm << sh;
        else res = (r(rd, 1) & ~(0xFFFFull << sh)) | (imm << sh);
        wr(rd, res, sf);
    } else if ((w & 0x1F800000) == 0x13000000) {  // bitfield: SBFM / BFM / UBFM
        int opc = (int)B(w, 29, 2), n = (int)B(w, 22, 1), immr = (int)B(w, 16, 6), imms = (int)B(w, 10, 6);
        int nb = sf ? 64 : 32;
        if (opc == 3 || n != sf || immr >= nb || imms >= nb) throw EmuError("reserved bitfield");
        uint64_t src = r(rn, sf), dst = r(rd, sf), m = mask64(nb), field;
        int width, pos;
        if (imms >= immr) {  // field src[imms:immr] to the bottom
            width = imms - immr + 1;
            field = (src >> immr) & mask64(width);
            pos = 0;
        } else {  // src[imms:0] to bit (bits - immr)
            width = imms + 1;
            field = src & mask64(width);
            pos = nb - immr;
        }
        int top = pos + width - 1;
        uint64_t res;
        if (opc == 1) {  // BFM: insert, rest of Rd kept
            uint64_t fm = mask64(width) << pos;
            res = (dst & ~fm) | (field << pos);
        } else {
            res = field << pos;
            if (opc == 0 && ((field >> (width - 1)) & 1)) res |= m & ~mask64(top + 1);  // SBFM: sign-fill above
        }
        wr(rd, res & m, sf);
    } else if ((w & 0x1FE00000) == 0x1A800000) {  // conditional select
        int op = (int)B(w, 30, 1), o2 = (int)B(w, 10, 2), c = (int)B(w, 12, 4);
        if (B(w, 29, 1) || o2 > 1) throw EmuError("reserved csel");
        uint64_t a = r(rn, sf), b = r((int)B(w, 16, 5), sf), res;
        if (cond(c)) {
            res = a;
        } else {
            res = b;
            if (op) res = ~res;
            if (o2) res += 1;
        }
        wr(rd, res, sf);
    } else if ((w & 0x1FE00010) == 0x1A400000 && !B(w, 10, 1)) {  // CCMP / CCMN (register / immediate)
        if (!B(w, 29, 1)) throw EmuError("reserved ccmp");
        if (cond((int)B(w, 12, 4))) {
            uint64_t b = B(w, 11, 1) ? B(w, 16, 5) : r((int)B(w, 16, 5), sf), fl;
            int op = (int)B(w, 30, 1);
            addc(r(rn, sf), op ? ~b : b, op, sf, fl);
            nzcv = fl;
        } else {
            nzcv = w & 15;
        }
    } else if ((w & 0xFF000000) == 0x9B000000 &&
               (B(w, 21, 3) == 1 || B(w, 21, 3) == 2 || B(w, 21, 3) == 5 || B(w, 21, 3) == 6)) {
        // SMADDL/SMSUBL/SMULH/UMADDL/UMSUBL/UMULH
        int o = (int)B(w, 21, 3), sub = (int)B(w, 15, 1), rm = (int)B(w, 16, 5);
        uint64_t a = rn != 31 ? x[rn] : 0, b = rm != 31 ? x[rm] : 0;
        i128 p;
        u128 up = 0;
        bool uns = false;
        if (o == 1) p = sx(a, 32) * sx(b, 32);
        else if (o == 2) p = sx(a, 64) * sx(b, 64);
        else if (o == 5) p = (i128)((a & M32) * (b & M32));
        else uns = true, up = (u128)a * b, p = 0;
        uint64_t res;
        if (o == 2) res = (uint64_t)(p >> 64);
        else if (o == 6) res = (uint64_t)(up >> 64);
        else {
            int ra = (int)B(w, 10, 5);
            uint64_t acc = ra != 31 ? x[ra] : 0;
            uint64_t pl = uns ? (uint64_t)up : (uint64_t)p;
            res = sub ? acc - pl : acc + pl;
        }
        wr(rd, res, 1);
    } else if ((w & 0xDF000000) == 0x5E000000) {  // Advanced SIMD scalar: not followed
        vv[rd].known = false;
    } else if ((w & 0x1F000000) == 0x1B000000 && B(w, 21, 3) == 0) {  // MADD / MSUB
        uint64_t a = r((int)B(w, 10, 5), sf);
        uint64_t p = r(rn, sf) * r((int)B(w, 16, 5), sf);
        wr(rd, B(w, 15, 1) ? a - p : a + p, sf);
    } else if ((w & 0x7FE0F000) == 0x1AC02000) {  // LSLV / LSRV / ASRV / RORV
        int nb = sf ? 64 : 32;
        int amt = (int)(r((int)B(w, 16, 5), sf) % nb);
        wr(rd, shift(r(rn, sf), (int)B(w, 10, 2), amt, sf), sf);
    } else if ((w & 0x7FA00000) == 0x13800000) {  // EXTR (ROR immediate)
        int nb = sf ? 64 : 32;
        int lsb = (int)B(w, 10, 6);
        if (lsb >= nb || (int)B(w, 22, 1) != sf) throw EmuError("reserved extr");
        u128 both = ((u128)r(rn, sf) << nb) | r((int)B(w, 16, 5), sf);
        wr(rd, (uint64_t)(both >> lsb), sf);
    } else if ((w & 0x7FE0F800) == 0x1AC00800) {  // UDIV / SDIV
        int nb = sf ? 64 : 32;
        uint64_t a = r(rn, sf), b = r((int)B(w, 16, 5), sf), res;
        if (b == 0) {
            res = 0;
        } else if (B(w, 10, 1)) {
            i128 sa = sx(a, nb), sb = sx(b, nb);
            i128 q = (sa < 0 ? -sa : sa) / (sb < 0 ? -sb : sb);
            res = (uint64_t)((sa < 0) == (sb < 0) ? q : -q);
        } else {
            res = a / b;
        }
        wr(rd, res, sf);
    } else if ((w & 0x3A000000) == 0x28000000) {  // LDP / STP (integer, FP/SIMD)
        ldst_pair(wd, rd, rn);
    } else if ((w & 0x5F000000) == 0x1E000000 && B(w, 21, 1)) {  // FP data processing (scalar)
        // no integer effect, except the FP <-> general register class writing a general register (FCVT*, FMOV Rd)
        int o16 = (int)B(w, 16, 3);
        if ((w & 0x5F20FC00) == 0x1E200000 && o16 != 2 && o16 != 3 && o16 != 7) {
            if (o16 == 6 && B(w, 19, 2) == 0 && (int)B(w, 22, 2) == sf) wr(rd, (uint64_t)vget(rn), sf);  // FMOV Wd, Sn / Xd, Dn
            else wr(rd, 0, sf);  // FCVT* to a general register: an FP value of no meaning here
        } else if ((w & 0x5F20FC00) == 0x1E200000) {  // SCVTF / UCVTF / FMOV from a general register
            if (o16 == 7) vv[rd] = {true, r(rn, sf)};
            else vv[rd].known = false;
        } else if ((w & 0xFF201FE0) == 0x1E201000 && B(w, 22, 2) != 2) {  // FMOV Sd/Dd/Hd, #imm: exact
            int t = (int)B(w, 22, 2);
            vv[rd] = {true, fp_imm((int)B(w, 13, 8), t == 0 ? 32 : t == 1 ? 64 : 16)};
        } else {
            vv[rd].known = false;  // (an FP result: not followed)
        }
    } else if ((w & 0xFF000000) == 0x1F000000 && B(w, 22, 2) != 2) {  // FMADD / FMSUB / FNMADD / FNMSUB
        vv[rd].known = false;
    } else if ((w & 0xBFE0FC00) == 0x0EA01C00 && (int)B(w, 16, 5) == rn) {  // MOV Vd, Vn (ORR vector, same source)
        if (!vv[rn].known) vv[rd].known = false;
        else {
            u128 v = vget(rn);
            vv[rd] = {true, B(w, 30, 1) ? v : (v & M64)};
        }
    } else if ((w & 0xBFE0FC00) == 0x0E003C00) {  // UMOV Wd/Xd, Vn.T[i]
        int imm5 = (int)B(w, 16, 5);
        if (!imm5) throw EmuError("reserved umov");
        int sz = __builtin_ctz(imm5);
        int idx = imm5 >> (sz + 1);
        wr(rd, (uint64_t)((vget(rn) >> (idx * (8 << sz))) & mask128(8 << sz)), 1);
    } else if ((w & 0x9F000000) == 0x0E000000 || (w & 0x9F000000) == 0x0F000000) {  // other Advanced SIMD: not followed
        if ((w & 0xBFE0FC00) == 0x0E002C00) throw EmuError("smov");  // SMOV writes a general register
        vv[rd].known = false;
    } else if ((w & 0x5FE00000) == 0x5AC00000) {  // data-processing (1 source): RBIT, REV16, REV32, REV, CLZ, CLS
        int opc = (int)B(w, 10, 6);
        if (B(w, 16, 5) || opc > 5 || (opc == 3 && !sf)) throw EmuError("reserved 1-source");
        int width = sf ? 64 : 32;
        uint64_t a = r(rn, sf), res = 0;
        if (opc == 0) {  // RBIT
            for (int i = 0; i < width; i++)
                if ((a >> i) & 1) res |= 1ull << (width - 1 - i);
        } else if (opc == 4) {  // CLZ
            res = width - bit_length(a);
        } else if (opc == 5) {  // CLS: leading bits equal to the sign bit, not counting it
            int top = (int)((a >> (width - 1)) & 1);
            uint64_t xx = a ^ (top ? mask64(width) : 0);
            res = (uint64_t)(width - bit_length(xx) - 1);
        } else {  // REV16 (opc 1), REV32 / REV Wd (opc 2), REV Xd (opc 3): byte swaps within 16 / 32 / 64-bit groups
            int g = opc == 1 ? 2 : opc == 2 ? 4 : 8;
            uint8_t bs[8], out[8];
            for (int i = 0; i < width / 8; i++) bs[i] = (uint8_t)(a >> (8 * i));
            for (int i = 0; i < width / 8; i += g)
                for (int k = 0; k < g; k++) out[i + k] = bs[i + g - 1 - k];
            for (int i = 0; i < width / 8; i++) res |= (uint64_t)out[i] << (8 * i);
        }
        wr(rd, res, sf);
    } else if ((w & 0x3F000000) == 0x08000000) {  // load/store exclusive and ordered (not the pairs)
        if (B(w, 21, 1)) throw EmuError("exclusive pair");
        int size = (int)B(w, 30, 2), L = (int)B(w, 22, 1), o2 = (int)B(w, 23, 1), rs = (int)B(w, 16, 5);
        uint64_t addr = r(rn, 1, true);
        int n = 1 << size;
        if (L) {
            wr(rd, (uint64_t)read(addr, n), size == 3);
        } else {
            uint64_t val = r(rd, size == 3);
            write(addr, n, val);
            if (!o2) wr(rs, 0, 0);  // STXR / STLXR: the status register says "stored"
        }
    } else if ((w & 0x3B000000) == 0x18000000) {  // LDR (literal)
        int opc = (int)B(w, 30, 2), v = (int)B(w, 26, 1);
        if (v || opc == 3) throw EmuError("fp / prfm literal");
        uint64_t addr = pc0 + ((uint64_t)(int64_t)sx(B(w, 5, 19), 19) << 2);
        if (opc == 2) wr(rd, (uint64_t)sx(read(addr, 4), 32), 1);
        else wr(rd, (uint64_t)read(addr, opc ? 8 : 4), 1);
    } else if ((w & 0x3A000000) == 0x38000000) {  // loads/stores (register: immediate / register offset)
        ldst(wd, rd, rn);
    } else if ((w & 0x7C000000) == 0x14000000) {  // B / BL
        if (sf) x[30] = nxt;
        nxt = pc0 + ((uint64_t)(int64_t)sx(B(w, 0, 26), 26) << 2);
    } else if ((w & 0xFF000010) == 0x54000000) {  // B.cond
        if (cond((int)(w & 15))) nxt = pc0 + ((uint64_t)(int64_t)sx(B(w, 5, 19), 19) << 2);
    } else if ((w & 0x7E000000) == 0x34000000) {  // CBZ / CBNZ
        uint64_t v = r(rd, sf);
        if ((v == 0) != (bool)B(w, 24, 1)) nxt = pc0 + ((uint64_t)(int64_t)sx(B(w, 5, 19), 19) << 2);
    } else if ((w & 0x7E000000) == 0x36000000) {  // TBZ / TBNZ
        int b = (sf << 5) | (int)B(w, 19, 5);
        if (((r(rd, 1) >> b) & 1) == B(w, 24, 1)) nxt = pc0 + ((uint64_t)(int64_t)sx(B(w, 5, 14), 14) << 2);
    } else if ((w & 0xFF9FFC1F) == 0xD61F0000) {  // BR / BLR
        uint64_t t = r(rn, 1);
        if (B(w, 21, 2) == 1) x[30] = nxt;
        nxt = t;
    } else if ((w & 0xFFFFFC1F) == 0xD65F0000) {  // RET
        nxt = r(rn, 1);
    } else if ((w & 0xFFFFF01F) == 0xD503201F) {  // hints (NOP, BTI, PAC*SP...)
    } else {
        throw EmuError(hexmsg("instruction 0x%08llx at 0x%llx", w, pc0));
    }

    pc = nxt;
}

void Emu::ldst(uint32_t wd, int rt, int rn) {
    uint64_t w = wd;
    int size = (int)B(w, 30, 2), v = (int)B(w, 26, 1), opc = (int)B(w, 22, 2);
    if (v) return ldst_fp(wd, rt, rn);
    if (size == 3 && opc >= 2) return;  // (PRFM / PRFUM: a hint, nothing happens, as in Unicorn)
    if (size == 2 && opc == 3) throw EmuError("reserved ldst");
    int n = 1 << size;
    uint64_t base = r(rn, 1, true), addr, wb = 0;
    bool has_wb = false;
    if (B(w, 24, 1)) {  // unsigned offset
        addr = base + (B(w, 10, 12) << size);
    } else if (B(w, 21, 1)) {  // register offset
        if (B(w, 10, 2) != 2) throw EmuError("reserved ldst reg");
        int option = (int)B(w, 13, 3);
        if (!(option & 2)) throw EmuError("reserved extend");
        int m = (int)B(w, 16, 5);
        uint64_t off = extend(m != 31 ? x[m] : 0, option, B(w, 12, 1) ? size : 0, 1);
        addr = base + off;
    } else {
        uint64_t imm = (uint64_t)(int64_t)sx(B(w, 12, 9), 9);
        int idx = (int)B(w, 10, 2);
        if (idx == 0 || idx == 2) {  // unscaled / unprivileged
            addr = base + imm;
        } else if (idx == 1) {  // post-index
            addr = base;
            wb = base + imm, has_wb = true;
        } else {  // pre-index
            addr = base + imm;
            wb = addr, has_wb = true;
        }
    }
    if (opc == 0) {  // store
        write(addr, n, r(rt, 1));
    } else {
        u128 val = read(addr, n);
        if (opc == 1) wr(rt, (uint64_t)val, 1);
        else if (opc == 2) wr(rt, (uint64_t)sx(val, 8 * n), 1);  // signed, to 64 bits
        else wr(rt, (uint64_t)sx(val, 8 * n), 0);                // signed, to 32 bits
    }
    if (has_wb) wr(rn, wb, 1, true);
}

std::pair<uint64_t, std::pair<bool, uint64_t>> Emu::addr_of(uint32_t wd, int rn, int scale) {
    uint64_t w = wd;
    uint64_t base = r(rn, 1, true), addr, wb = 0;
    bool has_wb = false;
    if (B(w, 24, 1)) {
        addr = base + (B(w, 10, 12) << scale);
    } else if (B(w, 21, 1)) {
        if (B(w, 10, 2) != 2 || !(B(w, 13, 3) & 2)) throw EmuError("reserved ldst reg");
        int m = (int)B(w, 16, 5);
        addr = base + extend(m != 31 ? x[m] : 0, (int)B(w, 13, 3), B(w, 12, 1) ? scale : 0, 1);
    } else {
        uint64_t imm = (uint64_t)(int64_t)sx(B(w, 12, 9), 9);
        int idx = (int)B(w, 10, 2);
        if (idx == 0 || idx == 2) {
            addr = base + imm;
        } else if (idx == 1) {
            addr = base, wb = base + imm, has_wb = true;
        } else {
            addr = base + imm;
            wb = addr, has_wb = true;
        }
    }
    return {addr, {has_wb, wb}};
}

void Emu::ldst_fp(uint32_t wd, int rt, int rn) {
    uint64_t w = wd;
    int size = (int)B(w, 30, 2), opc = (int)B(w, 22, 2);
    int scale = ((opc >> 1) << 2) | size;
    if (scale > 4) throw EmuError("reserved fp ldst");
    int n = 1 << scale;
    auto aw = addr_of(wd, rn, scale);
    if (opc & 1) vv[rt] = {true, read(aw.first, n)};
    else write(aw.first, n, vv[rt].known ? vv[rt].val : 0);
    if (aw.second.first) wr(rn, aw.second.second, 1, true);
}

void Emu::ldst_pair(uint32_t wd, int rt, int rn) {
    uint64_t w = wd;
    int opc = (int)B(w, 30, 2), v = (int)B(w, 26, 1), load = (int)B(w, 22, 1), idx = (int)B(w, 23, 2);
    int rt2 = (int)B(w, 10, 5);
    int n;
    bool sgn;
    if (v) {
        if (opc == 3) throw EmuError("reserved ldp");
        n = 4 << opc, sgn = false;
    } else {
        if (opc == 3 || (opc == 1 && !load)) throw EmuError("reserved ldp");
        n = opc == 2 ? 8 : 4;
        sgn = opc == 1;
    }
    uint64_t imm = (uint64_t)((int64_t)sx(B(w, 15, 7), 7) * n);
    uint64_t base = r(rn, 1, true);
    uint64_t addr = idx == 1 ? base : base + imm;
    int regs[2] = {rt, rt2};
    for (int k = 0; k < 2; k++) {
        int rr = regs[k];
        uint64_t a = addr + (uint64_t)(k * n);
        if (v) {
            if (load) vv[rr] = {true, read(a, n)};
            else write(a, n, vv[rr].known ? vv[rr].val : 0);
        } else if (load) {
            u128 val = read(a, n);
            wr(rr, sgn ? (uint64_t)sx(val, 32) : (uint64_t)val, 1);
        } else {
            write(a, n, r(rr, 1));
        }
    }
    if (idx == 1 || idx == 3) wr(rn, base + imm, 1, true);
}

}  // namespace glgen
