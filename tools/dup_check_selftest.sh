#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/dup_check_selftest.sh: tools/dup_check.py finds a planted copy and keeps deleted code out. A throwaway port
# tree (git) gets a renamed copy of a library function, a service registration the library also serves and a fresh
# function; then --record writes its deny rows, the copy is deleted and put back under another name. `make check`
# row dup-selftest. Exit 0 = every expectation held.
set -u
cd "$(dirname "$0")/.."
T=$(mktemp -d "${TMPDIR:-/tmp}/dupself.XXXXXX")
trap 'rm -rf "$T"' EXIT
fail=0
ok() { if eval "$2"; then :; else echo "dup-selftest: FAIL $1"; fail=1; fi; }
P=$T/port
mkdir -p "$P/runtime"
git -C "$P" init -q
# a library function with a body big enough for the clone layer, renamed the way the old copies were
LIBF=$(git ls-files 'modules/sys-host/src/plat/linux.c' | head -1)
python3 - "$LIBF" "$P/runtime/plat_copy.c" <<'EOF'
import sys
sys.path.insert(0, 'tools')
import dup_check as d
text = open(sys.argv[1]).read()
best = max(d.functions(text), key=lambda f: len(f[3]))
lines = text.split('\n')[best[1] - 1:best[2]]
body = '\n'.join(lines).replace(best[0], 'zz_' + d.LIB_PREFIX.sub('', best[0]), 1)
open(sys.argv[2], 'w').write('/* planted copy */\n' + body + '\n'
    '#define HLE_FUNC(n) void hle_##n(void)\n'
    'HLE_FUNC(planted) { int x = 1; (void)x; }\n'
    'static int put32(int a) { return a + 32; }\n'
    'int zz_planted_global(int a) { return a * 7 + 2; }\n')
EOF
cat > "$P/runtime/svc.c" <<'EOF'
#define SERVICE(n, f) static void f(void)
SERVICE("audren:u", own_audren) { int x = 1; (void)x; }
int fresh_port_code(int a) { return a * 3 + 1; }
EOF
git -C "$P" add -A && git -C "$P" -c user.email=t@t -c user.name=t commit -qm t
printf 'selfport\t%s\t-\t-\t-\n' "$P" > "$T/ports.tsv"
export NXGLUE_DUP_PORTS=$T/ports.tsv NXGLUE_DUP_ALLOW=$T/allow.tsv
python3 tools/dup_check.py --json "$T/r1.json" > "$T/o1" 2>&1
ok "clone layer finds the renamed copy" "grep -q '\"layer\": \"clones\"' '$T/r1.json'"
ok "services layer finds audren:u" "grep -q '\"name\": \"audren:u\"' '$T/r1.json'"
ok "--check fails on a new copy" "! python3 tools/dup_check.py --check > '$T/o2' 2>&1"
python3 tools/dup_check.py --update-allow --grow > /dev/null 2>&1
ok "--check passes once allowed" "python3 tools/dup_check.py --check > '$T/o3' 2>&1"
# delete-first: record, delete, then bring it back renamed
python3 tools/dup_check.py --record "$P" runtime/plat_copy.c --lib sys-host --note selftest > /dev/null
ok "--record wrote path, func and body rows" "grep -q '^path' '$P/.nxglue-deleted.tsv' && grep -q '^func' '$P/.nxglue-deleted.tsv' && grep -q '^body' '$P/.nxglue-deleted.tsv'"
git -C "$P" rm -q runtime/plat_copy.c && git -C "$P" add -A && git -C "$P" -c user.email=t@t -c user.name=t commit -qm del
ok "--record names a global" "grep -q '^func	zz_planted_global	' '$P/.nxglue-deleted.tsv'"
ok "--record skips macro and file-local static names" "! grep -qE '^func	(HLE_FUNC|put32)	' '$P/.nxglue-deleted.tsv'"
ok "deny layer clean after the delete" "python3 tools/dup_check.py --deny-only '$P' > '$T/o4' 2>&1"
python3 tools/dup_check.py --update-allow > /dev/null 2>&1
git -C "$P" show HEAD~1:runtime/plat_copy.c | sed 's/zz_/yy_/' > "$P/runtime/back.c"
git -C "$P" add -A && git -C "$P" -c user.email=t@t -c user.name=t commit -qm back
ok "deny layer catches the body coming back renamed" "! python3 tools/dup_check.py --deny-only '$P' > '$T/o5' 2>&1 && grep -q 'body' '$T/o5'"
ok "--check fails on the deny hit" "! python3 tools/dup_check.py --check > '$T/o6' 2>&1"
# a name the library also uses, with no shared code and no link-level effect, is information, not a copy
ok "name-only rows are split off" "python3 -c \"
import sys; sys.path.insert(0, 'tools'); import dup_check as d
k, i = d.split_name_only([{'evidence': 'name only', 'mechanism': 'renamed copy (different prefix)'},
                          {'evidence': 'name only', 'mechanism': 'archive shadowing (strong global, library member not pulled)'},
                          {'evidence': 'name + body clone', 'mechanism': 'static copy (file-local, same name)'}])
sys.exit(0 if (len(k), len(i)) == (2, 1) else 1)\""
# a .mm file is scanned like a .c file: a planted copy named .mm is found by the clone layer, and recorded and denied by name
mkdir -p "$P/runtime/ui"
git -C "$P" show "$(git -C "$P" rev-list --max-parents=0 HEAD):runtime/plat_copy.c" | sed "s/zz_/ww_/" > "$P/runtime/ui/mmcopy.mm"
git -C "$P" add -A && git -C "$P" -c user.email=t@t -c user.name=t commit -qm mm
python3 tools/dup_check.py --json "$T/r7.json" > "$T/o7" 2>&1
ok ".mm file is scanned (clone layer names runtime/ui/mmcopy.mm)" "grep -q 'runtime/ui/mmcopy.mm' '$T/r7.json'"
ok "--record accepts a .mm file" "python3 tools/dup_check.py --record '$P' runtime/ui/mmcopy.mm --lib sys-host --note selftest > /dev/null && grep -q '^path	runtime/ui/mmcopy.mm' '$P/.nxglue-deleted.tsv'"
ok "retired layer flags a RomFS image writer, not a folder reader" "python3 -c \"
import sys; sys.path.insert(0, 'tools'); import dup_check as d
r = d.layer_retired({'runtime/romfs_build.c': 'x', 'runtime/main.c': 'romfs_build(dir, out);', 'runtime/hos/romfs_src.c': 'syshost_romfs_open(dir);'}, [('runtime/romfs_build.c', 'romfs_build', 1, 9, 'b')])
f = sorted({x['file'] for x in r})
sys.exit(0 if f == ['runtime/main.c', 'runtime/romfs_build.c'] and all(x['layer'] == 'retired' for x in r) else 1)
\""
# a deny call row (a regex over the port text): a twin settings row is caught, the ini alias that maps its old key is not
cat > "$T/denycall.py" <<'PY'
import os, subprocess, sys
sys.path.insert(0, 'tools')
import dup_check as d
t = sys.argv[1]
os.makedirs(t, exist_ok=True)
subprocess.run(['git', 'init', '-q', t], check=True)
open(os.path.join(t, d.DENY_FILE), 'w').write('call\t\\.key\\s*=\\s*"fullscreen"\tgfx-host\t2026-12-07\ttwin row\n')
files = {'runtime/a_config_def.c': 'x\n    ITEM(.id = 1, .key = "fullscreen", .label = "Fullscreen"),\n',
         'runtime/b_config_def.c': '    {"game.fullscreen", "video.fullscreen", 0, NULL},\n'}
h, n = d.layer_deny(t, files, [])
sys.exit(0 if n == 1 and [x['where'] for x in h] == ['runtime/a_config_def.c:2'] and h[0]['kind'] == 'call' else 1)
PY
ok "deny layer call row: a twin settings row is caught, its ini alias is not" "python3 '$T/denycall.py' '$T/denycall'"
# port-owned launchers (owner 12-07): no rows until the profile has a [launcher] table; then a hand launcher is a deny hit
L=$T/lport; mkdir -p "$L/tools/linux"; git -C "$L" init -q
printf '#!/bin/sh\nexec ./game "$@"\n' > "$L/tools/linux/AppRun"; printf '[Desktop Entry]\nName=x\n' > "$L/tools/linux/x.desktop"
printf '[port]\nprefix = LP\n' > "$L/nxglue.profile"
git -C "$L" add -A && git -C "$L" -c user.email=t@t -c user.name=t commit -qm t
ok "launcher rows inactive without a [launcher] table" "python3 tools/dup_check.py --deny-only '$L' > '$T/o8' 2>&1"
printf '[port]\nprefix = LP\n[launcher]\nbinary = lp\n' > "$L/nxglue.profile"; git -C "$L" -c user.email=t@t -c user.name=t commit -qam tbl
ok "a port-owned AppRun / .desktop fails once the port has a [launcher] table" "! python3 tools/dup_check.py --deny-only '$L' > '$T/o9' 2>&1 && grep -q 'AppRun' '$T/o9' && grep -q 'x.desktop' '$T/o9'"
git -C "$L" rm -q tools/linux/AppRun tools/linux/x.desktop && git -C "$L" -c user.email=t@t -c user.name=t commit -qm del
ok "clean once the launchers are gone" "python3 tools/dup_check.py --deny-only '$L' > '$T/o10' 2>&1"
[ $fail = 0 ] && echo "dup-selftest: ok (16 expectations)"
exit $fail
