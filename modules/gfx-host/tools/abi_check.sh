#!/bin/sh
# make abi-check: the draft target API (include/gfxhost_next.h, gfxhost_vulkan.h, gfxhost_util.h) must
#  - compile as C11 and C++17 with every compiler found (gcc / g++, clang / clang++ from PATH or
#    /usr/lib/llvm-18/bin), -Wall -Wextra -Wpedantic -Werror, with the generated layout asserts of
#    tests/abi/layout_lp64.h (every field of every public struct);
#  - compile for a 32-bit target (arm-linux-gnueabihf-gcc, if installed) against tests/abi/layout_ilp32.h;
#  - refuse tests/abi/lane_mismatch.c in C and C++, with the lane-type diagnostic (not just any error);
#  - compile tests/abi/no_vulkan.c: the core headers (all but gfxhost_vulkan.h) without any Vulkan header (Option C);
# - with clang, syntax-check the public headers for other OSes: x86_64-pc-windows-msvc
#    (LLP64; also the GFXHOST_SHARED dllimport / dllexport forms), arm64-apple-macos and aarch64-linux-android, as C11
#    and C++17, against layout_lp64.h. No SDK is needed: -ffreestanding -nostdinc with only clang's own headers
#    (stddef.h, stdint.h) and the host's Vulkan headers, so nothing of the build machine's libc leaks in;
#  - match the committed layout files: they are regenerated into a temp dir (clang and the armhf sysroot) and
#    must be identical, so a header change can't pass with stale asserts or a hand edit;
#  - with ABI_BASE=<git rev> (CI: the target branch), refuse layout changes since ABI_BASE unless NXGLUE_ABI
#    (include/nxglue_abi.h, S2L F2) or GFXHOST_PLUGIN_ABI changed too, so a blind `make abi-layout` can't hide an ABI change;
#  - match the generated test data: tests/data/hash_vectors.tsv (tools/hashvec.c) and nvn_signatures.tsv (src/).
#  - give every NVN entry point a reviewed A32 class, and run tests/abi/a32_thunks.c on tools/gen_a32_thunks.py output.
# Compilers that are absent are skipped with a message; at least one must run.
set -u
FLAGS="-Wall -Wextra -Wpedantic -Werror -Iinclude ${DEPINC:-}"
fail=0; ran=0
find_tool() { command -v "$1" 2>/dev/null || { [ -x "/usr/lib/llvm-18/bin/$1" ] && echo "/usr/lib/llvm-18/bin/$1"; } || true; }

lane_test() {   # $1 compiler, $2 language flags
    out=$($1 $2 $FLAGS -c tests/abi/lane_mismatch.c -o /dev/null 2>&1) && {
        echo "abi-check: lane_mismatch.c compiled with $1 $2 (lane types not distinct)"; return 1; }
    if printf '%s' "$out" | grep -q 'GfxhostWorkerCtx' &&
       printf '%s' "$out" | grep -Eq 'incompatible|invalid conversion|cannot convert'; then return 0; fi
    echo "abi-check: lane_mismatch.c failed with $1 $2, but not with the lane diagnostic:"; printf '%s\n' "$out" | head -5
    return 1
}

# Option C: the core headers compile without Vulkan (tests/abi/no_vulkan.c errors if any of them
# includes it), both the target API and the stage-A gfxhost.h. Only -Iinclude: no Vulkan include path is added.
no_vulkan() {   # $1 compiler, $2 language flags
    for unit in "" "-DGFXHOST_NO_VK_STAGE_A"; do
        $1 $2 -Wall -Wextra -Wpedantic -Werror -Iinclude $unit -c tests/abi/no_vulkan.c -o /dev/null || {
            echo "abi-check: tests/abi/no_vulkan.c ${unit:-(target API)} failed with $1 $2"; return 1; }
    done
}

for pair in gcc:g++ clang:clang++; do
    cc=$(find_tool "${pair%%:*}"); cxx=$(find_tool "${pair##*:}")
    if [ -z "$cc" ] || [ -z "$cxx" ]; then echo "abi-check: ${pair%%:*} / ${pair##*:} not found, skipped"; continue; fi
    ran=1
    $cc -std=c11 $FLAGS -c tests/abi/abi_check.c -o /dev/null || fail=1
    $cxx -x c++ -std=c++17 $FLAGS -c tests/abi/abi_check.c -o /dev/null || fail=1
    lane_test "$cc" "-std=c11" || fail=1
    lane_test "$cxx" "-x c++ -std=c++17" || fail=1
    no_vulkan "$cc" "-std=c11" || fail=1
    no_vulkan "$cxx" "-x c++ -std=c++17" || fail=1
    [ $fail = 0 ] && echo "abi-check: $cc / $cxx ok (LP64 layout, lane test, core headers without Vulkan; C and C++)"
done

# Other OSes: syntax only, freestanding, clang's own headers plus the Vulkan headers
clang=$(find_tool clang)
if [ -n "$clang" ]; then
    res=$($clang -print-resource-dir)
    vk=${VKINC:-/usr/include}; inc=$(mktemp -d); ln -s "$vk/vulkan" "$inc/vulkan"; [ -d "$vk/vk_video" ] && ln -s "$vk/vk_video" "$inc/vk_video"
    xfail=0
    for target in x86_64-pc-windows-msvc arm64-apple-macos aarch64-linux-android; do
        variants="-DGFXHOST_ABI_DEFAULT"
        [ "$target" = x86_64-pc-windows-msvc ] && variants="$variants -DGFXHOST_SHARED -DGFXHOST_SHARED+-DGFXHOST_BUILD"
        for lang in "-std=c11" "-x c++ -std=c++17"; do
            for v in $variants; do
                v=$(printf '%s' "$v" | tr '+' ' ')
                xf="--target=$target -ffreestanding -nostdinc -isystem $res/include $lang -fsyntax-only -Wall -Wextra -Wpedantic -Werror -Iinclude $v"
                $clang $xf -I"$inc" tests/abi/abi_check.c || { echo "abi-check: abi_check.c failed for $target $lang $v"; xfail=1; }
                for unit in "" "-DGFXHOST_NO_VK_STAGE_A"; do
                    $clang $xf $unit tests/abi/no_vulkan.c ||
                        { echo "abi-check: no_vulkan.c ${unit:-(target API)} failed for $target $lang $v"; xfail=1; }
                done
            done
        done
    done
    rm -rf "$inc"
    if [ $xfail = 0 ]; then
        echo "abi-check: $clang ok for x86_64-pc-windows-msvc (static and GFXHOST_SHARED), arm64-apple-macos, aarch64-linux-android (headers, LP64 / LLP64 layout; C and C++)"
    else fail=1; fi
else
    echo "abi-check: clang not found, other-OS header checks skipped"
fi

arm=$(find_tool arm-linux-gnueabihf-gcc)
if [ -n "$arm" ]; then
    # Vulkan headers only, from the host (the cross sysroot has none)
    vk=${VKINC:-/usr/include}; inc=$(mktemp -d); ln -s "$vk/vulkan" "$inc/vulkan"; [ -d "$vk/vk_video" ] && ln -s "$vk/vk_video" "$inc/vk_video"
    if $arm -std=c11 $FLAGS -I"$inc" -c tests/abi/abi_check.c -o /dev/null && lane_test "$arm -I$inc" "-std=c11"; then
        echo "abi-check: $arm ok (ILP32 layout)"; else fail=1; fi
    rm -rf "$inc"; ran=1
else
    echo "abi-check: no 32-bit compiler (arm-linux-gnueabihf-gcc), ILP32 layout not checked"
fi
clang=$(find_tool clang)
if [ -n "$clang" ] && [ -d /usr/arm-linux-gnueabihf/include ]; then
    tmp=$(mktemp -d)
    if OUT="$tmp" tools/abi_layout.sh >/dev/null &&
       cmp -s "$tmp/layout_lp64.h" tests/abi/layout_lp64.h && cmp -s "$tmp/layout_ilp32.h" tests/abi/layout_ilp32.h; then
        echo "abi-check: committed layout asserts match the headers"
    else
        echo "abi-check: committed tests/abi/layout_*.h differ from the headers (run make abi-layout for an intended"
        echo "           ABI change and bump NXGLUE_ABI / GFXHOST_PLUGIN_ABI):"
        diff -u tests/abi/layout_lp64.h "$tmp/layout_lp64.h" | head -20; fail=1
    fi
    rm -rf "$tmp"
else
    echo "abi-check: clang or the armhf sysroot not found, layout regeneration not compared"
fi

# The core entry (include/gfxhost.h and gfxhost_entry.h, CONTRACTS r59 section 1.30; was the frozen stage-A header):
# each file's declarations, comments stripped and blanks squeezed, must match its line in tests/abi/core_entry.sha256.
# A change there is a HOST_ABI step (additive only) with a CONTRACTS revision: record the new checksum that this
# prints (the old stage_a.sha256 pinned gfxhost.h alone, frozen 2026-11-07 .. 2026-11-18).
cc=$(find_tool gcc); [ -n "$cc" ] || cc=$(find_tool clang)
if [ -n "$cc" ]; then
    for h in include/gfxhost.h include/gfxhost_entry.h; do
        got=$($cc -fpreprocessed -dD -E -P "$h" 2>/dev/null | tr -s ' \n' | sha256sum | cut -d' ' -f1)
        want=$(awk -v h="$h" '$2 == h {print $1}' tests/abi/core_entry.sha256)
        if [ "$got" = "$want" ]; then echo "abi-check: $h (core entry) matches tests/abi/core_entry.sha256"
        else echo "abi-check: $h (core entry) declarations changed: a HOST_ABI step; if intended, record"
             echo "           $got  $h declarations (gcc -fpreprocessed -dD -E -P | tr -s ' \n')"
             echo "           in tests/abi/core_entry.sha256"; fail=1; fi
    done
fi

# Generated test data must match its generators (CONTRACTS §5.2, §8)
cc=$(find_tool gcc); [ -n "$cc" ] || cc=$(find_tool clang)
if [ -n "$cc" ]; then
    tmp=$(mktemp -d)
    if $cc -std=c11 -O1 -Ithird_party/xxhash tools/hashvec.c -o "$tmp/hashvec" && "$tmp/hashvec" > "$tmp/hv.tsv" &&
       cmp -s "$tmp/hv.tsv" tests/data/hash_vectors.tsv; then
        echo "abi-check: tests/data/hash_vectors.tsv matches tools/hashvec.c"
    else
        echo "abi-check: tests/data/hash_vectors.tsv differs from tools/hashvec.c output (make hash-vectors)"; fail=1
    fi
    rm -rf "$tmp"
fi
if python3 tools/gen_nvn_signatures.py src 2>/dev/null | cmp -s - tests/data/nvn_signatures.tsv; then
    echo "abi-check: tests/data/nvn_signatures.tsv matches src/"
else
    echo "abi-check: tests/data/nvn_signatures.tsv is stale (make nvn-signatures)"; fail=1
fi
# A32 classes (column a32, CONTRACTS §8): every entry point reviewed, and the marshalling that
# tools/gen_a32_thunks.py emits places AAPCS32 arguments where the entry points read them
if awk -F'\t' '/^#/ || $1 == "name" {next} $9 == "?" || $9 == "" {print "abi-check: a32 class needs review: " $1; bad = 1}
                END {exit bad}' tests/data/nvn_signatures.tsv; then
    echo "abi-check: every entry point has an a32 class"
else
    fail=1
fi
# include/gfxhost_a32_sigs.h is checked in (no Python in a player build): it must be what the dev tool writes
if python3 tools/gen_a32_thunks.py tests/data/nvn_signatures.tsv 2>/dev/null | cmp -s - include/gfxhost_a32_sigs.h; then
    echo "abi-check: include/gfxhost_a32_sigs.h matches tests/data/nvn_signatures.tsv"
else
    echo "abi-check: include/gfxhost_a32_sigs.h is stale (make nvn-signatures)"; fail=1
fi
if [ -n "$cc" ]; then
    tmp=$(mktemp -d)
    if python3 tools/gen_a32_thunks.py tests/data/nvn_signatures.tsv > "$tmp/sigs.h" 2>/dev/null &&
       $cc -std=c11 -Wall -Wextra -Werror -DA32_SIGS="\"$tmp/sigs.h\"" tests/abi/a32_thunks.c -o "$tmp/a32" &&
       "$tmp/a32"; then :; else
        echo "abi-check: tests/abi/a32_thunks.c failed"; fail=1
    fi
    rm -rf "$tmp"
fi

if [ -n "${ABI_BASE:-}" ]; then
    if git diff --quiet "$ABI_BASE" -- tests/abi/layout_lp64.h tests/abi/layout_ilp32.h; then
        echo "abi-check: no layout change since $ABI_BASE"
    elif git diff "$ABI_BASE" -- include/gfxhost_next.h include/nxglue_abi.h | grep -Eq '^[+]#define (GFXHOST_PLUGIN_ABI|NXGLUE_ABI) '; then
        echo "abi-check: layout changed since $ABI_BASE with an ABI version bump"
    else
        echo "abi-check: layout changed since $ABI_BASE but NXGLUE_ABI / GFXHOST_PLUGIN_ABI did not"; fail=1
    fi
fi

[ $ran = 1 ] || { echo "abi-check: no compiler found"; exit 1; }
exit $fail
