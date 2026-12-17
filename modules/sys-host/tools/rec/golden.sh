#!/bin/sh
# tools/rec/golden.sh <hhreplay> <expect.tsv> <recordings dir>: make test-golden. Each row of expect.tsv:
#   name <TAB> root <TAB> expect (pass | xfail) <TAB> masks (space-separated root:name:cmd:where:off:len, or -) <TAB> note
# runs `hhreplay golden <dir>/<name>.hhrec --root <root>`. pass rows must exit 0. xfail rows must not exit 0 (an
# xfail that passes is XPASS, a failure: change the row to pass). No recording: SKIP. SPDX-License-Identifier: MIT
set -u
bin=$1 tsv=$2 dir=$3
pass=0 fail=0 skip=0 xfail=0 xpass=0
tab=$(printf '\t')
rows=$(grep -v '^#' "$tsv" | grep -v '^$')
while IFS="$tab" read -r name root expect masks note; do
    [ -n "$name" ] || continue
    f="$dir/$name.hhrec"
    if [ ! -f "$f" ]; then echo "SKIP golden $name [$root]: no local recording $f (README.md, Recording)"; skip=$((skip + 1)); continue; fi
    margs=""
    if [ "$masks" != "-" ]; then for m in $masks; do margs="$margs --mask $m"; done; fi
    out=$("$bin" golden "$f" --root "$root" $margs 2>&1); rc=$?
    line=$(printf '%s\n' "$out" | grep '^hhreplay golden' | tail -1)
    case "$expect:$rc" in
    pass:0) echo "PASS golden $name [$root]: $line"; pass=$((pass + 1)) ;;
    pass:*) echo "FAIL golden $name [$root] rc=$rc: $line"; printf '%s\n' "$out" | grep differ | head -5; fail=$((fail + 1)) ;;
    xfail:0) echo "XPASS golden $name [$root]: expected to fail ($note): make it a pass row"; xpass=$((xpass + 1)) ;;
    xfail:2) echo "FAIL golden $name [$root]: replay error: $(printf '%s\n' "$out" | tail -1)"; fail=$((fail + 1)) ;;
    xfail:*) echo "XFAIL golden $name [$root] rc=$rc: $note"; echo "      $line"; xfail=$((xfail + 1)) ;;
    *) echo "FAIL golden $name: bad expect column '$expect'"; fail=$((fail + 1)) ;;
    esac
done <<EOF
$rows
EOF
echo "test-golden: pass=$pass fail=$fail skip=$skip xfail=$xfail xpass=$xpass"
[ $fail = 0 ] && [ $xpass = 0 ]
