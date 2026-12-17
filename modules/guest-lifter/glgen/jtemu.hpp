// A small AArch64 integer interpreter for the generator's jump-table resolution (port of guestlifter/jtemu.py).
// SPDX-License-Identifier: MIT. guest-lifter's own code (no upstream lineage; first written from the retired jtemu.py):
// anything outside the subset throws EmuError and the window is given up.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace glgen {

struct EmuError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

typedef unsigned __int128 u128;
typedef __int128 i128;

class Emu {
  public:
    // register ids (X0..X28 contiguous, as gen.py adds r to X0 for r < 29)
    enum { X0 = 0, X29 = 29, X30 = 30, SP = 31, PC = 32, CPACR_EL1 = 33 };
    explicit Emu(bool zero_unmapped = false) : zero_unmapped(zero_unmapped) {
        for (auto &v : vv) v = {true, 0};
    }
    void mem_map(uint64_t base, uint64_t size);
    void mem_write(uint64_t addr, const uint8_t *data, size_t n);
    void reg_write(int reg, uint64_t v);
    uint64_t reg_read(int reg) const;
    void emu_start(uint64_t begin, uint64_t until, int count = 1);

  private:
    struct Region {
        uint64_t base;
        std::vector<uint8_t> buf;
    };
    struct V {  // a V register: None (not followed) or a 128-bit value
        bool known;
        u128 val;
    };
    std::vector<Region> regions;
    uint64_t x[31] = {};
    uint64_t sp = 0, pc = 0;
    uint64_t nzcv = 0;
    bool zero_unmapped;
    V vv[32];

    uint8_t *find(uint64_t addr, uint64_t n, bool autom = false);
    u128 read(uint64_t addr, int n, bool autom = true);
    void write(uint64_t addr, int n, u128 v);
    uint64_t r(int n, int sf, bool sp = false) const;
    void wr(int n, uint64_t v, int sf, bool sp = false);
    bool cond(int c) const;
    uint64_t addc(uint64_t a, uint64_t b, uint64_t carry, int sf, uint64_t &fl) const;
    uint64_t shift(uint64_t v, int typ, int amt, int sf) const;
    uint64_t extend(uint64_t v, int option, int shift, int sf) const;
    void step();
    u128 vget(int r) const;
    uint64_t logic(int opc, uint64_t a, uint64_t b, int sf);
    void ldst(uint32_t w, int rt, int rn);
    std::pair<uint64_t, std::pair<bool, uint64_t>> addr_of(uint32_t w, int rn, int scale);
    void ldst_fp(uint32_t w, int rt, int rn);
    void ldst_pair(uint32_t w, int rt, int rn);
};

}  // namespace glgen
