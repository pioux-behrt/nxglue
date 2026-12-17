#!/bin/sh
# tools/build_id.sh [--check-tag vX.Y.Z]: the build's version string, from the GFXHOST_LIB_VERSION_* macros of
# include/gfxhost_next.h and, when there is one, the git history:
#   X.Y.Z                     built at the tag vX.Y.Z, nothing changed
#   X.Y.Z-dev.N+gHASH         N commits after the newest v* tag (or "X.Y.Z-dev+gHASH" before any tag)
#   ...+gHASH.dirty           with uncommitted changes
#   X.Y.Z+gHASH               a `git archive` / GitHub tarball (tools/archive-rev, stamped by export-subst)
#   $GFXHOST_BUILD_ID_IN      no git here, and the caller computed the string where git was (a build copied out
#                             without its git metadata, e.g. a git worktree rsynced to another build container:
#                             its .git file points outside the copy). Taken only when it starts with X.Y.Z.
#   X.Y.Z+unknown             none of these
# --check-tag vX.Y.Z: exit 1 unless the macros say X.Y.Z, HEAD is that tag and the tree is clean (make release-check).
cd "$(dirname "$0")/.." || exit 1
v=$(sed -n 's/^#define GFXHOST_LIB_VERSION_\(MAJOR\|MINOR\|PATCH\) *\([0-9]*\).*/\2/p' include/gfxhost_next.h | paste -sd. -)
[ -n "$v" ] || { echo "build_id.sh: no GFXHOST_LIB_VERSION_* in include/gfxhost_next.h" >&2; exit 1; }
if [ "${1:-}" = "--check-tag" ]; then
    t=${2:?tag}
    [ "$t" = "v$v" ] || { echo "release-check: tag $t, but include/gfxhost_next.h says $v" >&2; exit 1; }
    [ "$(git describe --tags --exact-match HEAD 2>/dev/null)" = "$t" ] || { echo "release-check: HEAD is not tagged $t" >&2; exit 1; }
    git diff --quiet HEAD 2>/dev/null || { echo "release-check: uncommitted changes" >&2; exit 1; }
    echo "release-check: $t ok"; exit 0
fi
if git rev-parse --git-dir >/dev/null 2>&1; then
    h=$(git rev-parse --short=12 HEAD)
    d=""; git diff --quiet HEAD 2>/dev/null || d=".dirty"
    tag=$(git describe --tags --abbrev=0 --match 'v[0-9]*' 2>/dev/null)
    if [ -n "$tag" ]; then
        n=$(git rev-list --count "$tag"..HEAD)
        if [ "$n" = 0 ] && [ "$tag" = "v$v" ] && [ -z "$d" ]; then echo "$v"; else echo "$v-dev.$n+g$h$d"; fi
    else
        echo "$v-dev+g$h$d"
    fi
else
    case "${GFXHOST_BUILD_ID_IN:-}" in
        *[!0-9A-Za-z.+-]*) echo "build_id.sh: GFXHOST_BUILD_ID_IN has characters outside [0-9A-Za-z.+-]: ignored" >&2;;
        "$v"|"$v"[-+]*) echo "$GFXHOST_BUILD_ID_IN"; exit 0;;
        "") ;;
        *) echo "build_id.sh: GFXHOST_BUILD_ID_IN=$GFXHOST_BUILD_ID_IN does not match $v: ignored" >&2;;
    esac
    r=$(sed -n 's/^rev \([0-9a-f]\{7,\}\)$/\1/p' tools/archive-rev 2>/dev/null)
    if [ -n "$r" ]; then echo "$v+g$r"; else echo "$v+unknown"; fi
fi
