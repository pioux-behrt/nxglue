#!/bin/sh
# tools/i18n_scan_selftest.sh: tools/i18n_scan.sh on a made-up module (make i18n-check runs it first). Exit 1 on a failure.
set -u
S=$(cd "$(dirname "$0")" && pwd)/i18n_scan.sh
D=$(mktemp -d); trap 'rm -rf "$D"' EXIT
fail=0
ok()  { if "$@" > "$D/out" 2>&1; then :; else echo "FAIL (want pass): $*"; cat "$D/out"; fail=1; fi; }
bad() { if "$@" > "$D/out" 2>&1; then echo "FAIL (want fail): $*"; cat "$D/out"; fail=1; fi; }
has() { grep -qF -- "$1" "$D/out" || { echo "FAIL: no '$1' in the output of the last run"; cat "$D/out"; fail=1; }; }
mkdir -p "$D/gfx-host/strings" "$D/gfx-host/src/settings"
printf 'a.c\n' > "$D/gfx-host/strings/SOURCES"
cat > "$D/gfx-host/a.c" <<'EOF'
#include "a.h"
static const char *k[] = {"Off", "On", "Top left"};   // "Not this" (a comment)
/* "Nor this" */
void f(char *b, int n) {
    snprintf(b, 8, " Keep %.30s: %.40s?", "x", "y");
    snprintf(b, 8, "(%d-%d of %d)", 1, 2, 3);
    snprintf(b, 8, "%-*.*s Reverting in %d s", 1, 2, "z", n);
    LOG("[menu] %s: kept\n", "q");
    snprintf(b, 8, "100%% done" " now");
    snprintf(b, 8, "# applies after a restart");
    char c = '"'; (void)c; puts("GFXHOST_MENU"); puts("ini_form");
}
EOF
printf '# name\tenv\tvk\ttype\tport\tdefault\trange\taudience\tkey\tpage\tapply\tlabel\tchoices\tdescription\tplayer_help\tcost\tsection\n' > "$D/gfx-host/src/settings/settings.tsv"
printf 'GFXHOST_A\t-\t0\tstring\t1\toff\t-\tplayer\ta\tdisplay:1\tlive\tUpscaler\toff|0|Off;fsr|1|FSR 1\tUpscaler (Display page; live): how the image is scaled, 50%% of it.\t-\t-\t-\n' >> "$D/gfx-host/src/settings/settings.tsv"
printf 'GFXHOST_B\t-\t0\tint\t1\t0\t-\t-\t-\t-\t-\t-\t-\tnot a menu row\t-\t-\t-\n' >> "$D/gfx-host/src/settings/settings.tsv"
want='# applies after a restart
%1$s Reverting in %2$d s
(%1$d-%2$d of %3$d)
100%% done now
FSR 1
Keep %1$s: %2$s?
Off
On
Top left
Upscaler
how the image is scaled, 50% of it.'
ok sh "$S" keys "$D/gfx-host"
printf '%s\n' "$want" | sed 's/^#/\\#/' | LC_ALL=C sort > "$D/want"
cmp -s "$D/out" "$D/want" || { echo "FAIL: keys"; diff "$D/want" "$D/out"; fail=1; }
{ echo '# comment'; sh "$S" seed "$D/gfx-host"; } > "$D/gfx-host/strings/en.tsv"
ok sh "$S" check "$D/gfx-host"; has "0 missing, 0 stale"
printf 'Top left\ttext only\n' > "$D/gfx-host/strings/scan-ignore.tsv"       # an ignored key that en.tsv still has: STALE
bad sh "$S" check "$D/gfx-host"; has "STALE"; rm "$D/gfx-host/strings/scan-ignore.tsv"
echo '    puts("A new label");' >> "$D/gfx-host/a.c"                         # a new text without a line: MISSING
bad sh "$S" check "$D/gfx-host"; has "MISSING (add to strings/en.tsv or strings/scan-ignore.tsv): A new label"
sh "$S" seed "$D/gfx-host" >> "$D/gfx-host/strings/en.tsv"; ok sh "$S" check "$D/gfx-host"
printf 'Off\t=\tr\t\n' >> "$D/gfx-host/strings/en.tsv"                        # a duplicate line: BAD
bad sh "$S" check "$D/gfx-host"; has "duplicate key: Off"
sed -i '$d' "$D/gfx-host/strings/en.tsv"; printf 'Zed\t=\tq\t\n' >> "$D/gfx-host/strings/en.tsv"   # a bad flag (and STALE)
bad sh "$S" check "$D/gfx-host"; has "BAD"
[ $fail -eq 0 ] && echo "i18n_scan selftest: PASS"
exit $fail
