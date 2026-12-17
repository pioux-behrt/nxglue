#!/bin/bash
# SPDX-License-Identifier: MIT
# tools/ports/ports-check_selftest.sh: tools/ports/ports-check.sh on a fixture repo (a clean port passes; each planted
# violation fails its rule: files, boundary [unit] rows and includes, deny, setenv, budget, ship, planned, a stray file in ports/),
# and on this checkout (its ports/ passes).
set -u
L=$(cd "$(dirname "$0")/../.." && pwd); C=$L/tools/ports/ports-check.sh
d=$(mktemp -d "${TMPDIR:-/tmp}/ports-check-st.XXXXXX"); trap 'rm -rf "$d"' EXIT
n=0; fail=0
ok() { n=$((n + 1)); if eval "$2"; then :; else echo "FAIL $1"; sed 's/^/  /' "$d/o" | tail -8; fail=1; fi; }
run() { bash "$C" --root "$d/r" > "$d/o" 2>&1; R=$?; }
fresh() {
  rm -rf "$d/r"; mkdir -p "$d/r/ports/demo/runtime" "$d/r/ports/demo/test"
  cp "$L/ports/.gitignore" "$L/ports/README.md" "$d/r/ports/"
  printf '# t\ncode\tlines\tsince\tnote\ndemo\t40\t2026-12-08\t-\n' > "$d/r/ports/budget.tsv"
  printf '# t\ncode\tstatus\treason\tsince\ndemo\theld\tfixture\t2026-12-08\n' > "$d/r/ports/ship.tsv"
  printf '# t\nfunc\tdemo_old_copy\tsys-host\t2026-12-08\tfixture row\n' > "$d/r/ports/deny.tsv"
  printf '%s\n' '[port]' 'prefix = DEMO' '[unit]' '# the unit build values' 'name = demo' 'game = DEMO' 'use = imgui' \
    'extra_bases = subsdk0@0x7003000000' '[launcher]' 'port = demo' > "$d/r/ports/demo/nxglue.profile"
  printf '%s\n' '#include "demo.h"' '#include <stdio.h>' '#include "nxglue_port.h"' '#include <vulkan/vulkan.h>' \
    'int dm_value(void) { return DM_X; }' > "$d/r/ports/demo/runtime/port.c"
  printf '#pragma once\n#define DM_X 1\n' > "$d/r/ports/demo/runtime/demo.h"
  printf 'setenv("GFXHOST_TEST", "1", 1);\n' > "$d/r/ports/demo/test/t_env.c"
  git -C "$d/r" init -q && git -C "$d/r" add -A && git -C "$d/r" -c user.name=t -c user.email=t@t commit -qm fixture
}
pc=$d/r/ports/demo/runtime/port.c
fresh; run; ok "clean port passes" "[ \$R = 0 ] && grep -q '^ports-check demo: ok' '$d/o' && grep -q '^PASS budget demo (7 / 40' '$d/o'"
fresh; printf 'all:\n\techo x\n' > "$d/r/ports/demo/Makefile"; run; ok "a port Makefile fails files (owner 12-13)" "grep -q '^FAIL files demo: Makefile: a make file' '$d/o'"
fresh; sed -i '/^\[unit\]/,/^\[launcher\]/{/^\[launcher\]/!d}' "$d/r/ports/demo/nxglue.profile"; run; ok "no [unit] section fails boundary" "grep -q '^FAIL boundary demo: nxglue.profile has no \[unit\] section' '$d/o'"
fresh; sed -i 's/^name = demo/name = Demo-1/' "$d/r/ports/demo/nxglue.profile"; run; ok "bad [unit] name fails" "grep -q \"^FAIL boundary demo: \[unit\] name 'Demo-1'\" '$d/o'"
fresh; sed -i 's/^game = DEMO/game = demo/' "$d/r/ports/demo/nxglue.profile"; run; ok "bad [unit] game fails" "grep -q \"^FAIL boundary demo: \[unit\] game 'demo'\" '$d/o'"
fresh; sed -i 's,^use = imgui,use = imgui ../modules,' "$d/r/ports/demo/nxglue.profile"; run; ok "bad [unit] use word fails" "grep -q \"^FAIL boundary demo: \[unit\] use '../modules'\" '$d/o'"
fresh; sed -i 's/^extra_bases = .*/extra_bases = subsdk0/' "$d/r/ports/demo/nxglue.profile"; run; ok "bad extra_bases fails" "grep -q \"^FAIL boundary demo: \[unit\] extra_bases 'subsdk0'\" '$d/o'"
fresh; sed -i 's/^use = imgui/use = imgui\ncflags = -I\/x/' "$d/r/ports/demo/nxglue.profile"; run; ok "unknown [unit] row fails" "grep -q '^FAIL boundary demo: nxglue.profile \[unit\] cflags: unknown row' '$d/o'"
fresh; echo '#include "../../other/x.h"' >> "$pc"; run; ok "include with .. fails" "grep -q 'FAIL boundary demo: runtime/port.c:6: #include ../../other/x.h' '$d/o'"
fresh; echo '#include "syshost_back.h"' >> "$pc"; run; ok "private library header fails" "grep -q 'FAIL boundary demo: .*syshost_back.h is a library header the SDK bundle does not ship' '$d/o'"
fresh; echo '#include "modules/sys-host/include/syshost.h"' >> "$pc"; run; ok "library source path fails" "grep -q 'FAIL boundary demo: .*a library source path' '$d/o'"
fresh; : > "$d/r/ports/demo/runtime/x.o"; git -C "$d/r" add -f ports/demo/runtime/x.o; run; ok "tracked object fails files" "grep -q '^FAIL files demo: runtime/x.o: binary' '$d/o'"
fresh; : > "$d/r/ports/demo/nxglue.lock"; run; ok "nxglue.lock fails files" "grep -q '^FAIL files demo: nxglue.lock' '$d/o'"
fresh; : > "$d/r/ports/demo/runtime/extra.mk"; run; ok "a make file fails files" "grep -q '^FAIL files demo: runtime/extra.mk: a make file' '$d/o'"
fresh; mkdir -p "$d/r/ports/demo/exefs"; : > "$d/r/ports/demo/exefs/main"; run; ok "ignored exefs/ is not seen" "grep -q '^PASS files demo' '$d/o'"
fresh; echo 'void demo_old_copy(void) { }' >> "$pc"; run; ok "deny row fails" "grep -q '^FAIL deny demo' '$d/o'"
fresh; echo 'void dm_cfg(void) { setenv("SYSHOST_FOO", "1", 1); }' >> "$pc"; run; ok "setenv fails" "grep -q '^FAIL setenv demo: runtime/port.c' '$d/o'"
fresh; echo 'void dm_cfg(void) { setenv("SYSHOST_FOO", "1", 1); } // GAP: prop-x' >> "$pc"; run; ok "setenv with GAP passes" "grep -q '^PASS setenv demo' '$d/o'"
fresh; for i in $(seq 40); do echo "int dm_v$i;"; done >> "$pc"; run; ok "over budget fails" "grep -q '^FAIL budget demo: 47 code lines > budget 40' '$d/o'"
fresh; sed -i '/^demo/d' "$d/r/ports/budget.tsv"; run; ok "no budget row fails" "grep -q '^FAIL budget demo: no ports/budget.tsv row' '$d/o'"
fresh; sed -i '/^demo/d' "$d/r/ports/ship.tsv"; run; ok "no ship row fails" "grep -q '^FAIL ship demo: no ports/ship.tsv row' '$d/o'"
fresh; printf 'gone\tship\t-\t2026-12-08\n' >> "$d/r/ports/ship.tsv"; run; ok "ship row without folder fails" "grep -q '^FAIL ship gone: ports/ship.tsv row without' '$d/o'"
fresh; sed -i 's/\theld\tfixture/\theld\t/' "$d/r/ports/ship.tsv"; run; ok "held without reason fails" "grep -q '^FAIL ship demo: held without a reason' '$d/o'"
fresh; : > "$d/r/ports/notes.txt"; run; ok "stray file in ports/ fails" "grep -q '^FAIL files ports: ports/notes.txt' '$d/o'"
planned() { rm -rf "$d/r/ports/$1"; mkdir -p "$d/r/ports/$1"; printf '%s\n' '[port]' 'status = planned' 'name = Plan' > "$d/r/ports/$1/port.profile"; git -C "$d/r" add -A; }
fresh; planned plan; run; ok "a planned folder passes (no ship row, port.profile only)" "[ \$R = 0 ] && grep -q '^PASS planned plan' '$d/o' && grep -q '^ports-check plan: ok (planned)' '$d/o' && ! grep -q '^PASS boundary plan\|budget plan' '$d/o'"
fresh; planned plan; echo 'readme' > "$d/r/ports/plan/README.md"; git -C "$d/r" add -A; run; ok "a planned folder may hold README.md" "[ \$R = 0 ] && grep -q '^PASS planned plan' '$d/o'"
fresh; planned plan; printf 'plan\tship\t-\t2026-12-14\n' >> "$d/r/ports/ship.tsv"; run; ok "a planned folder with a ship.tsv row fails" "[ \$R = 1 ] && grep -q '^FAIL planned plan: has a ports/ship.tsv row' '$d/o'"
fresh; planned plan; echo 'int x;' > "$d/r/ports/plan/x.c"; git -C "$d/r" add -A; run; ok "a planned folder with a .c file fails" "[ \$R = 1 ] && grep -q '^FAIL planned plan: x.c' '$d/o'"
fresh; planned plan; sed -i 's/planned/shipping/' "$d/r/ports/plan/port.profile"; run; ok "a folder with neither profile (status not planned) fails as before" "[ \$R = 1 ] && grep -q '^FAIL boundary plan: no nxglue.profile' '$d/o'"
fresh; mkdir -p "$d/r/ports/empty"; : > "$d/r/ports/empty/notes.txt"; git -C "$d/r" add -A; run; ok "a folder with neither profile fails" "[ \$R = 1 ] && grep -q '^FAIL boundary empty: no nxglue.profile' '$d/o'"
fresh; planned plan; cp "$d/r/ports/demo/nxglue.profile" "$d/r/ports/plan/"; git -C "$d/r" add -A; run; ok "port.profile planned plus nxglue.profile is a normal port (boundary rules)" "grep -q '^PASS boundary plan\\|^FAIL boundary plan' '$d/o' && ! grep -q '^PASS planned' '$d/o'"
fresh; rm -rf "$d/r/ports/demo"; sed -i '/^demo/d' "$d/r/ports/ship.tsv"; run; ok "no ports passes" "grep -q '^ports-check: ok (0 ports)' '$d/o'"
bash "$C" > "$d/o" 2>&1; R=$?; ok "this checkout passes" "[ \$R = 0 ] && grep -q '^ports-check: ok' '$d/o'"
[ $fail = 0 ] && echo "ports-check-selftest: ok ($n expectations)"
exit $fail
