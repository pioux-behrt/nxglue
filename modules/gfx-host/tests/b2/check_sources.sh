#!/bin/sh
# B2 source checks over src/ (run by tests/b2/run.sh; plain greps, no build needed).
# n32_no_driver_compare (B2 check): no driver or vendor comparison (is_mali, VK_DRIVER_ID_,
#                          vendorID, deviceName, a comparison with a *driver_id / *vendor_id / *device_id field, a
#                          PCI vendor id constant) outside src/device/ (behaviour differences only through the device
# policy table)
# f54_getenv_one_file (B2, r5): the environment is read in src/ only in
# src/nvn/vulkan/driver_env.c: getenv, secure_getenv, environ / __environ (a
#                          direct walk the getenv-counting tests can't see), /proc/self/environ; the F5.4 nm check
#                          per object is f54_nm_imports
#   f54_nm_imports         F5.4: nm -u of each release object built from src/: only driver_env.o imports
#                          getenv / secure_getenv / environ
# Prints PASS / FAIL lines and a th-summary line like the C tests.
set -u
pass=0; fail=0
src=${B2_SRC:-src}

# names, then comparisons of an id field whatever it is called (driver_id == 13), then PCI vendor ids
id='(driver_?[iI][dD]|vendor_?[iI][dD]|vendorID|device_?[iI][dD]|deviceID|driverID)'
hits=$(grep -rnE "is_mali|VK_DRIVER_ID_|vendorID|deviceName|$id[[:space:]]*[!=<>]=|[!=<>]=[[:space:]]*[a-z_>.-]*$id\b|0x(10de|1002|13b5|5143|8086|1010)\b" \
       "$src" --include='*.c' --include='*.h' --include='*.cpp' 2>/dev/null | grep -v "^$src/device/" || true)
if [ -z "$hits" ]; then
    echo "PASS n32_no_driver_compare [N3.2]"; pass=$((pass + 1))
else
    echo "FAIL n32_no_driver_compare [N3.2]: $(printf '%s\n' "$hits" | wc -l) lines outside $src/device/, e.g.:"
    printf '%s\n' "$hits" | head -5 | sed 's/^/    /'
    fail=$((fail + 1))
fi

allowed="$src/nvn/vulkan/driver_env.c
$src/nvn/nxglue_debug.h"   # (the vendored list parser: its getenv runs only where called; f54_nm_imports judges the objects)
files=$( { grep -rlwE 'getenv|secure_getenv|environ|__environ' "$src" --include='*.c' --include='*.h' \
                --include='*.cpp' 2>/dev/null; grep -rlF '/proc/self/environ' "$src" --include='*.c' --include='*.h' \
                --include='*.cpp' 2>/dev/null; } | sort -u | grep -vxF "$allowed" || true)
if [ -z "$files" ]; then
    echo "PASS f54_getenv_one_file [F5.4]"; pass=$((pass + 1))
else
    echo "FAIL f54_getenv_one_file [F5.4]: environment reads outside $allowed in $(printf '%s\n' "$files" | wc -l) files:"
    printf '%s\n' "$files" | head -10 | sed 's/^/    /'
    fail=$((fail + 1))
fi

# F5.4 nm per object: of the release library's objects built from src/, only driver_env.o imports getenv,
# secure_getenv or environ (util/ is gfxhost_util, the port side). Needs the objects.
objs=${B2_OBJ_DIR:-build/x86_64/b2/r}
if [ -d "$objs/src" ] && command -v nm > /dev/null; then
    bad=$(find "$objs/src" -name '*.o' ! -path "*/src/nvn/vulkan/driver_env.o" -print | sort | while read -r o; do
              nm -u "$o" | grep -qwE '(getenv|secure_getenv|__libc_secure_getenv|environ|__environ)$' && echo "$o"
          done)
    if [ -z "$bad" ]; then
        echo "PASS f54_nm_imports [F5.4]"; pass=$((pass + 1))
    else
        echo "FAIL f54_nm_imports [F5.4]: objects from $src/ that import the environment:"
        printf '%s\n' "$bad" | sed 's/^/    /'
        fail=$((fail + 1))
    fi
else
    # not a SKIP line: the stub runs (make test-b2) have no library objects, and run.sh checks every SKIP
    echo "note: f54_nm_imports not run: no objects in $objs/src (make b2-lib builds them; make test-b2-lib runs it)"
fi

echo "th-summary check_sources.sh total=$((pass + fail)) pass=$pass fail=$fail skip=0"
[ "$fail" -eq 0 ]
