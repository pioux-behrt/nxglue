#!/bin/bash
# tools/zigcc_android_selftest.sh: shared/zig-cc's Android rules (12.) and that a Linux link is unchanged (make check row
# zigcc-android-selftest). No compiler: a fake zig prints its arguments and ZIG_LIBC. SPDX-License-Identifier: MIT
set -u
here=$(cd "$(dirname "$0")/.." && pwd); zc=$here/shared/zig-cc
t=$(mktemp -d "${TMPDIR:-/tmp}/zigcc-and-selftest.XXXXXX") || exit 1
trap 'rm -rf "$t"' EXIT
export ZIG_GLOBAL_CACHE_DIR=$t/zcache
unset ZIG_LIBC NXGLUE_OBJCACHE_DIR
printf '#!/bin/sh\necho "ZIG_LIBC=${ZIG_LIBC:-}"\nfor a in "$@"; do echo "ARG $a"; done\n' > "$t/zig"; chmod +x "$t/zig"
mkdir -p "$t/sr/usr/include" "$t/sr/usr/lib/a/30"
printf 'include_dir=usr/include\nsys_include_dir=usr/include\ncc_dir=usr/lib/a/30\ncrt_dir=usr/lib/a/30\nmsvc_lib_dir=\nkernel32_lib_dir=\ndarwin_sdk_dir=\n' > "$t/sr/libc.txt"
printf 'include_dir=/abs/include\ncrt_dir=/abs/lib\n' > "$t/abs.txt"
n=0; fails=0
ok() { n=$((n+1)); if eval "$2"; then :; else fails=$((fails+1)); echo "FAIL $1"; sed 's/^/  | /' "$t/out"; fi; }
has() { grep -qxF -- "$1" "$t/out"; }
A="-target aarch64-linux-android.30"
# 1. --libc <relative file>: gone from zig's arguments, ZIG_LIBC = a cached copy with absolute paths
bash "$zc" "$t/zig" cc $A --libc "$t/sr/libc.txt" -c x.c -o x.o > "$t/out"
lf=$(sed -n 's/^ZIG_LIBC=//p' "$t/out")
ok libc-taken '! grep -q -- "--libc" "$t/out" && ! grep -qF "$t/sr/libc.txt" "$t/out"'
ok libc-cached '[ -n "$lf" ] && [ "${lf#"$ZIG_GLOBAL_CACHE_DIR"/nxglue-libc/}" != "$lf" ] && grep -qxF "include_dir=$t/sr/usr/include" "$lf" && grep -qxF "crt_dir=$t/sr/usr/lib/a/30" "$lf" && grep -qx "msvc_lib_dir=" "$lf"'
# 2. --libc=<absolute file>: used as it is
bash "$zc" "$t/zig" cc $A --libc="$t/abs.txt" -c x.c -o x.o > "$t/out"
ok libc-abs 'has "ZIG_LIBC=$t/abs.txt"'
# 3. Android executable link: -dynamic, 16 KB pages, PIE, sha1 build id; no glibc-only steps
bash "$zc" "$t/zig" cc $A --libc "$t/sr/libc.txt" x.o -o app > "$t/out"
ok and-exe 'has "ARG -dynamic" && has "ARG -Wl,-z,max-page-size=16384" && has "ARG -pie" && has "ARG -Wl,--build-id=sha1"'
ok and-exe-noglibc '! has "ARG -Wl,--no-as-needed" && ! has "ARG -Wl,--allow-shlib-undefined" && ! grep -q "libcfwd" "$t/out"'
# 4. Android shared object: 16 KB pages, no -pie; a static link: no -dynamic
bash "$zc" "$t/zig" cc $A --libc "$t/sr/libc.txt" -shared -fPIC x.o -o libx.so > "$t/out"
ok and-so 'has "ARG -Wl,-z,max-page-size=16384" && ! has "ARG -pie"'
bash "$zc" "$t/zig" cc $A --libc "$t/sr/libc.txt" -static x.o -o app > "$t/out"
ok and-static '! has "ARG -dynamic" && has "ARG -Wl,-z,max-page-size=16384"'
# 5. Linux link: as before (no -dynamic, no page-size option; --no-as-needed, --allow-shlib-undefined)
bash "$zc" "$t/zig" cc -target x86_64-linux-gnu.2.35 x.o -o app > "$t/out"
ok linux-link 'has "ARG -Wl,--no-as-needed" && has "ARG -Wl,--allow-shlib-undefined" && ! has "ARG -dynamic" && ! has "ARG -Wl,-z,max-page-size=16384" && has "ZIG_LIBC="'
# 6. a missing libc file is an error
bash "$zc" "$t/zig" cc $A --libc "$t/none.txt" -c x.c -o x.o > "$t/out" 2>&1; rc=$?
ok libc-missing '[ $rc != 0 ] && grep -q "no libc file" "$t/out"'
echo "zigcc_android_selftest: $((n-fails))/$n passed"; [ $fails = 0 ]
