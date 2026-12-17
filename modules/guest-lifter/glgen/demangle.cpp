// glgen's Itanium C++ demangler: GNU c++filt text on every C++ runtime. SPDX-License-Identifier: MIT
// (third_party/llvm-demangle: LLVM's ItaniumDemangle, Apache-2.0 WITH LLVM-exception, with glgen's printing patches
// for the GNU text, each marked "glgen: GNU"; see its README.)
//
// The demangled text feeds the generated C names and the name tables, so it must be byte-identical to GNU c++filt
// (binutils cp-demangle, the demangler libstdc++'s abi::__cxa_demangle also carries) on every host and runtime:
// libstdc++, libc++abi (zig c++), Windows and Android. The parser is LLVM's; where the two demanglers print the same
// tree differently, the patches print it the GNU way. Checks: the census G0 row (tools/glgen-demangle-census.sh, every
// name of the box-local guest symbol lists against the GNU text) and tools/glgen-demangle-check.sh (c++filt).
#include <exception>  // (std::terminate, used by Allocator.h)

#include "third_party/llvm-demangle/ItaniumDemangle.h"
#include "third_party/llvm-demangle/Allocator.h"

#include <cstring>
#include <string>

namespace glgen {

namespace {

bool llvm_gnu(const char *b, const char *e, std::string &out) {
    itanium_demangle::ManglingParser<DefaultAllocator> p(b, e);
    itanium_demangle::Node *ast = p.parse();
    if (!ast) return false;
    itanium_demangle::OutputBuffer o;
    ast->print(o);
    out.assign(o.getBuffer() ? o.getBuffer() : "", o.getCurrentPosition());
    std::free(o.getBuffer());
    return true;
}

}  // namespace

// gnu_demangle: the text cp-demangle prints for <m> with DMGL_PARAMS | DMGL_TYPES (what libstdc++'s
// abi::__cxa_demangle gives) for "_Z..." names and the "_GLOBAL_[._$][DI]_<rest>" constructor / destructor names;
// false when <m> is not one it demangles.
bool gnu_demangle(const char *m, std::string &out) {
    if (strncmp(m, "_GLOBAL_", 8) == 0 && (m[8] == '.' || m[8] == '_' || m[8] == '$') && (m[9] == 'D' || m[9] == 'I') &&
        m[10] == '_') {  // cp-demangle d_demangle_callback: "global constructors keyed to " + <rest> (demangled if _Z)
        const char *r = m + 11;
        std::string t;
        if (r[0] == '_' && r[1] == 'Z') {
            if (!llvm_gnu(r, r + strlen(r), t)) return false;
        } else if (*r) {
            t = r;
        } else {
            return false;
        }
        out = std::string(m[9] == 'I' ? "global constructors keyed to " : "global destructors keyed to ") + t;
        return true;
    }
    if (m[0] != '_' || m[1] != 'Z') return false;
    return llvm_gnu(m, m + strlen(m), out);
}

}  // namespace glgen
