# llvm-demangle: LLVM's Itanium C++ demangler, printing GNU text (glgen/demangle.cpp)

Source: LLVM 21 `libcxxabi/src/demangle/` as zig 0.17.0 ships it (`lib/libcxxabi/src/demangle/`, the copy of
`llvm/include/llvm/Demangle/` that libc++abi carries), taken 2026-12-15. Licence: Apache-2.0 WITH LLVM-exception
(`LICENSE.TXT`, the libcxxabi licence file, unchanged). Not GPL: no libiberty or binutils code is used or was read.

Files:
- `ItaniumDemangle.h`, `ItaniumNodes.def`, `Utility.h`: LLVM's, with glgen's patches (below).
- `StringViewExtras.h`: unchanged.
- `DemangleConfig.h`: the `_LIBCPP_VERBOSE_ABORT` / `abort_message.h` lines taken out (libc++abi internals); otherwise unchanged.
- `Allocator.h`: an excerpt of `libcxxabi/src/cxa_demangle.cpp` (parse_discriminator, BumpPointerAllocator,
  DefaultAllocator), unchanged apart from one `itanium_demangle::` qualifier; its LLVM header kept.

Why patched: glgen writes demangled names into the generated C and the name tables, so the text must equal what GNU
c++filt prints (the demangler libstdc++'s `abi::__cxa_demangle` carries), byte for byte, on every C++ runtime. LLVM
parses the same trees but prints some of them differently. Every change is marked `glgen: GNU` (grep for it):

| What | GNU text | LLVM text |
|---|---|---|
| closing a template argument list after `>` | `A<B<int> >` | `A<B<int>>` |
| empty packs (cp-demangle ARGLIST) | `f<int, , int>`, `f<, int>`; no space before `>` after a trailing empty pack | commas dropped |
| lambda / unnamed type | `{lambda(int)#1}`, `{unnamed type#2}` | `'lambda'(int)`, `'unnamed0'` |
| constructor of an unnamed type, inheriting constructor | named after the last `<source-name>` | empty name, the class |
| function of a local name (`Z <encoding> E ...`) | no return type | with return type |
| substitution of a template parameter used in another scope | the argument of the scope that uses it | the argument where it was parsed |
| `Dn` | `decltype(nullptr)` | `std::nullptr_t` |
| `_ZTH` / `_ZTW` | `TLS init function for` / `TLS wrapper function for` | `thread-local ... routine for` |
| `GTt` / `GTn` | `transaction clone for` / `non-transaction clone for` | not parsed |
| clone suffixes | `f() [clone .isra.0] [clone .cold]`; other suffixes fail the name | `f() (.isra.0.cold)` |
| default-argument scope (`Z ... E d _`) | `{default arg#1}::` | dropped |
| binary expressions | `(a)+(b)`, names / qualified names / function params bare; `>` in one more pair | `a + b` by precedence |
| call, prefix operator operands | cp-demangle subexpression rules; `&` of a function: the bare qualified name, else the whole function in parentheses | precedence rules |
| function parameter in an expression | `{parm#1}` | `fp` |
| `decltype` | `decltype (x)` | `decltype(x)` |
| `operator<` with template arguments | `operator< <T>` | `operator<<T>` |
| a qualified type qualified again | one `const` | `const const` |
| a function type returning a function pointer | `R (*(args))(args2)` | `R (* (args))(args2)` |
| a conversion operator to a type with template arguments inside template arguments | parsed | fails (`SaIcE`) |

`glgen/demangle.cpp` adds the `_GLOBAL_[._$][DI]_` names ("global constructors keyed to"). The verbose `std::`
forms (`Ss` and friends) are put back by `glgen/names.cpp` (verbose_std), as before.

Checks: `tests/test_demangle.sh` (hand-written names, expected GNU text in `tests/fixtures/demangle.*`),
`tools/glgen-demangle-check.sh` (against c++filt where installed), and the census G0 row
`tools/glgen-demangle-census.sh` (every name of the box-local guest symbol lists against the GNU text; the lists are
game-derived and never committed). Census 2026-12-15: 141,388 names, 0 differences; 72,687 C++ names from a Debian
11 /usr/lib, 0 differences (both against libstdc++ 13).

Updating: take the new LLVM copy, re-apply every `glgen: GNU` change, run the three checks.
