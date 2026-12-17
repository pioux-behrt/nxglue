#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/vk_include_guard.sh: which library files see the Vulkan headers (backend design stage 2, step M3 "guard
# internal", research/nvn-backend-design-20261127.md section 5). A file SEES Vulkan when it includes a Vulkan header
# (<vulkan/...>, gfxhost_vulkan.h, vk_mem_alloc.h, volk.h, imgui_impl_vulkan.h) or one of our headers that does, at any
# depth (the quoted / angle includes of src/, include/, util/, port/ and examples/, resolved like the compiler does:
# the including file's folder, then include/, src/nvn/, src/; every #include counts, #if or not).
#   Backend files may: any path with a vulkan/ folder (src/nvn/vulkan/, later src/api/vulkan/) and include/gfxhost_vulkan.h
#   (the public Vulkan header, kept for good). Every other file that sees Vulkan must be in tools/vk_include_allow.txt.
#   tools/vk_include_guard.sh [--list]
# Fails (exit 1) on:
#   NEW    a file that sees Vulkan and is not allowed (move the Vulkan part into a vulkan/ file, or behind be.h);
#   STALE  a listed file that no longer sees Vulkan, or no longer exists (take it off the list: the list only shrinks);
#   GROWN  a list entry that the list at $VK_GUARD_BASE (default main, when this is a git checkout that has it) did not
#          have. A renamed file may carry its old name: "<new path>  # renamed from <old path>" (old path on the base list).
#          VK_GUARD_BASE= (empty) skips this step.
# --list prints every file that sees Vulkan (one per line, "backend" or "listed" before it) and exits 0.
# Plain sh + awk + find, no build: it runs in the gate's PRE step (make precheck) in well under a second.
set -u
LIB=$(cd "$(dirname "$0")/.." && pwd)
ALLOW=tools/vk_include_allow.txt
BASE=${VK_GUARD_BASE-main}
cd "$LIB" || exit 2
LIST=0; [ "${1:-}" = --list ] && LIST=1
tmp=$(mktemp -d) || exit 2; trap 'rm -rf "$tmp"' EXIT
dirs=; for d in src include util port examples; do [ -d "$d" ] && dirs="$dirs $d"; done
find $dirs -type f \( -name '*.c' -o -name '*.h' -o -name '*.cc' -o -name '*.cpp' -o -name '*.hpp' -o -name '*.inc' \
    -o -name '*.m' -o -name '*.mm' \) | sed 's|^\./||' | sort > "$tmp/files"
# (file:line:text of every #include)
xargs grep -HE '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]' < "$tmp/files" > "$tmp/incs" 2>/dev/null
awk -v FILES="$tmp/files" '
function norm(p,   n, a, i, out, k) {   # a/b/../c -> a/c, ./ dropped
    n = split(p, a, "/"); k = 0
    for (i = 1; i <= n; i++) { if (a[i] == "." || a[i] == "") continue; if (a[i] == ".." && k > 0 && st[k] != "..") { k--; continue } st[++k] = a[i] }
    out = ""; for (i = 1; i <= k; i++) out = out (i > 1 ? "/" : "") st[i]; return out }
function dirof(f) { if (f ~ /\//) { sub(/\/[^\/]*$/, "", f); return f } return "." }
BEGIN { while ((getline l < FILES) > 0) have[l] = 1 }
{   i = index($0, ":"); f = substr($0, 1, i - 1); t = substr($0, i + 1)
    if (!match(t, /[<"][^>"]+[>"]/)) next
    q = substr(t, RSTART, 1); name = substr(t, RSTART + 1, RLENGTH - 2); r = ""
    if (q == "\"") { c = norm(dirof(f) "/" name); if (c in have) r = c }
    if (r == "") { c = norm("include/" name); if (c in have) r = c }
    if (r == "") { c = norm("src/nvn/" name); if (c in have) r = c }
    if (r == "") { c = norm("src/" name); if (c in have) r = c }
    if (r != "") { ne++; ef[ne] = f; et[ne] = r }
    else if (name ~ /^vulkan\// || name ~ /(^|\/)(gfxhost_vulkan|vk_mem_alloc|volk|imgui_impl_vulkan)\.h$/) sees[f] = 1 }
END {
    do { ch = 0; for (e = 1; e <= ne; e++) if ((et[e] in sees) && !(ef[e] in sees)) { sees[ef[e]] = 1; ch = 1 } } while (ch)
    for (f in sees) print f }' "$tmp/incs" | sort > "$tmp/sees"
backend() { grep -E '(^|/)vulkan/|^include/gfxhost_vulkan\.h$'; }
entries() { grep -v '^[[:space:]]*#' "$1" | grep -v '^[[:space:]]*$' | sed 's/[[:space:]]*#.*$//; s/[[:space:]]*$//' | sort -u; }
backend < "$tmp/sees" > "$tmp/be"
grep -vE '(^|/)vulkan/|^include/gfxhost_vulkan\.h$' "$tmp/sees" > "$tmp/neutral"
[ -f "$ALLOW" ] || { echo "vk-include-guard: FAIL no $ALLOW"; exit 1; }
entries "$ALLOW" > "$tmp/allow"
if [ $LIST = 1 ]; then sed 's/^/backend /' "$tmp/be"; sed 's/^/listed  /' "$tmp/neutral"; exit 0; fi
fails=0
for f in $(comm -23 "$tmp/neutral" "$tmp/allow"); do
    echo "vk-include-guard: FAIL NEW $f sees the Vulkan headers ($(grep -F "$f:" "$tmp/incs" | head -3 | sed 's/^[^:]*://; s/^[[:space:]]*//' | tr '\n' ' '| sed 's/ *$//')): keep Vulkan in vulkan/ files or behind be.h"
    fails=$((fails + 1)); done
for f in $(comm -13 "$tmp/neutral" "$tmp/allow"); do
    echo "vk-include-guard: FAIL STALE $f is on $ALLOW but no longer sees Vulkan (or is gone): take it off the list"
    fails=$((fails + 1)); done
grown=0
if [ -n "$BASE" ] && git rev-parse --is-inside-work-tree > /dev/null 2>&1 && git rev-parse -q --verify "$BASE^{commit}" > /dev/null 2>&1; then
    px=$(git rev-parse --show-prefix)
    if git cat-file -e "$BASE:$px$ALLOW" 2> /dev/null; then
        git show "$BASE:$px$ALLOW" > "$tmp/base.txt"; entries "$tmp/base.txt" > "$tmp/base"
        for f in $(comm -23 "$tmp/allow" "$tmp/base"); do
            old=$(grep -E "^[[:space:]]*$f[[:space:]]+#[[:space:]]*renamed from[[:space:]]+" "$ALLOW" | sed 's/.*renamed from[[:space:]]*//; s/[[:space:]]*$//' | head -1)
            if [ -n "$old" ] && grep -qxF "$old" "$tmp/base" && ! grep -qxF "$old" "$tmp/allow"; then continue; fi
            echo "vk-include-guard: FAIL GROWN $f is on $ALLOW but not on the list at $BASE (the list only shrinks)"
            fails=$((fails + 1)); grown=$((grown + 1)); done
        bn=" base=$BASE:$(wc -l < "$tmp/base" | tr -d ' ')"
    else bn=" base=$BASE:no-list"; fi
else bn=" base=skipped"; fi
echo "vk-include-guard: $(wc -l < "$tmp/sees" | tr -d ' ') file(s) see Vulkan: $(wc -l < "$tmp/be" | tr -d ' ') backend, $(wc -l < "$tmp/neutral" | tr -d ' ') listed (allow list $(wc -l < "$tmp/allow" | tr -d ' ')$bn); $fails failure(s)"
[ $fails = 0 ]
