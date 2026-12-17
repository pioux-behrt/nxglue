// glgen IR: the per-function analyses over a Func at block granularity (lifter stage S3.1).
// SPDX-License-Identifier: MIT. guest-lifter's own code (they were reglocal's per-instruction F passes; each solves the
// same equations over blocks, so it reaches the same fixpoint and gives the same answer at every instruction).
#include "func.hpp"

#include <algorithm>

namespace glgen::ir {

namespace {

uint64_t xrange(int a, int b) {  // x<a>..x<b-1>
    uint64_t m = 0;
    for (int i = a; i < b && i < 31; i++) m |= 1ull << i;
    return m;
}
uint64_t vrange(int a, int b) {
    uint64_t m = 0;
    for (int i = a; i < b; i++) m |= 1ull << (32 + i);
    return m;
}
const uint64_t TEMPS = xrange(9, 18);
const uint64_t CSX = xrange(19, 29);
const uint64_t VCS = vrange(8, 16);
const uint64_t RES_TEMPS = xrange(8, 18);

bool is_call(Kind k) { return k == Kind::bl || k == Kind::blr; }

}  // namespace

std::vector<std::pair<bool, uint64_t>> dirty_in(const Func &f, uint64_t kills, std::span<const DirtySite> sites) {
    const size_t n = f.n(), nb = f.blocks.size();
    std::vector<std::pair<bool, uint64_t>> din(n, {false, 0});
    if (!n) return din;
    std::vector<std::pair<bool, uint64_t>> bin(nb, {false, 0});
    bin[0] = {true, 0};
    std::vector<uint32_t> work = {0};
    while (!work.empty()) {
        const uint32_t b = work.back();
        work.pop_back();
        const Block &bk = f.blocks[b];
        uint64_t d = bin[b].second;
        for (uint32_t k = bk.first; k <= bk.last(); k++) d |= f.ins[k].def;
        const uint32_t l = bk.last();
        const FIns &x = f.ins[l];
        if (is_call(x.kind)) {
            auto it = std::lower_bound(sites.begin(), sites.end(), l, [](const DirtySite &s, uint32_t i) { return s.i < i; });
            if (it == sites.end() || it->i != l) d &= ~kills;
            else d &= ~((d & it->stores & it->touch) | (kills & it->written));
        } else if (x.fl & F_SVC) {
            d = 0;
        }
        auto visit = [&](uint32_t s) {
            if (!bin[s].first) bin[s] = {true, d}, work.push_back(s);
            else if ((d & ~bin[s].second) != 0) bin[s].second |= d, work.push_back(s);
        };
        if (x.fl & F_ALL)
            for (uint32_t s = 0; s < nb; s++) visit(s);
        for (uint32_t s : f.succ(bk)) visit(s);
    }
    for (uint32_t b = 0; b < nb; b++) {
        if (!bin[b].first) continue;
        const Block &bk = f.blocks[b];
        uint64_t d = bin[b].second;
        for (uint32_t k = bk.first; k <= bk.last(); k++) {
            din[k] = {true, d};
            d |= f.ins[k].def;
        }
    }
    return din;
}

bool exposed_temps(const Func &f) {
    const size_t nb = f.blocks.size();
    if (!nb) return false;
    std::vector<uint64_t> gen(nb, 0), kill(nb, 0), in;
    for (size_t b = 0; b < nb; b++) {
        const Block &bk = f.blocks[b];
        for (uint32_t k = bk.first + bk.n; k-- > bk.first;) {
            const FIns &x = f.ins[k];
            gen[b] = (x.use & (x.fl & F_SAVE ? TEMPS : TEMPS | CSX)) | (gen[b] & ~x.def);
            kill[b] |= x.def;
        }
    }
    live_blocks(
        f, in, [&](size_t b) { return gen[b]; }, [&](size_t b) { return kill[b]; },
        [&](size_t b, uint64_t out) { return is_call(f.ins[f.blocks[b].last()].kind) ? out & ~TEMPS : out; });
    return in[0] != 0;
}

bool clobbered_callee(const Func &f) {
    uint64_t saved = f.vsaved;
    for (const FIns &x : f.ins)
        if (x.fl & F_SAVE) saved |= x.use;
    return (((f.alldefs & CSX) | (f.vdefs & VCS)) & ~saved) != 0;
}

namespace {
// A must-set of (call instruction, register) pairs: per call the registers (bit 0-9 = x8-x17, bit 10 = nzcv), sorted by
// call instruction, no empty entries.
using MustSet = std::vector<std::pair<uint32_t, uint16_t>>;
MustSet must_and(const MustSet &a, const MustSet &b) {
    MustSet o;
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (a[i].first < b[j].first) i++;
        else if (b[j].first < a[i].first) j++;
        else {
            uint16_t r = a[i].second & b[j].second;
            if (r) o.push_back({a[i].first, r});
            i++, j++;
        }
    }
    return o;
}
uint16_t res_bits(uint64_t regs, bool nz) { return (uint16_t)(((regs >> 8) & 0x3FF) | (nz ? 0x400 : 0)); }
}  // namespace

// Forward must-analysis: which (call, result register) pairs reach an instruction with no write in between; a read of
// one names the call's target. TOP (not reached yet) blocks are skipped in the meet.
std::vector<uint64_t> result_temp_calls(const Func &f) {
    std::vector<uint64_t> found;
    const size_t nb = f.blocks.size();
    if (!nb) return found;
    bool any_bl = false;
    for (auto &x : f.ins) any_bl |= x.kind == Kind::bl;
    if (!any_bl) return found;
    auto u = [&](uint32_t k) { return res_bits(f.ins[k].use & RES_TEMPS, f.ins[k].fl & F_FUSE); };
    auto d = [&](uint32_t k) { return res_bits(f.ins[k].def & RES_TEMPS, f.ins[k].fl & F_FDEF); };
    std::vector<MustSet> out(nb);
    std::vector<uint8_t> top(nb, 1);
    auto meet = [&](size_t b, MustSet &cur) -> bool {  // false: TOP
        bool have = false;
        auto one = [&](uint32_t p) {
            if (top[p]) return;
            if (!have) cur = out[p], have = true;
            else cur = must_and(cur, out[p]);
        };
        for (uint32_t p : f.preds(f.blocks[b])) one(p);
        for (uint32_t p : f.all_preds) one(p);
        return have;
    };
    auto step = [&](uint32_t k, MustSet &cur) {
        const Kind kd = f.ins[k].kind;
        if (is_call(kd)) {
            cur.clear();
            if (kd == Kind::bl) cur.push_back({k, 0x7FF});  // (every earlier pair dies at a call: res is all)
            return;
        }
        const uint16_t dk = d(k);
        MustSet o;
        for (auto &e : cur) {
            uint16_t r = e.second & (uint16_t)~dk;
            if (r) o.push_back({e.first, r});
        }
        cur = std::move(o);
    };
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t b = 0; b < nb; b++) {
            MustSet cur;
            if (b != 0 && !meet(b, cur)) continue;
            const Block &bk = f.blocks[b];
            for (uint32_t k = bk.first; k <= bk.last(); k++) step(k, cur);
            if (top[b] || cur != out[b]) out[b] = std::move(cur), top[b] = 0, changed = true;
        }
    }
    std::vector<uint8_t> hit(f.n(), 0);
    for (size_t b = 0; b < nb; b++) {
        MustSet cur;
        if (b != 0 && !meet(b, cur)) continue;
        const Block &bk = f.blocks[b];
        for (uint32_t k = bk.first; k <= bk.last(); k++) {
            if (k != 0 && u(k))
                for (auto &e : cur)
                    if (e.second & u(k)) hit[e.first] = 1;
            step(k, cur);
        }
    }
    for (size_t k = 0; k < f.n(); k++)
        if (hit[k]) found.push_back(f.ins[k].target);
    std::sort(found.begin(), found.end());
    found.erase(std::unique(found.begin(), found.end()), found.end());
    return found;
}

}  // namespace glgen::ir
