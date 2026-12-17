#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/stage_a_guard.sh: the stage-A deny-grep (CONTRACTS r58). "Stage A" retires in v0.3.0; until then no NEW file
# may use its names. A hit is a tracked file that names gfxhost_stage_a.h, GfxhostStageA*, GFXHOST_SA_* or
# gfxhost_stage_a_* and is not in the allow list (tools/stage_a_allow.txt: the files that used them on 2026-11-18).
#   tools/stage_a_guard.sh [--error] [<port tree> ...]
# With no tree it checks this library (its tracked code: C / C++, scripts, tables, Makefile; docs and the UI string tables strings/*.tsv (data only; code there is still checked), which mirror settings.tsv descriptions, may name them). A port tree is checked over its C / C++ sources only (git
# ls-files when it is a repo, else find); its allowed files are the port template pair runtime/gfxhost/<px>_host.c
# and <px>_window.c (twin source dirs too) and vendored library copies (nh-*, gfx-host*, nvnh-*, third_party/gfx-host).
# Prints one "stage-a-guard: WARN <tree>: <file>" line per hit and a summary line. Exit 0 (step 0: a warning), unless
# --error or STAGE_A_GUARD=error (step 3, when the header is deleted): then 1 if there is any hit.
set -u
LIB=$(cd "$(dirname "$0")/.." && pwd)
PAT='gfxhost_stage_a\.h|GfxhostStageA|GFXHOST_SA_|gfxhost_stage_a_'
MODE=${STAGE_A_GUARD:-error}
[ "${1:-}" = --error ] && { MODE=error; shift; }
ALLOW=$LIB/tools/stage_a_allow.txt
PORT_ALLOW='(^|/)runtime/gfxhost/[a-z0-9]+_(host|window)\.c$|(^|/)(nh-[^/]*|gfx-host[^/]*|nvnh-[^/]*|third_party/gfx-host)/'
hits=0
files_of() {   # $1 tree, $2 lib|port: the candidate files, tree-relative
    if git -C "$1" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
        if [ "$2" = lib ]; then git -C "$1" ls-files -- '*.c' '*.h' '*.cc' '*.cpp' '*.inc' '*.py' '*.sh' '*.tsv' Makefile | grep -Ev '^strings/[^/]+\.tsv$'
        else git -C "$1" ls-files -- '*.c' '*.h' '*.cc' '*.cpp' '*.inc'; fi
    else ( cd "$1" && find . -type f \( -name '*.c' -o -name '*.h' -o -name '*.cc' -o -name '*.cpp' -o -name '*.inc' \) | sed 's|^\./||' ); fi
}
check() {   # $1 tree, $2 lib|port
    for f in $(files_of "$1" "$2"); do
        [ -f "$1/$f" ] || continue
        grep -qE "$PAT" "$1/$f" 2>/dev/null || continue
        if [ "$2" = lib ]; then grep -v '^#' "$ALLOW" | grep -v '^$' | grep -qxF "$f" && continue
        else printf '%s\n' "$f" | grep -qE "$PORT_ALLOW" && continue; fi
        echo "stage-a-guard: WARN $1: $f (new stage-A use: use the HOST_ABI 25 names, gfxhost.h)"; hits=$((hits + 1))
    done
}
if [ $# = 0 ]; then check "$LIB" lib; else for t in "$@"; do [ -d "$t" ] && check "$t" port || echo "stage-a-guard: no tree $t"; done; fi
echo "stage-a-guard: $hits new stage-A use(s) ($MODE mode)"
[ "$MODE" = error ] && [ $hits -gt 0 ] && exit 1
exit 0
