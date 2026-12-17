#!/bin/bash
# SPDX-License-Identifier: MIT
# tools/ports/screens-rows_selftest.sh: the screens-rows check on good and bad rows files (unknown kind, crop outside the
# surface, missing set, over a limit, ...), and the author tool's cut / scan / preview on images the selftest draws itself
# (flat colours and rectangles, never a game picture). Prints the peak RSS of scan and preview (/usr/bin/time -v).
set -u
L=$(cd "$(dirname "$0")/../.." && pwd); d=$(mktemp -d "${TMPDIR:-/tmp}/screens-st.XXXXXX"); trap 'rm -rf "$d"' EXIT
B=$(SCREENS_AUTHOR_TMP=$d/bin SCREENS_AUTHOR_ROOT=$L sh "$L/tools/ports/screens-author" --build-only 2>"$d/b.err") || { echo "FAIL build"; cat "$d/b.err"; exit 1; }
n=0; fail=0
ok() { n=$((n + 1)); if eval "$2"; then :; else echo "FAIL $1"; sed 's/^/  /' "$d/o" | tail -6; fail=1; fi; }
chk() { "$B" check "$1" > "$d/o" 2>&1; R=$?; }
T=$'\t'
good() { cat <<G
# t
*${T}screen${T}-${T}default=hud expand=on safe=0.02 surface=320x240
*${T}set${T}play${T}layout=hud
*${T}set${T}menu${T}layout=large swap=1 hold=6
*${T}widget${T}talk${T}src=1:0,0,320,96 at=bottom-left dx=0.01 dy=-0.01 scale=0.8 fade=0.35@120/30 sets=play flags=bars
*${T}widget${T}map${T}src=1:240,160,80,80 at=top-right sets=play,menu opacity=0.8 flags=window,integer
*${T}tap${T}item_next${T}at=300,120 pad=dpad_right sets=play label=Next item
*${T}tap${T}on_map${T}widget=map pad=button_x mode=hold
0123456789abcdef${T}state${T}menu${T}set=menu mem=main+0x10 type=u8 mask=0xf eq=1
G
}
good > "$d/good.tsv"; chk "$d/good.tsv"; ok "a good file passes" "[ \$R = 0 ] && grep -q '^PASS .*2 widgets, 3 sets, 2 taps, 1 state rules' '$d/o'"
bad() { # name expect sed-expr
  good | sed "$3" > "$d/bad.tsv"; chk "$d/bad.tsv"; ok "$1" "[ \$R = 1 ] && grep -q '^FAIL .*$2' '$d/o'"; }
bad "unknown kind"            "unknown kind .widgit"        "s/widget${T}talk/widgit${T}talk/"
bad "unknown key"             "unknown key .colour"         's/scale=0.8/colour=3/'
bad "crop outside the surface" "crop outside the 320x240"    's/0,0,320,96/0,200,320,96/'
bad "empty crop"              "crop is empty"                's/0,0,320,96/0,0,0,96/'
bad "missing set (widget)"    "set .pause. is not defined"   's/sets=play flags=bars/sets=pause flags=bars/'
bad "missing set (tap)"       "set .nowhere. is not defined" 's/sets=play label/sets=nowhere label/'
bad "missing set (state)"     "set=ghost: no such set"       's/set=menu mem/set=ghost mem/'
bad "tap to a missing widget" "widget=nomap: no such widget" 's/widget=map/widget=nomap/'
bad "duplicate widget name"   "widget .talk. twice"          's/widget\(\t\)map/widget\1talk/'
bad "bad anchor"              "at=middle: not an anchor"     's/at=top-right/at=middle/'
bad "bad build id"            "build .xyz"                  's/^0123456789abcdef/xyz/'
bad "bad fade"                "fade=0.35@120"                's,fade=0.35@120/30,fade=0.35@120,'
bad "unknown flag"            "unknown flag .glow"          's/flags=window,integer/flags=glow/'
bad "long name"               "widget name"                  's/widget\(\t\)talk/widget\1aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa/'
bad "tap without pad"         "tap has no pad="              's/ pad=dpad_right//'
bad "state without value test" "exactly one of eq"           's/ eq=1//'
bad "three columns"           "needs 4 tab-separated"        "s/^\*${T}set${T}play${T}/*${T}set${T}play /"
over() { # name kind count line-template limit-text
  { good; i=0; while [ $i -lt $2 ]; do i=$((i + 1)); printf "$3\n" "$i"; done; } > "$d/over.tsv"; chk "$d/over.tsv"; ok "$1" "[ \$R = 1 ] && grep -q '$4' '$d/o'"; }
over "over 32 widgets"   31 "*${T}widget${T}w%d${T}src=1:0,0,8,8 at=top"    "over the limit of 32"
over "over 16 sets"      14 "*${T}set${T}s%d${T}layout=hud"                 "over the limit of 16"
over "over 16 taps"      15 "*${T}tap${T}t%d${T}at=1,1 pad=a"               "over the limit of 16"
over "over 16 state rules" 16 "*${T}state${T}r%d${T}set=play mem=0x10 type=u8 eq=1" "over the limit of 16"
{ good; printf '*\tscreen\t-\tdefault=main\n'; } > "$d/two.tsv"; chk "$d/two.tsv"; ok "a second screen row" "[ \$R = 1 ] && grep -q 'a second screen row' '$d/o'"
# the PRE wrapper on a fixture root
mkdir -p "$d/r/ports/demo" "$d/r/ports/other"; cp "$d/good.tsv" "$d/r/ports/demo/screens.tsv"
SCREENS_AUTHOR_ROOT=$L sh "$L/tools/ports/screens-rows.sh" --root "$d/r" > "$d/o" 2>&1; R=$?; ok "wrapper: a clean root passes" "[ \$R = 0 ] && grep -q '^screens-rows: ok (1 files)' '$d/o'"
cp "$d/bad.tsv" "$d/r/ports/other/screens.tsv"; sed -i 's/widget/widgit/' "$d/r/ports/other/screens.tsv"
SCREENS_AUTHOR_ROOT=$L sh "$L/tools/ports/screens-rows.sh" --root "$d/r" > "$d/o" 2>&1; R=$?; ok "wrapper: a bad port fails with its path" "[ \$R = 1 ] && grep -q '^FAIL ports/other/screens.tsv:' '$d/o' && grep -q '^screens-rows: FAIL' '$d/o'"
rm -rf "$d/r"; SCREENS_AUTHOR_ROOT=$L sh "$L/tools/ports/screens-rows.sh" --root "$L" > "$d/o" 2>&1; R=$?; ok "this checkout passes" "[ \$R = 0 ]"
# ---- cut / scan / preview on drawn images
D=$d/img; mkdir -p "$D"
# a 400x600 window shot: main 400x240 at 0,0 (grey, a red block), sub 320x240 at 40,300 (blue ground, a white and a yellow block)
"$B" draw "$D/shot.png" 400 600 30,30,30 0,0,400,240,90,90,90 20,20,60,40,200,30,30 40,300,320,240,20,40,160 50,310,100,30,255,255,255 280,500,30,30,255,220,0 || { echo "FAIL draw"; fail=1; }
"$B" cut --main 0,0,400,240 --sub 40,300,320,240 --main-native 400x240 --sub-native 320x240 "$D/shot.png" "$D/s1" > "$d/o" 2>&1; R=$?
ok "cut writes both images" "[ \$R = 0 ] && [ -s '$D/s1-main.png' ] && [ -s '$D/s1-sub.png' ]"
"$B" cut --sub 40,300,320,400 "$D/shot.png" "$D/bad" > "$d/o" 2>&1; R=$?; ok "cut: a rect outside the shot fails" "[ \$R != 0 ] && grep -q 'outside the 400x600 shot' '$d/o'"
# second shot of the state: the yellow block moved (a changing element), the white one stayed
"$B" draw "$D/s2-sub.png" 320x240 2>/dev/null; "$B" draw "$D/s2-sub.png" 320 240 20,40,160 10,10,100,30,255,255,255 150,100,30,30,255,220,0 || fail=1
: > "$d/prop.tsv"
/usr/bin/time -v "$B" scan --size 320x240 --set play --out "$d/prop.tsv" --changed "$D/changed.png" "$D/s1-sub.png" "$D/s2-sub.png" > "$d/o" 2> "$d/tv"; R=$?
ok "scan finds the static block only" "[ \$R = 0 ] && [ \$(grep -c '^\\*.widget.play_' '$d/prop.tsv') = 1 ] && grep -q 'src=1:10,10,100,30 at=top-left' '$d/prop.tsv' && [ -s '$D/changed.png' ]"
{ printf "*\tset\tplay\tlayout=hud\n"; cat "$d/prop.tsv"; } > "$d/prop2.tsv"; "$B" check "$d/prop2.tsv" > "$d/o" 2>&1; R=$?; ok "the proposed rows pass check" "[ \$R = 0 ]"
rss=$(awk '/Maximum resident set size/{print $NF}' "$d/tv"); echo "scan peak RSS: ${rss:-?} kB (320x240 x2 shots)"
cat > "$d/pv.tsv" <<P
*${T}screen${T}-${T}default=hud surface=320x240
*${T}set${T}play${T}layout=hud
*${T}widget${T}talk${T}src=1:10,10,100,30 at=bottom-left sets=play flags=bars
*${T}widget${T}blk${T}src=1:150,100,30,30 at=top-right sets=play
P
mkdir -p "$D/pv"; /usr/bin/time -v "$B" preview "$d/pv.tsv" --main "$D/s1-main.png" --sub "$D/s1-sub.png" --set play --out "$D/pv" > "$d/o" 2> "$d/tv"; R=$?
ok "preview writes a sheet per window shape + the sub image" "[ \$R = 0 ] && [ -s '$D/pv/play-16x9.png' ] && [ -s '$D/pv/play-16x10.png' ] && [ -s '$D/pv/play-4x3.png' ] && [ -s '$D/pv/play-21x9.png' ] && [ -s '$D/pv/play-upright.png' ] && [ -s '$D/pv/play-sub.png' ]"
ok "preview: bars widget sits in the 4:3 bar, over the picture at 16:9" "grep -q '^4x3 play talk: rect [0-9]*,[0-9]* ' '$d/o' && grep -q '^16x9 play talk:' '$d/o'"
rss=$(awk '/Maximum resident set size/{print $NF}' "$d/tv"); echo "preview peak RSS: ${rss:-?} kB (5 window shapes up to 1680x720)"
[ $fail = 0 ] && echo "screens-rows selftest: ok ($n checks)" || { echo "screens-rows selftest: FAIL"; exit 1; }
