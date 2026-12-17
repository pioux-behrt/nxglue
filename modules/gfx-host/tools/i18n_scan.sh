#!/bin/sh
# tools/i18n_scan.sh: the inventory of the menu / HUD / toast / setup-screen text a module shows (UI i18n M1 step 1).
#   tools/i18n_scan.sh list  <module dir>   kind<TAB>file:line<TAB>key for every text the scan finds (all uses)
#   tools/i18n_scan.sh keys  <module dir>   the unique keys, sorted (minus <module>/strings/scan-ignore.tsv)
#   tools/i18n_scan.sh check <module dir>   <module>/strings/en.tsv against the scan: fails (exit 1) on a key the scan
#                                           finds that en.tsv lacks (MISSING), an en.tsv key the scan no longer finds
#                                           (STALE), a malformed or duplicate en.tsv line (BAD)
#   tools/i18n_scan.sh seed  <module dir>   en.tsv lines for the MISSING keys (to append by hand, then review the flags)
# What it reads: the C files named in <module>/strings/SOURCES (one path per line, relative to the module) and the
# module's src/settings/settings.tsv (the one settings format, 17 columns; menu rows only: label, choice labels,
# player_help, and for gfx-host's own table the help body the menu shows, see lib_help_body in src/nvn/menu.c).
# A C text is a string literal outside comments (literals next to each other on one line are joined) that looks like
# words a person reads: log lines ("[tag] ...", "...\n"), file names and GFXHOST_-style names are left out; what is left
# and is still not menu text (debug lines, ini forms) goes in strings/scan-ignore.tsv (key<TAB>reason).
# The key is the text with its outer spaces trimmed, a leading # written \#, and (C texts only; a settings table text is
# kept as written) its printf conversions made positional: %s %d -> %1$s %2$d, %.33s -> %1$s, %.1f -> %1$f, a * width
# takes no slot; conversions d i u x s c f only. That is the form of the string table (proposals/gfx-host/20261122-ui-i18n.md).
# en.tsv columns (its header has the details): key, text (= : the key itself), flags (r reviewed, d draft, s short form,
# x do not translate), budget (cells; blank = from the layout). Shell + awk only (no Python in the build).
set -eu
mode=${1:-}; mod=${2:-}
[ -n "$mode" ] && [ -d "$mod" ] || { echo "usage: $0 list|keys|check|seed <module dir>" >&2; exit 2; }
S=$mod/strings
[ -f "$S/SOURCES" ] || { echo "i18n_scan: $S/SOURCES missing" >&2; exit 2; }

# lit FILE: FILE:LINE<TAB>literal for each C string literal outside comments (same-line neighbours joined)
lit() {
    awk '
    { s = $0; i = 1; n = length(s); cur = ""; have = 0; lastend = 0
      while (i <= n) {
        c = substr(s, i, 1)
        if (inc) { if (substr(s, i, 2) == "*/") { inc = 0; i += 2 } else i++; continue }
        if (substr(s, i, 2) == "/*") { inc = 1; i += 2; continue }
        if (substr(s, i, 2) == "//") break
        if (c == "\047") { if (substr(s, i + 1, 1) == "\\") i += 4; else i += 3; continue }
        if (c == "\"") {
          j = i + 1; t = ""
          while (j <= n) { d = substr(s, j, 1); if (d == "\\") { t = t substr(s, j, 2); j += 2; continue } if (d == "\"") break; t = t d; j++ }
          gap = substr(s, lastend + 1, i - lastend - 1)
          if (have && gap ~ /^[ \t]*$/) cur = cur t; else { if (have) print FILENAME ":" FNR "\t" cur; cur = t; have = 1 }
          lastend = j; i = j + 1; continue
        }
        i++
      }
      if (have) print FILENAME ":" FNR "\t" cur }' "$1"
}

# the C texts that look like words a person reads
vis() {
    awk -F '\t' '
    { t = $2
      if (t ~ /^#include/ || t ~ /^\[[a-z0-9_ -]+\]/ || t ~ /\\n$/) next
      if (t ~ /\.(h|c|inc|tsv|ini|txt|png|spv)$/ || t ~ /^[A-Z0-9_]+(=.*)?$/) next
      if (t !~ /[A-Z][a-z]|[a-z] [a-z(]|[a-z]  ?[A-Z]|^ [A-Za-z]|^[(*#] *[a-z]|^\(|[a-z]\)$/) next
      print "c\t" $1 "\t" t }'
}

# the settings table's menu rows (the one settings format, 17 columns): label, choice labels, player_help (the text the
# panel shows), and for gfx-host's table the help body; state rows are never shown
tsv() {   # tsv <shown path> <file> <1: gfx-host's table (lib_help_body) | 0>
    awk -F '\t' -v f="$1" -v lib="$3" '
    /^#/ || NF != 17 { next }
    { aud = $8; lab = $12; ch = $13; desc = $14; ph = $15
      if (aud == "-" || aud == "" || aud == "state" || lab == "-" || lab == "") next   # (state: the ini state, never shown)
      w = f ":" NR
      print "label\t" w "\t" lab
      if (ch != "-" && ch != "dynamic" && ch != "") {
        m = split(ch, it, ";"); for (k = 1; k <= m; k++) { split(it[k], p, "|"); if (p[3] != "") print "choice\t" w "\t" p[3] } }
      if (lib) {   # lib_help_body: "Label (page; live; ...): what it does" shows "what it does"
        o = index(desc, "("); h = desc
        if (o) { r = substr(desc, o); c = index(r, "): "); dt = index(desc, ". ")
                 if (c && !(dt && dt < o)) h = substr(r, c + 3) }
        if (h != "") print "help\t" w "\t" h }
      if (ph != "-" && ph != "") print "help\t" w "\t" ph }' "$2"
}

# key normal form: outer spaces trimmed, \" unescaped, printf conversions positional
norm() {
    awk -F '\t' -v OFS='\t' '
    { t = $3; gsub(/\\"/, "\"", t); sub(/^[ \t]+/, "", t); sub(/[ \t]+$/, "", t)
      if ($1 != "c") { sub(/^#/, "\\#", t); $3 = t; if (t != "") print; next }
      out = ""; k = 0
      while (match(t, /%(%|[-+ #0]*(\*|[0-9]+)?(\.(\*|[0-9]+))?(hh|h|ll|l|z|j|t)?[diuxscf])/)) {
        cv = substr(t, RSTART, RLENGTH); out = out substr(t, 1, RSTART - 1); t = substr(t, RSTART + RLENGTH)
        if (cv == "%%") { out = out "%%"; continue }
        ty = substr(cv, length(cv)); ty = ty ~ /[sc]/ ? "s" : ty == "f" ? "f" : "d"
        k++; out = out "%" k "$" ty
      }
      $3 = out t; sub(/^#/, "\\#", $3); if ($3 != "") print }'
}

list() {
    while IFS= read -r f; do
        case $f in ''|'#'*) continue;; esac
        [ -f "$mod/$f" ] || { echo "i18n_scan: $mod/$f (strings/SOURCES) missing" >&2; exit 2; }
        (cd "$mod" && lit "$f") | vis
    done < "$S/SOURCES"
    [ ! -f "$mod/src/settings/settings.tsv" ] || tsv src/settings/settings.tsv "$mod/src/settings/settings.tsv" \
        "$([ "$(basename "$(cd "$mod" && pwd)")" = gfx-host ] && echo 1 || echo 0)"
}

ign() { [ -f "$S/scan-ignore.tsv" ] && grep -v '^#' "$S/scan-ignore.tsv" | cut -f1 || true; }

keys() {
    list | norm | cut -f3 | LC_ALL=C sort -u > "$T/all"
    ign | LC_ALL=C sort -u > "$T/ign"
    LC_ALL=C comm -23 "$T/all" "$T/ign"
}

T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
case $mode in
list) list | norm ;;
keys) keys ;;
check|seed)
    keys > "$T/scan"
    E=$S/en.tsv; [ -f "$E" ] || : > "$T/en"
    bad=0
    if [ -f "$E" ]; then
        awk -F '\t' '/^#/ || /^$/ { next }
            NF != 4 || $1 == "" || $2 == "" || $3 !~ /^[rdsx]+$/ || $4 !~ /^[0-9]*$/ { print "BAD " FILENAME ":" NR ": want key<TAB>text<TAB>flags<TAB>budget, flags of r d s x"; b = 1 }
            seen[$1]++ == 1 { print "BAD " FILENAME ":" NR ": duplicate key: " $1; b = 1 }
            END { exit b }' "$E" || bad=1
        grep -v '^#' "$E" | awk -F '\t' 'NF { print $1 }' | LC_ALL=C sort -u > "$T/en"
    fi
    LC_ALL=C comm -23 "$T/scan" "$T/en" > "$T/miss"
    LC_ALL=C comm -13 "$T/scan" "$T/en" > "$T/stale"
    if [ "$mode" = seed ]; then awk '{ print $0 "\t=\tr\t" }' "$T/miss"; exit 0; fi
    sed 's/^/MISSING (add to strings\/en.tsv or strings\/scan-ignore.tsv): /' "$T/miss"
    sed 's/^/STALE (in strings\/en.tsv, no longer in the sources): /' "$T/stale"
    n=$(wc -l < "$T/scan"); m=$(wc -l < "$T/miss"); s=$(wc -l < "$T/stale")
    echo "i18n-scan $mod: $n keys, $m missing, $s stale"
    [ "$m" -eq 0 ] && [ "$s" -eq 0 ] && [ "$bad" -eq 0 ] ;;
*) echo "usage: $0 list|keys|check|seed <module dir>" >&2; exit 2 ;;
esac
