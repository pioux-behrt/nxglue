#!/bin/sh
# Refuse game data and LAS-Recomp-specific files in the repository.
# (.nvcap: frame captures hold game memory, docs/CAPTURE.md "Data")
#   tools/pathcheck.sh              check the staged files (use as .git/hooks/pre-commit)
#   tools/pathcheck.sh --history    check every path in every commit of every ref (CI)
# Exit status 1 and a list of offending paths if anything matches.
set -eu
PATTERN='^profiles/|game_addresses|shader_variants|\.(bnsh|bfsha|sharcb|nso|nca|nsp|xci|sarc|szs|bfres|bntx|zs|ptcl|arc|npdm|zip|bflyt|nvcap)$'
SPV_OUTSIDE_TESTS='^[^t].*\.spv$|^t[^e].*\.spv$'
MAX_BYTES=1048576
BIG_OK='^third_party/'   # vendored code may be large (SMAA's AreaTex.h is 1.4 MB)

if [ "${1:-}" = "--history" ]; then
    paths=$(git log --all --pretty=format: --name-only | sort -u | sed '/^$/d')
    big=$(git rev-list --objects --all | git cat-file --batch-check='%(objecttype) %(objectsize) %(rest)' |
          awk -v m=$MAX_BYTES '$1=="blob" && $2>m {print $3}')
else
    paths=$(git diff --cached --name-only --diff-filter=ACR)
    big=$(for p in $paths; do [ -f "$p" ] && [ "$(wc -c < "$p")" -gt $MAX_BYTES ] && echo "$p"; done || true)
fi

big=$(printf '%s\n' "$big" | grep -vE "$BIG_OK" || true)
bad=$(printf '%s\n' "$paths" | grep -E "$PATTERN|$SPV_OUTSIDE_TESTS" || true)
if [ -n "$bad$big" ]; then
    echo "pathcheck: refused (game data or LAS-Recomp-specific files):" >&2
    printf '%s\n' $bad $big | sed '/^$/d; s/^/  /' >&2
    exit 1
fi
echo "pathcheck: ok"
