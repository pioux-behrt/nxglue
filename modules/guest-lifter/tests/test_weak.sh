#!/bin/sh
# tests/test_weak.sh: rt_rumble_stop_hook is optional (hooks.h). Takes the weak definition line from rt/dispatch_impl.h
# and links it twice with a stand-in fatal path: without a port definition the pointer is NULL (no call), with a
# port definition (as a port's runtime/main.c may have) the port's pointer is the one dispatch.c calls. SPDX-License-Identifier: MIT
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
CC=${CC:-cc}
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
def=$(grep -E '^__attribute__\(\(weak\)\) void \(\*rt_rumble_stop_hook\)\(bool fatal\)' "$here/include/guestlifter/rt/dispatch_impl.h")
[ -n "$def" ] || { echo "test_weak: FAIL (no weak rt_rumble_stop_hook definition in rt/dispatch_impl.h)"; exit 1; }
printf '#include <stdbool.h>\n#include <stddef.h>\n#include <stdio.h>\n%s\nvoid lib_fatal(void) { if (rt_rumble_stop_hook) rt_rumble_stop_hook(true); else puts("null"); }\n' "$def" > "$t/lib.c"
printf 'void lib_fatal(void);\nint main(void) { lib_fatal(); return 0; }\n' > "$t/main0.c"
printf '#include <stdbool.h>\n#include <stdio.h>\nvoid (*rt_rumble_stop_hook)(bool fatal);\nstatic void stop(bool f) { printf("port %%d\\n", f); }\nvoid lib_fatal(void);\nint main(void) { rt_rumble_stop_hook = stop; lib_fatal(); return 0; }\n' > "$t/main1.c"
fails=0
for v in 0 1; do
    $CC -O2 -c "$t/lib.c" -o "$t/lib.o" && $CC -O2 -c "$t/main$v.c" -o "$t/main$v.o" && $CC "$t/main$v.o" "$t/lib.o" -o "$t/a$v" || { echo "test_weak: build $v FAIL"; fails=$((fails + 1)); continue; }
    got=$("$t/a$v"); want=$([ $v = 0 ] && echo null || echo "port 1")
    if [ "$got" = "$want" ]; then echo "test_weak: $([ $v = 0 ] && echo 'no port definition' || echo 'port definition wins') ok"
    else echo "test_weak: case $v FAIL (got '$got', want '$want')"; fails=$((fails + 1)); fi
done
echo "test_weak: $fails failure(s)"
[ $fails = 0 ]
