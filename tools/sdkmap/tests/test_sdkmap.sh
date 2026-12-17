#!/bin/sh
# tools/sdkmap/tests/test_sdkmap.sh: sdkmap on a fake input (fixture NSO of our own from tools/sdkbind/tests/mkfix.py,
# a fake bind.tsv / report, fake row sources, a fake services source). No game data. SPDX-License-Identifier: MIT
set -u
here=$(cd "$(dirname "$0")" && pwd); fails=0
T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT
check() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; fails=$((fails + 1)); fi; }
mkdir -p "$T/d/exefs" "$T/bind" "$T/pbind" "$T/rows" "$T/prows" "$T/svc"
python3 "$here/../../sdkbind/tests/mkfix.py" "$T/d/exefs/sdk" _ZN2nn4util3FooEv _ZN2nn4util3BarEv _ZN2nn2os3BazEv \
  FMOD_System_Create inflate _ZN2nn2os4PendEv _ZN2nn2os5PendBEv _ZN2nn2os6detail3Foo3BarEv _ZN2nn2os6detail3Foo3BazEv
printf '# header\nsdk\t0x1000\t16\t_ZN2nn4util3FooEv\tutil\tL0\t0\tsys-host\n' > "$T/bind/bind.tsv"
printf 'family util           L0 sys-host  bound: 1 of 2 row(s)\nfamily os.x           L2 sys-host  refused: layout variant unknown\n' > "$T/bind/report.txt"
printf '# header\nsdk\t0x1000\t16\t_ZN2nn2os4PendEv\tos.x\tL2\t0\tsys-host\n' > "$T/pbind/bind.tsv"
cat > "$T/rows/u.c" <<'EOT'
{ "util", NX_SDK_L0, 0u, NULL },
    SYSHOST_SDK_FN("util", NX_SDK_L0, "_ZN2nn4util3FooEv", "p", util_foo),
    SYSHOST_SDK_FN("os.x", NX_SDK_L0, "_ZN2nn4util3BarEv", "pp>i", util_bar),
EOT
cat > "$T/prows/o.c" <<'EOT'
    X_FN("os.x", "_ZN2nn2os4PendEv", "t", os_pend),
    X_FN("os.x", "_ZN2nn2os5PendBEv", "Bt", os_pendb),
EOT
cat > "$T/svc/s.c" <<'EOT'
static void thing_request(Req *req, Resp *resp) {
    switch (req->cmd) {
    case 0: do_real(req); resp_size(resp, 8); break;
    case 1: LOG("stub"); break;
    default: UNHANDLED("IThing");
    }
}
EOT
python3 -I "$here/../sdkmap.py" --svg --dump "$T/d/exefs" --port fake --bind "$T/bind" --pending "$T/pbind" --rows "$T/rows" \
  --pending-rows "$T/prows" --services "$T/svc" --out "$T/out" --date 2000-01-01 --libsig "$T/none.tsv" > "$T/log" 2>&1; rc=$?
check "runs, exit 0" "[ $rc = 0 ]"
S=$T/out/fake-2000-01-01.svg
check "svg and html written" "[ -s $S ] && [ -s $T/out/fake-2000-01-01.html ] && [ -s $T/out/fake-2000-01-01-services.svg ]"
cat > "$T/tip.py" <<'EOT'
import re, sys, html
t = open(sys.argv[1]).read()
for m in re.finditer(r'<title>(.*?)</title>', t, re.S):
    s = html.unescape(m.group(1))
    if s.startswith(sys.argv[2]): print(s); break
EOT
tip() { python3 -I "$T/tip.py" "$S" "$1"; }
check "bound row: GREEN" "tip 'nn::util::Foo' | grep -q 'state: GREEN'"
check "row without bind: BLUE with the family refusal" "tip 'nn::util::Bar' | grep -q 'state: BLUE' && tip 'nn::util::Bar' | grep -q 'refused: layout variant unknown'"
check "row source file:line in the hover" "tip 'nn::util::Foo' | grep -q 'src u.c:2'"
check "pending bind: PENDING; blocking pending row: BLUE" "tip 'nn::os::Pend()' | grep -q 'state: PENDING' && tip 'nn::os::PendB' | grep -q 'state: BLUE'"
check "unrelated function: GRAY" "tip 'nn::os::Baz' | grep -q 'state: GRAY'"
check "middleware: STAYS LIFTED BY DESIGN with the reason" "tip FMOD_System_Create | grep -q 'STAYS LIFTED BY DESIGN' && tip FMOD_System_Create | grep -q 'owner 11-19'"
check "standard codec: gray CANDIDATE" "tip inflate | grep -q 'state: GRAY' && tip inflate | grep -q 'CANDIDATE'"
check "module hover: totals and percent" "grep -q 'MODULE nn::util' $S && grep -q 'done (green): ' $S"
check "legend: the 4 states and pending" "grep -q 'stays lifted by design' $S && grep -q 'partial' $S && grep -q 'unimplemented' $S && grep -q 'pending' $S"
check "header says sized by guest code bytes" "grep -q 'sized by guest code bytes' $S"
check "services: command cells, stub is blue" "grep -q 'thing_request command 1' $T/out/fake-2000-01-01-services.svg && grep -A1 'thing_request command 1' $T/out/fake-2000-01-01-services.svg | grep -q 'STUB'"
python3 -I "$here/../sdkmap.py" --svg --dump "$T/d/exefs" --port fake --bind "$T/bind" --pending "$T/pbind" --pending-as-landed --rows "$T/rows" \
  --pending-rows "$T/prows" --out "$T/out2" --date 2000-01-01 --libsig "$T/none.tsv" > "$T/log2" 2>&1
check "--pending-as-landed: green" "grep -A3 'nn::os::Pend()' $T/out2/fake-2000-01-01.svg | grep -q 'state: GREEN'"
python3 -I "$here/../sdkmap.py" --svg --dump "$T/d/exefs" --port fake --bind "$T/bind" --pending "$T/pbind" --rows "$T/rows" \
  --pending-rows "$T/prows" --out "$T/out3" --date 2000-01-01 --libsig "$T/none.tsv" --min-pct 40 --min-module-pct 25 --other-max-pct 100 --view nn::os > "$T/log3" 2>&1
B=$T/out3/fake-2000-01-01.svg
check "bucketing: ONE other cell per module, per-state totals then the members" "python3 -I $T/tip.py $B 'OTHER in nn::os' | grep -q 'functions: 5' && python3 -I $T/tip.py $B 'OTHER in nn::os' | grep -q ' gray .*3 fn' && python3 -I $T/tip.py $B 'OTHER in nn::os' | grep -q ' pending .*1 fn' && python3 -I $T/tip.py $B 'OTHER in nn::os' | grep -q ' blue .*1 fn' && [ \$(grep -c '<title>OTHER in nn::os' $B) = 1 ]"
check "bucketing: small modules grouped, one other cell inside" "python3 -I $T/tip.py $B 'OTHER MODULES' | grep -q '3 modules' && python3 -I $T/tip.py $B 'OTHER in the small modules' | grep -q 'FMOD: FMOD_System_Create' && python3 -I $T/tip.py $B 'OTHER in the small modules' | grep -q ' design '"
check "bucketing: totals stay over all functions" "grep -q 'Total 144 bytes, 9 functions' $B && grep -q 'Bucketing:' $B"
python3 -I "$here/../sdkmap.py" --svg --dump "$T/d/exefs" --port fake --bind "$T/bind" --pending "$T/pbind" --rows "$T/rows" \
  --pending-rows "$T/prows" --out "$T/out4" --date 2000-01-01 --libsig "$T/none.tsv" --min-pct 40 --min-module-pct 25 --other-max-pct 100 --no-bucket > "$T/log4" 2>&1
python3 -I "$here/../sdkmap.py" --svg --dump "$T/d/exefs" --port fake --bind "$T/bind" --pending "$T/pbind" --rows "$T/rows" \
  --pending-rows "$T/prows" --out "$T/out6" --date 2000-01-01 --libsig "$T/none.tsv" --min-pct 40 --min-module-pct 25 > "$T/log6" 2>&1
check "cap: 'other' never above 10 percent of a block (smallest cells are 11-20 percent here, so nothing is bucketed)" "! grep -q 'OTHER' $T/out6/fake-2000-01-01.svg && ! grep -q 'OTHER MODULES' $T/out6/fake-2000-01-01.svg"
check "labels carry no state name: other (N)" "grep -q 'other (' $B && ! grep -q 'other: ' $B && ! grep -q '>other: ' $T/out3/fake-2000-01-01-view.svg"
check "--no-bucket: per-function cells, no other cells" "! grep -q 'OTHER (' $T/out4/fake-2000-01-01.svg && grep -q 'FMOD_System_Create' $T/out4/fake-2000-01-01.svg"
cat > "$T/tree.py" <<'EOT'
import base64, json, os, re, sys
sys.path.insert(0, sys.argv[2])
import sdkmap
t = open(sys.argv[1]).read()
raw = base64.b64decode(re.search(r'<script type="application/octet-stream" id="D">(.*?)</script>', t, re.S).group(1))
assert raw == open(sys.argv[1][:-5] + '.json.gz', 'rb').read(), 'sidecar .json.gz equals the embedded blob'
d = sdkmap.decode_blob(raw)
d['views'] = sdkmap.expand_views(d)
root = d['views'][0]['root']
def find(n, name):
    if n['n'] == name: return n
    for k in n.get('k', []):
        r = find(k, name)
        if r: return r
os_ = find(root, 'nn::os')
assert os_ and 'k' in os_, 'module node'
fo = find(os_, 'detail::Foo')
assert fo and len(fo['k']) == 2, 'collapsed namespace chain detail::Foo with 2 leaves'
assert sum(root['b'][:5]) == 144 and sum(root['c'][:5]) == 9, 'root totals count all functions'
assert d['views'][0]['states'] == [0, 1, 2, 3, 4, 5]
print('ok')
EOT
python3 -I "$here/../sdkmap.py" --svg --dump "$T/d/exefs" --port fake --bind "$T/bind" --pending "$T/pbind" --rows "$T/rows" \
  --pending-rows "$T/prows" --out "$T/out5" --date 2000-01-01 --libsig "$T/none.tsv" --no-bucket > "$T/log5" 2>&1
check "html: hierarchical data, chain collapsed, totals over all functions" "python3 -I $T/tree.py $T/out5/fake-2000-01-01.html $here/.. | grep -q '^ok'"
check "html: self-contained (no network, one data block)" "! grep -qE '(src|href)=.?http|fetch\\(|XMLHttp|<link' $T/out5/fake-2000-01-01.html && [ \$(grep -c 'id=\"D\"' $T/out5/fake-2000-01-01.html) = 1 ]"
check "--view writes a drill level svg" "[ -s $T/out3/fake-2000-01-01-view.svg ] && grep -q 'nn::os' $T/out3/fake-2000-01-01-view.svg"
# port sets: combined view of two fake ports, per-node port masks + libsig hits in the blob
mkdir -p "$T/d2/exefs" "$T/d1"
python3 "$here/../../sdkbind/tests/mkfix.py" "$T/d2/exefs/sdk" _ZN2nn4util3FooEv FMOD_System_Create
printf 'addr\tlib\tversion\tname\tmethod\tconfidence\tevidence\n9999\tzlib\t1.2.11\tinflate\tcall\tmed\tx\n' > "$T/d/libsig-sdk.tsv"
printf 'fake1\t%s\t-\t-\nfake2\t%s\t-\t-\n' "$T/d/exefs" "$T/d2/exefs" > "$T/ports.tsv"
python3 -I "$here/../sdkmap.py" --ports-file "$T/ports.tsv" --port fake1,fake2 --rows "$T/rows" --out "$T/out8" --date 2000-01-01 --no-bucket > "$T/log8" 2>&1
cat > "$T/ps.py" <<'EOT'
import base64, json, re, sys
sys.path.insert(0, sys.argv[2])
import sdkmap
t = open(sys.argv[1]).read()
d = sdkmap.decode_blob(base64.b64decode(re.search(r'id="D">(.*?)</script>', t, re.S).group(1)))
assert d['ports'] == ['fake1', 'fake2'], d['ports']
assert ['zlib', '1.2.11', 1] in d['libs'], d['libs']
v = sdkmap.expand_views(d)[0]['root']
m = {}
def walk(n):
    if 'z' in n: m[n['T'].split('\n')[0]] = n['pm']
    for k in n.get('k', []): walk(k)
walk(v)
assert m['nn::util::Foo()'] == 3 and m['FMOD_System_Create'] == 3 and m['nn::os::Baz()'] == 1, m
print('ok')
EOT
check "combined: port bit mask per leaf and ports / libsig hits in the blob" "python3 -I $T/ps.py $T/out8/fake1+fake2-2000-01-01.html $here/.. | grep -q '^ok'"
check "page JS parses (node --check)" "! command -v node >/dev/null || { python3 -I -c \"import re,sys;t=open(sys.argv[1]).read();print(re.search(r'<script>(.*?)</script>',t,re.S).group(1))\" $T/out8/fake1+fake2-2000-01-01.html > $T/page.js && node --check $T/page.js; }"
# backfill: names a port binds itself are green (hle_symbols.txt body) / blue (HLE_FUNC import); policy "replaced" is green
mkdir -p "$T/hle"
printf '# c\n_ZN2nn2os3BazEv\n' > "$T/hle/hle_symbols.txt"
printf 'HLE_FUNC("_ZN2nn2os6detail3Foo3BarEv", x) {}\n' > "$T/hle/h.c"
printf 'replaced\tinflate\tgfx-host\tdriver test\n' > "$T/pol.tsv"
python3 -I "$here/../sdkmap.py" --svg --dump "$T/d/exefs" --port fake --bind "$T/bind" --rows "$T/rows" --hle "$T/hle" --policy "$T/pol.tsv" \
  --out "$T/out7" --date 2000-01-01 --libsig "$T/none.tsv" > "$T/log7" 2>&1
S7=$T/out7/fake-2000-01-01.svg
tip7() { python3 -I "$T/tip.py" "$S7" "$1"; }
check "hle_symbols.txt name: GREEN, body replaced" "tip7 'nn::os::Baz' | grep -q 'state: GREEN' && tip7 'nn::os::Baz' | grep -q 'body replaced'"
check "HLE_FUNC name: BLUE, imports only" "tip7 'nn::os::detail::Foo::Bar' | grep -q 'state: BLUE' && tip7 'nn::os::detail::Foo::Bar' | grep -q 'for imports'"
check "policy replaced: GREEN with the library" "tip7 inflate | grep -q 'state: GREEN' && tip7 inflate | grep -q 'replaced by gfx-host'"
check "no --hle and no runtime dir: nothing replaced" "tip 'nn::os::Baz' | grep -q 'state: GRAY'"
check "layout + labels: gutters uniform, pixel-snapped, labels inside cells, wrap rules" "python3 -I $here/test_layout.py $here/.. | grep -q '^ok'"
check "layout: svg export text boxes lie inside their cells" "python3 -I $here/test_layout.py $here/.. $T/out/fake-2000-01-01.svg | grep -q '^ok svg'"
check "palette: colour-vision safe pairs (dE >= 15 under protan / deutan / tritan), label contrast >= 4.5" "python3 -I $here/cvd_check.py | grep -q '^ok'"
# descriptions + unlift status in the hover data (generic fixture names)
printf '# key\tkind\ttext\tconfidence\nnn::util\tmodule\tUtility toolbox for tests.\tok\nzlib\tlibrary\tDeflate for tests.\t?\n' > "$T/desc.tsv"
printf 'date_et\tfamily\tlibrary\tstate\tbranch_or_commit\trows\tports\treport\tnote\n2000-01-01\tzlib\tsys-host\tready\tprop/x/zlib\t1\tp\trep.md\t\n2000-01-02\tnn::util pilot\tsys-host\tlanded\tabc\t1\tp\trep2.md\t\n' > "$T/unl.tsv"
python3 -I "$here/../sdkmap.py" --ports-file "$T/ports.tsv" --port fake1,fake2 --rows "$T/rows" --out "$T/out9" --date 2000-01-01 --no-bucket --descriptions "$T/desc.tsv" --unlifts "$T/unl.tsv" > "$T/log9" 2>&1
cat > "$T/ds.py" <<'EOT'
import base64, re, sys
sys.path.insert(0, sys.argv[2])
import sdkmap
t = open(sys.argv[1]).read()
d = sdkmap.decode_blob(base64.b64decode(re.search(r'id="D">(.*?)</script>', t, re.S).group(1)))
assert d['desc'].get('nn::util') == ['Utility toolbox for tests.', 0], d['desc']
assert d['desc'].get('zlib') == ['Deflate for tests.', 1], d['desc']
assert 'nn::os' not in d['desc'] and all(len(v) == 2 for v in d['desc'].values())
assert d['stat']['zlib'].startswith('pending: prop/x/zlib (ready'), d['stat']
assert d['stat']['nn::util'].startswith('replaced by sys-host (landed 01-02'), d['stat']
print('ok')
EOT
check "descriptions + unlift status: once per module in the blob, unsure flag, status text" "python3 -I $T/ds.py $T/out9/fake1+fake2-2000-01-01.html $here/.. | grep -q '^ok'"
python3 -I "$here/../sdkmap.py" --ports-file "$T/ports.tsv" --port fake1 --rows "$T/rows" --out "$T/out10" --date 2000-01-01 --descriptions "$T/none" --unlifts "$T/none" > "$T/log10" 2>&1
check "missing descriptions / unlifts files: still renders" "[ -s $T/out10/fake1-2000-01-01.html ]"
# candidate cells (gray, host-native version likely): checker / stripes pattern, dark label with contrast >= 4.5 over the pattern
cat > "$T/cd.py" <<'EOT'
import sys
sys.path.insert(0, sys.argv[1])
import sdkmap as sm
assert sm.FGC == sm.DARK and min(sm.contrast(sm.FGC, c) for c in (sm.CHK1, sm.CHK2)) >= 4.5
vd = {'name': 't', 'title': 't', 'lines': [], 'states': [4], 'lt': [], 'root': {'n': 'r', 'k': [
    {'n': 'cand', 'z': 100, 's': 4, 'T': 'cand', 'f': 'cand', 'cnt': 1, 'cand': 100, 'pm': 0},
    {'n': 'plain', 'z': 60, 's': 4, 'T': 'plain', 'f': 'plain', 'cnt': 1, 'cand': 0, 'pm': 0}]}}
for pat in ('checker', 'stripes'):
    sm.CAND_PATTERN = pat
    svg = sm.render_level(vd, [], 600, 400)
    assert svg.count('fill="url(#chk)"') == 1 and '<pattern id="chk"' in svg, pat
    assert svg.count('fill="%s"' % sm.COL['gray']) == 1
assert 'rotate(-45)' in svg
# a group with candidate leaves: its gray segment is split, candidate part checker, rest plain gray (JS-equivalent twin)
g = {'n': 'r', 'k': [{'n': 'grp', 'k': [
    {'n': 'cand', 'z': 100, 's': 4, 'T': 'cand', 'f': 'cand', 'cnt': 1, 'cand': 100, 'pm': 0},
    {'n': 'plain', 'z': 100, 's': 4, 'T': 'plain', 'f': 'plain', 'cnt': 1, 'cand': 0, 'pm': 0}]}]}
sm.finish(g)
assert g['k'][0]['cb'] == 100 and g['cb'] == 100
svg = sm.render_level(dict(vd, root=g), [], 600, 400)
assert svg.count('fill="url(#chk)"') == 1 and svg.count('fill="%s"' % sm.COL['gray']) == 1, svg
print('ok')
EOT
check "candidate pattern: only candidate leaves use it, plain gray stays, labels dark (checker and stripes)" "python3 -I $T/cd.py $here/.. | grep -q '^ok'"
python3 -I "$here/../sdkmap.py" --ports-file "$T/ports.tsv" --port fake1 --rows "$T/rows" --out "$T/out11" --date 2000-01-01 --cand-pattern stripes > "$T/log11" 2>&1
check "html carries the chosen candidate pattern def" "grep -q . $T/out11/fake1-2000-01-01.html && python3 -I -c \"import base64,re,sys;sys.path.insert(0,'$here/..');import sdkmap;t=open('$T/out11/fake1-2000-01-01.html').read();d=sdkmap.decode_blob(base64.b64decode(re.search(r'id=\\\"D\\\">(.*?)</script>',t,re.S).group(1)));assert 'rotate(-45)' in d['cdef']\""
# candidates in the combined map: the cand bit survives the long-form-less leaf record (combined nso text), cb / cc on every group and bucket, checker segment at a nested group and in a bucket cell
python3 -I "$here/../sdkmap.py" --ports-file "$T/ports.tsv" --port fake1,fake2 --rows "$T/rows" --out "$T/out12" --date 2000-01-01 --unlifts "$T/none" --descriptions "$T/none" > "$T/log12" 2>&1
cat > "$T/cb.py" <<'EOT'
import sys, json, gzip
sys.path.insert(0, sys.argv[2])
import sdkmap as sm
doc = json.load(gzip.open(sys.argv[1]))
def walk(r, f):
    f(r)
    for k in (r[2] if r[0] == 0 else r[5] if r[0] == 2 else []): walk(k, f)
cand = []
walk(doc['views'][0]['root'], lambda r: cand.append(r) if r[0] == 1 and r[3] & 7 == 4 and r[3] >> 3 else None)
assert cand, 'no candidate leaf in the combined map'
v = sm.expand_views(doc)[0]; sm.finish(v['root'])
def groups(n):
    yield n
    for k in n.get('k', []):
        if 'k' in k: yield from groups(k)
tot = v['root']
assert tot['cb'] > 0 and tot['cc'] > 0 and tot['cb'] <= tot['b'][4] and tot['cc'] <= tot['c'][4], (tot['cb'], tot['cc'])
assert any(g['cb'] > 0 for g in groups(tot) if g is not tot), 'no nested group with candidates'
print('ok', len(cand))
EOT
check "combined: candidate leaves survive, cb/cc > 0 at the top and in a nested group" "python3 -I $T/cb.py $T/out12/fake1+fake2-2000-01-01.json.gz $here/.. | grep -q '^ok'"
cat > "$T/cb2.py" <<'EOT'
import sys
sys.path.insert(0, sys.argv[1])
import sdkmap as sm
sm.CAND_PATTERN = 'checker'
def lf(n, c): return {'n': n, 'z': 100, 's': 4, 'T': n, 'f': n, 'cnt': 1, 'cand': c, 'pm': 0}
bucket = sm.other_cell([lf('a', 100), lf('b', 0)], 'in m', 400, 'the module')
# the long-form-less record (nso text that GRE cannot match) keeps the bit through pack / expand
pk = sm.Packer(); r = pk.leaf(dict(lf('x', 100), T='x\nmodule: m\nguest bytes: 100   (sdk/main of 2 port(s): a,b @ 0x10)\nstate: GRAY (candidate: host-native version likely)\nwhy: w', f='x'), [])
assert r[3] >> 3 == 1, r
# group: nested group with a gray bucket that mixes candidates and plain
g = {'n': 'r', 'k': [{'n': 'outer', 'k': [{'n': 'inner', 'k': [lf('c', 100), bucket]}]}]}
sm.finish(g)
inner = g['k'][0]['k'][0]
assert inner['cb'] == 200 and inner['cc'] == 2 and g['cb'] == 200 and g['k'][0]['cb'] == 200, (inner['cb'], inner['cc'])
vd = {'name': 't', 'title': 't', 'lines': [], 'states': [4], 'lt': [], 'root': g}
svg = sm.render_level(vd, [], 600, 400)
assert 'fill="url(#chk)"' in svg   # outer group: checker segment
bsvg = sm.render_level(dict(vd, root={'n': 'r', 'k': [bucket]}), [], 600, 400)
assert bsvg.count('fill="url(#chk)"') == 1 and bsvg.count('fill="%s"' % sm.COL['gray']) == 1, bsvg   # bucket cell: half checker, half gray
print('ok')
EOT
check "cb on nested groups and buckets: checker segment at a nested group and in a bucket cell" "python3 -I $T/cb2.py $here/.. | grep -q '^ok'"

# ---- effort, game cell, Size by, filters with client-side bucketing
cat > "$T/eff.tsv" <<'EOT'
key	tier	weight	note
nn::util	B	0.5	t
nn::os	B	0.5	t
FMOD	D	0	t
EOT
mkdir -p "$T/g1/exefs"
python3 "$here/../../sdkbind/tests/mkfix.py" "$T/g1/exefs/sdk" _ZN2nn4util3FooEv _ZN2nn4util3BarEv _ZN2nn2os3BazEv _ZN2nn2os4PendEv FMOD_System_Create inflate
python3 "$here/../../sdkbind/tests/mkfix.py" "$T/g1/exefs/main" GameThingOne GameThingTwo
printf '# header\nsdk\t0x1000\t16\t_ZN2nn4util3FooEv\tutil\tL0\t0\tsys-host\n' > "$T/g1bind.tsv"; mkdir -p "$T/g1b"; cp "$T/g1bind.tsv" "$T/g1b/bind.tsv"
python3 -I "$here/../sdkmap.py" --dump "$T/g1/exefs" --port g1 --bind "$T/g1b" --rows "$T/rows" --effort "$T/eff.tsv" --out "$T/outg" --date 2000-01-01 --libsig "$T/none.tsv" > "$T/logg" 2>&1
check "game cell: always in the blob without --with-game, state design, effort 0, not in the text totals" "grep -q 'hidden unless the page toggle' $T/logg && python3 -I -c \"
import sys,base64,re
sys.path.insert(0,'$here/..'); import sdkmap as sm
d=sm.decode_blob(base64.b64decode(re.search(r'id=\\\"D\\\">(.*?)</script>',open('$T/outg/g1-2000-01-01.html').read(),re.S).group(1)))
r=sm.expand_views(d)[0]['root']; sm.finish(r)
g=[k for k in r['k'] if k.get('gm')==1]; assert len(g)==1 and g[0]['b'][3]>0 and sum(g[0]['e'])==0 and g[0]['zb']==g[0]['b'][3], g
assert d['bk']['on']==1 and d['bk']['mm']==0.5
print('ok')\" | grep -q '^ok'"
cat > "$T/eff.py" <<'EOT'
import sys
sys.path.insert(0, sys.argv[1])
import sdkmap as sm
t = {'nn::os': ('B', 0.5), 'zlib': ('A', 0.2), 'nn::ui2d': ('C', 2.0), 'FMOD': ('D', 0.0)}
f = lambda **k: dict(dict(state='gray', module='nn::os', imported=True), **k)
assert sm.fn_effort(f(), t, set(), 1) == 0.5
assert sm.fn_effort(f(imported=False), t, set(), 1) == 0.05
assert abs(sm.fn_effort(f(), t, set(), 3) - 0.6) < 1e-9
assert abs(sm.fn_effort(f(), t, {'nn::os'}, 1) - 0.35) < 1e-9
assert sm.fn_effort(f(module='zlib'), t, set(), 1) == 0.2 and sm.fn_effort(f(module='nn::ui2d'), t, set(), 1) == 2.0
assert sm.fn_effort(f(module='other'), t, set(), 1) == 2.0, 'unlisted module: tier C'
assert sm.fn_effort(f(state='design'), t, set(), 1) == 0.0, 'design leaf: effort 0'
assert sm.fn_effort(f(module='FMOD'), t, set(), 1) == 0.0, 'tier D: effort 0'
assert sm.fn_effort(f(module='game code'), t, set(), 1) == 0.0
assert sm.fn_effort(f(state='green'), t, set(), 1) == 0.5, 'green keeps its estimated effort'
print('ok')
EOT
check "effort estimate: tier x imported x ports x oracle; design / tier D / game = 0" "python3 -I $T/eff.py $here/.. | grep -q '^ok'"
check "page: hash state, layout by bytes / count / effort, game cell, design effort 0, filters re-lay out" "! command -v node >/dev/null || node $here/test_page.js $T/outg/g1-2000-01-01.html | grep -q '^ok page'"
# bucketing client-side: A has a big nn::os + tiny nn::util, B a big nn::util + tiny nn::fs
mkdir -p "$T/fa/exefs" "$T/fb/exefs"
python3 "$here/../../sdkbind/tests/mkfix.py" "$T/fa/exefs/sdk" _ZN2nn2os1AEv _ZN2nn2os1BEv _ZN2nn2os1CEv _ZN2nn2os1DEv _ZN2nn2os1EEv _ZN2nn4util2ZAEv
python3 "$here/../../sdkbind/tests/mkfix.py" "$T/fb/exefs/sdk" $(i=0; while [ $i -lt 30 ]; do printf '_ZN2nn4util2Y%dEv ' $i; i=$((i+1)); done) _ZN2nn2fs2QQEv
printf 'fixA\t%s\t-\t-\nfixB\t%s\t-\t-\n' "$T/fa/exefs" "$T/fb/exefs" > "$T/ports2.tsv"
python3 -I "$here/../sdkmap.py" --ports-file "$T/ports2.tsv" --port fixA,fixB --rows "$T/rows" --effort "$T/eff.tsv" --out "$T/outb" --date 2000-01-01 --libsig "$T/none.tsv" --min-module-pct 20 --other-max-pct 100 > "$T/logb" 2>&1
check "page: a module lumped into 'other modules' gets its own cell when filtered to the port where it is large" "! command -v node >/dev/null || node $here/test_page.js $T/outb/fixA+fixB-2000-01-01.html bucket | grep -q '^ok bucket'"

# unnamed internal code: one cell per SDK module under a group, state unknown, effort 0, mean over ports that have the module
python3 -I "$here/../sdkmap.py" --ports-file "$T/ports.tsv" --port fake2 --rows "$T/rows" --out "$T/out13" --date 2000-01-01 --unlifts "$T/none" --descriptions "$T/none" > "$T/log13" 2>&1
python3 -I "$here/../sdkmap.py" --ports-file "$T/ports.tsv" --port fake1 --rows "$T/rows" --out "$T/out13" --date 2000-01-01 --unlifts "$T/none" --descriptions "$T/none" > "$T/log13b" 2>&1
cat > "$T/un.py" <<'EOT'
import base64, re, sys
sys.path.insert(0, sys.argv[2])
import sdkmap
def load(p):
    t = open(p).read()
    d = sdkmap.decode_blob(base64.b64decode(re.search(r'id="D">(.*?)</script>', t, re.S).group(1)))
    return d, sdkmap.expand_views(d)[0]
def grp(v):
    g = [k for k in v['root']['k'] if k.get('gm') == 2]
    assert len(g) == 1 and g[0]['n'] == 'unnamed internal code', 'one unnamed group, gm flag 2'
    return g[0]
d1, v1 = load(sys.argv[1] + '/out13/fake1-2000-01-01.html'); d2, v2 = load(sys.argv[1] + '/out13/fake2-2000-01-01.html'); dc, vc = load(sys.argv[1] + '/out8/fake1+fake2-2000-01-01.html')
g1, g2, gc = grp(v1), grp(v2), grp(vc)
l1, l2, lc = g1['k'][0], g2['k'][0], gc['k'][0]
assert l1['n'] == 'sdk' and l1['s'] == 5 and l1['z'] > 0 and l1['e'] == 0 and l1['cnt'] >= 1, l1
assert 'estimated' in l1['T'] and 'UNKNOWN' in l1['T'], l1['T']
assert l1['z'] != l2['z'], 'fixtures differ'
assert lc['z'] == (l1['z'] + l2['z']) // 2 and lc['pm'] == 3 and lc['cnt'] == (l1['cnt'] + l2['cnt']) // 2, (lc['z'], l1['z'], l2['z'], lc['pm'])
assert 'mean over ports' in lc['T'] and 'mean over ports' not in l1['T']
assert d1['views'][0]['states'] == [0, 1, 2, 3, 4, 5] and d1['st'][5] == 'unnamed' and len(d1['col']) == 7 and len(d1['sl']) == 7 and d1['st'][6] == 'bypassed'
u = d1['views'][0]['sum']['unn']; assert u['b'] == l1['z'] and u['n'] == 1 and u['t'] >= u['b'], u
print('ok')
EOT
check "unnamed internal code: one cell per module (gm 2, state unknown, effort 0, estimated count), combined = mean over ports with pm mask, always in the blob" "python3 -I $T/un.py $T $here/.. | grep -q '^ok'"
check "unnamed: not in the svg totals" "! grep -q 'unnamed internal code' $S && grep -q 'hidden unless the page toggle Unnamed internal code is on' $T/log"
check "page: Unnamed internal code toggle, #unnamed=1 hash with game/port/state/size, state row, panel line" "! command -v node >/dev/null || node $here/test_page.js $T/outg/g1-2000-01-01.html unnamed | grep -q '^ok unnamed'"
check "page: unnamed cell follows the port filter and shows the combined mean" "! command -v node >/dev/null || node $here/test_page.js $T/outb/fixA+fixB-2000-01-01.html unnamedport | grep -q '^ok unnamedport'"

# ---- ONE other cell per group, drillable, re-bucket must shrink
cat > "$T/one.py" <<'EOT'
import argparse, sys
sys.path.insert(0, sys.argv[1])
import sdkmap as sm
def lf(n, z, s): return {'n': n, 'z': z, 's': s, 'T': n, 'f': n, 'cnt': 1, 'cand': 0, 'pm': 0, 'e': 0.0}
def args(**kw): return argparse.Namespace(**dict(dict(other_max_pct=10.0, min_pct=0.15, min_px=0, min_module_pct=0, no_bucket=False), **kw))
def others(n): return [k for k in n['k'] if k.get('o')]
# 1. mixed-state leftovers -> exactly one other cell, its segments (b) sum to its size
kids = [lf('big', 1000, 0)] + [lf('t%d' % i, 1, (0, 2, 4)[i % 3]) for i in range(9)]
root = sm.finish({'n': 'r', 'k': [{'n': 'nn::hid', 'k': kids}]})
sm.bucket_tree(root, args(), 1200, 700, [], top=True)
mod = root['k'][0]; o = others(mod)
assert len(o) == 1, 'one other cell per group: %d' % len(o)
o = o[0]
assert sum(1 for x in o['b'] if x) == 3 and sum(o['b']) == sm.nsize(o) == 9 and sum(o['c']) == 9, o['b']
assert [m['z'] for m in o['k']] == [1] * 9, 'members are the leaves'
assert 'blue' in o['x'] and 'gray' in o['x'] and 't8' in o['x'], o['x']
# drilling in the static twin: path 'nn::hid > other' lists the members
vd = {'name': 'r', 'title': 't', 'lines': [], 'states': [0, 2, 4], 'lt': [], 'root': root}
top = sm.render_level(vd, ['nn::hid'], 600, 400)
assert top.count('<title>OTHER in nn::hid') == 1, 'one other cell drawn'
inner = sm.render_level(vd, ['nn::hid', 'other'], 600, 400)
assert all(('>' + m['n']) in inner or ('<tspan' in inner) or m['n'] in inner for m in o['k']) and inner.count('<title>') >= 9, 'members drawn individually'
# 2. record twin: type-2 record round trip keeps one cell with mixed states
pk = sm.Packer(); rec = pk.node(o, [])
assert rec[0] == 2 and rec[1] == -1 and len(rec[5]) == 9, rec[:5]
# 3. re-bucketing an other cell must shrink the set
eq = sm.other_cell([lf('e%d' % i, 1, 4) for i in range(5)], 'in m', 100, 'the node')
sm.bucket_tree(eq, args(min_pct=40, other_max_pct=100), 1200, 700, ['m'])
assert len(eq['k']) == 5 and not others(eq), 'all members small: kept individually, no nested other'
ms = sm.other_cell([lf('big', 100, 4)] + [lf('s%d' % i, 1, 2 + (i % 2) * 2) for i in range(3)], 'in m', 103, 'the node')
sm.bucket_tree(ms, args(min_pct=5), 1200, 700, ['m'])
assert len(ms['k']) == 2 and len(others(ms)) == 1 and len(others(ms)[0]['k']) == 3, [k['n'] for k in ms['k']]
print('ok')
EOT
check "one other cell per group with mixed states, segments sum to its size, static drill lists members, record twin, re-bucket stops when it cannot shrink" "python3 -I $T/one.py $here/.. | grep -q '^ok'"
mkdir -p "$T/fo/exefs" "$T/rowso"
python3 "$here/../../sdkbind/tests/mkfix.py" "$T/fo/exefs/sdk" $(i=0; while [ $i -lt 30 ]; do printf '_ZN2nn4util2Y%dEv ' $i; i=$((i+1)); done) _ZN2nn2fs2QQEv
cat > "$T/rowso/o.c" <<'EOT'
{ "util", NX_SDK_L0, 0u, NULL },
    SYSHOST_SDK_FN("util", NX_SDK_L0, "_ZN2nn4util2Y0Ev", "p", y0),
    SYSHOST_SDK_FN("util", NX_SDK_L0, "_ZN2nn4util2Y1Ev", "p", y1),
    SYSHOST_SDK_FN("util", NX_SDK_L0, "_ZN2nn4util2Y2Ev", "p", y2),
EOT
python3 -I "$here/../sdkmap.py" --dump "$T/fo/exefs" --port fo --rows "$T/rowso" --out "$T/outo" --date 2000-01-01 --libsig "$T/none.tsv" --min-pct 20 --min-module-pct 0 --other-max-pct 100 > "$T/logo" 2>&1
check "page: an other cell is a drillable group (breadcrumb, back, reload keeps the path), state filter re-shares it, re-bucket stops" "! command -v node >/dev/null || node $here/test_page.js $T/outo/fo-2000-01-01.html other | grep -q '^ok other'"
# bypassed / not used (bypass.tsv): an NSO holding a marker name is bypassed whole, but only over gray / design: bound names stay green;
# an fn rule over a design name; a port-restricted rule that does not apply; no rules = no change; the blob carries the state
mkdir -p "$T/bp/exefs"
python3 "$here/../../sdkbind/tests/mkfix.py" "$T/bp/exefs/sdk" _ZN2nn4util3FooEv inflate FMOD_System_Create
python3 "$here/../../sdkbind/tests/mkfix.py" "$T/bp/exefs/subsdk0" _ZN5movie4PlayEv _ZN2nn4util3FooEv inflate
printf '# c\nnso\t^movie::\tmovie player on host FFmpeg\t*\towner test\nfn\t^FMOD\tnever loaded here\tbp\tev1\nfn\t^zlib\tother port only\tnotbp\tx\n' > "$T/bp.tsv"
python3 -I "$here/../sdkmap.py" --svg --dump "$T/bp/exefs" --port bp --bind "$T/bind" --out "$T/outbp" --date 2000-01-01 --libsig "$T/none.tsv" --bypass "$T/bp.tsv" --no-bucket > "$T/logbp" 2>&1
python3 -I "$here/../sdkmap.py" --svg --dump "$T/bp/exefs" --port bp --bind "$T/bind" --out "$T/outbp0" --date 2000-01-01 --libsig "$T/none.tsv" --bypass "$T/none.tsv" --no-bucket > "$T/logbp0" 2>&1
cat > "$T/bp.py" <<'EOT'
import re, sys, html
def tips(f):
    t = open(f).read(); return [html.unescape(m.group(1)) for m in re.finditer(r'<title>(.*?)</title>', t, re.S)]
def pick(L, name, nso):
    return [s for s in L if s.startswith(name) and ('(' + nso + ' @') in s]
A = tips(sys.argv[1]); B = tips(sys.argv[2])
mv = pick(A, 'movie::Play', 'subsdk0')[0]
assert 'state: BYPASSED' in mv and 'bypassed / not used: movie player on host FFmpeg (owner test)' in mv, mv
assert 'state: GRAY' in pick(B, 'movie::Play', 'subsdk0')[0], 'no rules: gray'
assert 'state: BYPASSED' in pick(A, 'inflate', 'subsdk0')[0] and 'CANDIDATE' not in pick(A, 'inflate', 'subsdk0')[0], 'bypass beats a gray candidate'
assert 'state: GRAY' in pick(A, 'inflate', 'sdk')[0] and 'CANDIDATE' in pick(A, 'inflate', 'sdk')[0], 'same name outside the bypassed NSO, port-restricted rule: stays gray'
assert 'state: GREEN' in pick(A, 'nn::util::Foo', 'subsdk0')[0], 'a bound name stays green inside a bypassed NSO'
assert 'state: BYPASSED' in pick(A, 'FMOD_System_Create', 'sdk')[0] and 'never loaded here' in pick(A, 'FMOD_System_Create', 'sdk')[0], 'fn rule over design'
assert 'STAYS LIFTED' in pick(B, 'FMOD_System_Create', 'sdk')[0], 'design without rules'
assert any(s.startswith('MODULE') and 'bypassed:' in s for s in A), 'module hover names the reason'
print('ok')
EOT
check "bypassed: NSO marker + fn rules, only over gray / design, never green, port-restricted, off without rules" "python3 -I $T/bp.py $T/outbp/bp-2000-01-01.svg $T/outbp0/bp-2000-01-01.svg | grep -q '^ok'"
cat > "$T/bp2.py" <<'EOT'
import base64, re, sys
sys.path.insert(0, sys.argv[2])
import sdkmap as sm
d = sm.decode_blob(base64.b64decode(re.search(r'id="D">(.*?)</script>', open(sys.argv[1]).read(), re.S).group(1)))
assert d['st'][6] == 'bypassed' and d['col'][6] == '#E69F00' and len(d['fg']) == 7 and d['sl'][6][0].startswith('Bypassed'), d['st']
v = sm.expand_views(d)[0]
assert 6 in v['states'], v['states']
r = v['root']; assert r['b'][6] > 0 and r['c'][6] > 0
assert sm.COL['bypassed'] not in [sm.COL[s] for s in sm.STATES if s != 'bypassed'], 'distinct colour'
assert sm.contrast(sm.FG['bypassed'], sm.COL['bypassed']) >= 4.5
print('ok')
EOT
check "bypassed: blob carries the state (colour, legend row, totals); colour distinct, label contrast >= 4.5" "python3 -I $T/bp2.py $T/outbp/bp-2000-01-01.html $here/.. | grep -q '^ok'"
check "bypassed: page JS parses (node --check)" "! command -v node >/dev/null || { python3 -I -c \"import re,sys;t=open(sys.argv[1]).read();print(re.search(r'<script>(.*?)</script>',t,re.S).group(1))\" $T/outbp/bp-2000-01-01.html > $T/bp.js && node --check $T/bp.js; }"
[ $fails = 0 ] && echo "sdkmap tests: ok" || { echo "sdkmap tests: $fails failed"; exit 1; }
