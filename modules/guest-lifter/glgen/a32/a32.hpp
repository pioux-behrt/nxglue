// glgen/a32/a32.hpp: the A32 (AArch32) generator's internal interface: a byte-identical C++ port of guestlifter/a32/
// (lift32.py, vfp32.py, nso32.py, guestsyms32.py, gen32.py). SPDX-License-Identifier: MIT
//
// Python semantics kept where they reach the output: the lifter's error texts (Unsupported messages, and the
// KeyError / IndexError / AttributeError / TypeError that vfp32.lift turns into Unsupported) are part of the generated C
// (rt32_udf trap comments), so they are rebuilt here with Python's wording. Errors gen32.py would not survive
// (ValueError, StopIteration, a struct.error) are PyFatal: glgen32-cpp stops on them as gen32.py does.
#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace glgen {  // names.cpp: the c++filt text of a batch of names (A64 and A32 share it)
std::vector<std::string> demangle(const std::vector<std::string> &names);
}

namespace glgen32 {

// ---------------------------------------------------------------- errors
struct Unsupported {
    std::string msg;
};
struct PyErr {  // KeyError / IndexError / AttributeError / TypeError (vfp32.lift: caught, becomes Unsupported)
    std::string type, msg;
};
struct PyFatal : std::runtime_error {  // anything gen32.py would stop on
    std::string type;
    PyFatal(const std::string &t, const std::string &m) : std::runtime_error(t + ": " + m), type(t) {}
};

std::string py_repr_str(const std::string &s);  // repr() of a str (UTF-8 in, UTF-8 out)
std::string py_float_repr(double v);            // repr() / str() of a float
[[noreturn]] inline void key_error(const std::string &k) { throw PyErr{"KeyError", py_repr_str(k)}; }
[[noreturn]] inline void key_error_int(long long k) { throw PyErr{"KeyError", std::to_string(k)}; }
[[noreturn]] inline void index_error() { throw PyErr{"IndexError", "list index out of range"}; }
[[noreturn]] inline void str_index_error() { throw PyErr{"IndexError", "string index out of range"}; }
[[noreturn]] inline void none_subscript() { throw PyErr{"TypeError", "'NoneType' object is not subscriptable"}; }
[[noreturn]] inline void value_error_unpack() { throw PyFatal("ValueError", "unpack"); }

template <class T> const T &at(const std::vector<T> &v, long i) {  // Python list[i] (negative from the end)
    long n = (long)v.size();
    if (i < 0) i += n;
    if (i < 0 || i >= n) index_error();
    return v[(size_t)i];
}
inline char sat(const std::string &s, long i) {  // Python str[i] (ASCII strings only)
    long n = (long)s.size();
    if (i < 0) i += n;
    if (i < 0 || i >= n) str_index_error();
    return s[(size_t)i];
}
inline bool py_in(const std::string &needle, const char *hay) {  // `needle in 'abc'` (substring test)
    return std::string(hay).find(needle) != std::string::npos;
}

// ---------------------------------------------------------------- text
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
template <class... A> std::string cat(const A &...a) {
    std::string s;
    (detail::app(s, a), ...);
    return s;
}
std::string hx(int64_t v);     // lift32.hx: f'0x{v & 0xFFFFFFFF:x}u'
std::string hexs(uint64_t v);  // f'{v:x}'
inline uint32_t bits(uint32_t w, int lo, int n) { return (w >> lo) & ((1u << n) - 1); }
inline std::string wrap(const std::string &cond, const std::string &code) {
    return cond.empty() ? code : "if (" + cond + ") { " + code + " }";
}

// ---------------------------------------------------------------- lift32.Insn
enum Kind : uint8_t { K_OP, K_B, K_BL, K_BLX, K_BX, K_RET, K_JT_ADD, K_JT_LDR, K_TRAP };
extern const char *const KIND_NAMES[];
struct Insn {
    Kind kind = K_OP;
    std::string code;
    bool tint = false;     // target is an int (b / bl) ...
    uint32_t ti = 0;       // ... this one
    std::string ts;        // else the target expression ('' = None)
    std::string cond;      // '' = None
    std::vector<int64_t> lits;
    std::string name;
};
inline bool is_terminator(Kind k) {  // gen32.TERMINATORS
    return k == K_B || k == K_BX || k == K_RET || k == K_TRAP || k == K_JT_ADD || k == K_JT_LDR;
}

class VfpLifter {
public:
    VfpLifter();
    ~VfpLifter();
    Insn lift(uint32_t w, uint32_t a, const std::string &cond);

private:
    size_t md_ = 0;
    void *insn_ = nullptr;
};

class Lifter {
public:
    explicit Lifter(VfpLifter &v) : vfp(v) {}
    Insn lift(uint32_t w, uint32_t a);

private:
    VfpLifter &vfp;
    Insn uncond(uint32_t w, uint32_t a);
    Insn dp_misc(uint32_t w, uint32_t a, const std::string &cond);
    Insn dp(uint32_t w, uint32_t a, const std::string &cond);
    Insn misc(uint32_t w, uint32_t a, const std::string &cond);
    Insn half_mul(uint32_t w, uint32_t a, const std::string &cond);
    Insn mul_extra(uint32_t w, uint32_t a, const std::string &cond);
    Insn mul(uint32_t w, uint32_t a, const std::string &cond);
    Insn sync(uint32_t w, uint32_t a, const std::string &cond);
    Insn ldst(uint32_t w, uint32_t a, const std::string &cond);
    Insn extra_ldst(uint32_t w, uint32_t a, const std::string &cond);
    Insn ldm(uint32_t w, uint32_t a, const std::string &cond);
    Insn media(uint32_t w, uint32_t a, const std::string &cond);
    Insn cp15(uint32_t w, uint32_t a, const std::string &cond);
};

// ---------------------------------------------------------------- nso32.Nso32
enum : uint32_t { R_ARM_ABS32 = 2, R_ARM_GLOB_DAT = 21, R_ARM_JUMP_SLOT = 22, R_ARM_RELATIVE = 23, STT_FUNC = 2 };
struct Sym {
    std::string name;  // UTF-8 (decoded with 'replace', as nso32.cstr)
    uint32_t value, size;
    uint8_t info;
    uint16_t shndx;
};
struct Reloc {
    uint32_t off, type, sym, add;
};
struct Nso32 {
    explicit Nso32(const std::string &path);
    std::string path, build_id;
    std::pair<uint32_t, uint32_t> text, rodata, data;
    uint32_t bss_size = 0, size = 0;
    std::vector<uint8_t> image;
    std::map<int32_t, uint32_t> dyn;
    std::vector<Sym> syms;
    std::vector<Reloc> relocs;
    std::vector<uint32_t> init_array;
    uint32_t u32(int64_t off) const;
    std::string cstr(int64_t off) const;
};

// ---------------------------------------------------------------- gen32.Module (the parts guestsyms32 reads)
struct Module;
namespace syms {
extern std::unordered_map<uint32_t, std::string> GUEST_NAMES, GUEST_COMMENTS;
std::string fname(uint32_t a);
void guest_syms(Module &m, uint32_t base, const std::set<uint32_t> &entries, const std::string &outdir,
                const std::string &name);
size_t c_size(const std::vector<std::string> &lines);
}  // namespace syms

struct Module {
    Module(const std::string &name, const std::string &path, uint32_t base);
    std::string name;
    Nso32 nso;
    uint32_t base, lo, hi;
    VfpLifter vfp;
    Lifter lifter;
    std::unordered_map<uint32_t, Insn> cache;
    std::map<std::string, long> stats, unsup, unsup_fn;
    std::set<uint32_t> entries;
    std::map<int64_t, std::string> names;  // callee_names() (Python ints: base + value is not wrapped)
    std::map<int64_t, std::map<std::string, uint32_t>> fn_syms;  // guestsyms32: by_addr (name -> size)
    bool in_text(int64_t a) const { return lo <= a && a < hi && a % 4 == 0; }
    uint32_t word(int64_t a) const { return nso.u32(a - base); }
    const Insn &lift(uint32_t a);
};

void write_if_changed(const std::string &path, const std::string &text);

}  // namespace glgen32
