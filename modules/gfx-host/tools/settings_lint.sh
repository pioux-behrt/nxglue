#!/bin/bash
# tools/settings_lint.sh: report-only lint of a settings table against docs/SETTINGS-STANDARD.md.
#   settings_lint.sh [--strict] tsv  <settings.tsv>...   a library / port table in the one settings format
#                                                         (17 columns, sys-host docs/SETTINGS-FORMAT.md)
#   settings_lint.sh [--strict] list <file|->...          a port's --list-settings output (C SetdescItem tables)
# Prints "WARN <where> <rule>: <text>" for a break of the standard, "INFO <where> <rule>: <text>" for a migration item
# FAIL <where> L12 for a cost above 1 without an evidence tag (";ev:<proposal note>" in the cost note: a bench with a
# checked run-ident line), # or a page / section outside the standard set, then one summary line. Exit 0 (report-only) unless --strict and a WARN.
# Port words: NXGLUE_PORT_WORDS (colon-separated files, one ERE per line, # comments; the rt-names convention): a key,
# label or page id that names a port is a WARN (S2: rows are gated by facts, never port names).
# SPDX-License-Identifier: MIT
set -u
strict=0
[ "${1:-}" = --strict ] && strict=1 && shift
mode=${1:-}; shift || true
case "$mode" in tsv|list) ;; *) echo "usage: $0 [--strict] tsv|list <file>..." >&2; exit 2;; esac
[ $# -ge 1 ] || { echo "usage: $0 [--strict] tsv|list <file>..." >&2; exit 2; }
words=$(for f in $(echo "${NXGLUE_PORT_WORDS:-}" | tr ':' ' '); do [ -f "$f" ] && grep -v '^[[:space:]]*\(#\|$\)' "$f"; done | paste -sd'|' -)
out=$(awk -v mode="$mode" -v words="$words" -F'\t' '
function fail(r, t) { printf "FAIL %s:%d %s: %s\n", FILENAME, FNR, r, t; nf++ }
function warn(r, t) { printf "WARN %s:%d %s: %s\n", FILENAME, FNR, r, t; nw++ }
function info(r, t) { printf "INFO %s:%d %s: %s\n", FILENAME, FNR, r, t; ni++ }
function snake(s) { return s ~ /^[a-z][a-z0-9_]*$/ && length(s) <= 32 }
function portword(s) { return words != "" && tolower(s) ~ ("(" tolower(words) ")") }
BEGIN { split("display audio controls system game debug", sp, " "); for (i in sp) stdpage[sp[i]] = 1
        split("video game audio input system debug net", ss, " "); for (i in ss) stdsec[ss[i]] = 1 }
FNR == 1 { delete seen; sec = ""; rows = 0 }
mode == "tsv" && /^#/ { next }
mode == "tsv" && NF == 0 { next }
mode == "tsv" {
    ph = "-"; co = "-"
    if (NF == 17) { ty = $4; def = $6; aud = $8; key = $9; page = $10; ap = $11; lab = $12; ch = $13; ph = $15; co = $16 }
    else if (!rows) { info("L0", NF " columns: not the 17-column settings format, file skipped"); nextfile }
    else { warn("L0", "not 17 tab-separated columns (" NF ")"); next }
    rows++
    if (aud == "-" || aud == "state") next                 # (environment / ini only, or ini state: not a menu row)
    if (aud !~ /^(player|advanced|debug)$/) warn("L10", "audience \"" aud "\" (player, advanced, debug)")
    if (key == "-" || key == "") key = $1
    if (!snake(key)) warn("L1", "key \"" key "\" is not lower_snake (at most 32)")
    if (key in seen) warn("S1", "key \"" key "\" twice (one control per value; first at line " seen[key] ")")
    seen[key] = FNR
    pid = page; sub(/:.*/, "", pid)
    if (page != "-" && page !~ /^[a-z][a-z0-9_]*:[0-9]+$/) warn("L4", "page \"" page "\" is not <page id>:<order>")
    else if (page != "-" && !(pid in stdpage)) info("L4", "page \"" pid "\" is not a standard page (display audio controls system game debug)")
    split(ap, apw, ","); if (apw[1] !~ /^(live|restart)$/) warn("L5", "apply \"" ap "\" does not start with live / restart")
    for (i = 2; i in apw; i++) if (apw[i] !~ /^(legacy|nopersist|bench|setup)$/) warn("L5", "apply flag \"" apw[i] "\"")
    if (ap ~ /(^|,)legacy(,|$)/) info("M1", "\"" key "\" is read from v0.2.1 flat ini files (migration item: drop after one minor release)")
    if (lab != "-") {
        if (length(lab) > 26 || lab ~ /[^ -~]/) warn("L3", "label \"" lab "\" over 26 characters or not printable ASCII")
        if (lab !~ /^[A-Z0-9]/) warn("L3", "label \"" lab "\" does not start with a capital (sentence case)")
        n = split(lab, lw, " "); caps = 0
        for (i = 2; i <= n; i++) if (lw[i] ~ /^[A-Z][a-z]/) caps++
        if (n >= 3 && caps == n - 1) warn("L3", "label \"" lab "\" is Title Case (sentence case: only the first word and names)")
        if (lab ~ /\((applies on|after a) restart\)/) info("L3", "label \"" lab "\" spells the restart class (the gutter mark * says it since r45)")
    }
    if (ty == "bool" && def != "-" && def !~ /^[01]$/) warn("L6", "bool default \"" def "\" (0 or 1)")
    if (ch != "-" && ch != "dynamic") {
        nc = split(ch, ce, ";")
        for (i = 1; i <= nc; i++) {
            split(ce[i], cf, "|")
            if (cf[1] !~ /^[a-z0-9][a-z0-9_.:+%-]*$/ && cf[1] !~ /^[a-z][a-z][a-z]?-[A-Za-z][A-Za-z]$/)
                warn("L7", "choice text \"" cf[1] "\" (ini form: lower_snake words, numbers, 16:9, 75%, en-US)")
            if ((3 in cf) && length(cf[3]) > 16) warn("L7", "choice label \"" cf[3] "\" over 16 characters")
        }
    }
    if (aud == "player" && ph == "-") warn("L11", "player row \"" key "\" has no player_help (the description panel shows the developer text)")
    if (co != "-") { split(co, cw, ";"); n = split(cw[1], cv, ","); hi = 0
        for (i = 1; i <= n; i++) { v = cv[i]; sub(/^[a-z]*:/, "", v); if (v + 0 > hi) hi = v + 0 }
        if (hi > 1 && co !~ /;(.*[ ,])?ev:[A-Za-z0-9_./-]+/) fail("L12", "cost \"" co "\" is above 1 without an evidence tag (;ev:<proposal note>)") }
    if (portword(key) || portword(lab) || portword(pid)) warn("S2", "\"" key "\" names a port (gate on a capability or profile fact)")
    next
}
mode == "list" && /^\[/ { sec = $0; sub(/^\[/, "", sec); sub(/\].*/, "", sec)
    if (!(sec in stdsec)) info("L8", "section [" sec "] is not a standard section (video game audio input system debug net)")
    next }
mode == "list" && /^[a-z0-9_]+ *=/ {
    key = $0; sub(/ *=.*/, "", key)
    rest = $0; sub(/^[^#]*# */, "", rest)
    k = sec "." key
    if (!snake(key)) warn("L1", "key \"" key "\" is not lower_snake (at most 32)")
    if (k in seen) warn("S1", "key \"" k "\" twice (one control per value; first at line " seen[k] ")")
    seen[k] = FNR
    n = split(rest, pf, ";"); split(pf[2], pa, ","); pid = pa[2]; gsub(/ /, "", pid)
    if (pid != "-" && pid != "" && !(pid in stdpage)) info("L4", "\"" k "\" is on page \"" pid "\", not a standard page")
    if (rest ~ /(^|[ ,;])legacy([ ,;]|$)/) info("M1", "\"" k "\" is also read as a flat v0.2.1 key (migration item)")
    if (portword(key) || portword(pid)) warn("S2", "\"" k "\" names a port (gate on a capability or profile fact)")
    next
}
mode == "list" && /^[^#[ ]/ && !/^$/ { warn("L1", "a key that is not lower_snake: " $0) }
END { printf "settings-lint: %d warnings, %d info, %d fail (report-only; a FAIL line exits 1)\n", nw, ni, nf }
' "$@")
printf '%s\n' "$out"
printf '%s\n' "$out" | grep -q '^FAIL ' && exit 1
[ $strict = 1 ] && printf '%s\n' "$out" | grep -q '^WARN ' && exit 1
exit 0
