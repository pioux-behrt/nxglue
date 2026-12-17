#!/bin/bash
# SPDX-License-Identifier: MIT
# tools/publish.sh [--ref REF] [--out DIR] [--ops DIR] [--push URL [--force]] [--msg TEXT]
# The app publish export (owner 12-14 "the conversion to a single binary means we include all the port profiles"). Exports REF
# (default main) of this repo: everything the one nxglue executable is built from, ports/ included. Leaves out only internal
# machinery and anything game-derived, checks the result and, only when every check passes, optionally pushes it. No Python in
# the tool (deny_check.py is the existing `make check` rule, a dev check, not shipped).
#   export   git archive of REF (no history): fresh one-commit history in DIR (default work dir under $TMPDIR/publish.<pid>)
#   drop     .github/ entirely (the monorepo's own internal workflows) and each row of tools/publish-exclude.txt (path glob +
#            reason: lab and gate machinery)
#   ci       the public CI (owner 12-15): tools/ci/github/workflows/*.yml of REF move to .github/workflows/ of the export (the
#            only copy there; the monorepo keeps the source)
#   checks   all on the export, any hit fails (exit 1, nothing pushed):
#            1 release-gpl-check.sh (ops: no Unicorn / GPL text that is not allowed)
#            2 deny_check.py over the export (game file types, dumps, keys, tokens, home paths, deny words, big files), with the
#              ops deny overlay (required)
#            3 lab paths: the lab storage root, <host>.lan names and the lab subnet, in any path or file content
#            4 private info: every regex of the ops file checks/publish-private.txt (owner name, accounts), required
#            5 game-derived: no saves (*.sav, save/ saves/ folders), no exefs/romfs; every hand-written name list
#              (ports/*/runtime/hle_*.txt, any ports file named *symbol* / *names*) is listed with its entries and how it was made
#              (git log of REF); a list over 200 entries or any file with over 100 mangled-name lines looks extracted: FAIL
#              (an owner call, CLAUDE.md: never commit bulk name tables)
#            6 public workflows only: .github/ holds exactly .github/workflows/<f> for each tools/ci/github/workflows/<f>.yml
#              of REF, byte-identical, and nothing else; no blob of REF's internal .github/ is anywhere in the export; no
#              tools/ci/github/ left. Each workflow pins every `uses:` by a 40-hex commit SHA, has a top-level `permissions:`
#              block and no pull_request_target; only release.yml may name a secret (GAMEDATA_PKG_DEPLOY_KEY, the plug-in's
#              read-only deploy key) or ask for contents: write
#   push     --push URL: git push URL HEAD:main of the export commit (fresh history, not mono history); --force replaces the
#            remote main (a re-export). Without --push the export stays in DIR and nothing leaves the machine.
# --ops DIR: the nxglue-ops checkout holding checks/ (default $NXGLUE_OPS, else ~/nxglue-ops).
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
ref=main; out=; ops=${NXGLUE_OPS:-$HOME/nxglue-ops}; push=; force=; msg=
while [ $# -gt 0 ]; do case $1 in
  --ref) ref=$2; shift 2;; --out) out=$2; shift 2;; --ops) ops=$2; shift 2;; --push) push=$2; shift 2;; --force) force=1; shift;;
  --msg) msg=$2; shift 2;;
  -h|--help) sed -n "2,/^set -u/p" "$0" | sed "\$d"; exit 0;; *) echo "usage: publish.sh [--ref REF] [--out DIR] [--ops DIR] [--push URL [--force]] [--msg TEXT]" >&2; exit 2;; esac; done
[ -x "$ops/checks/release-gpl-check.sh" ] || { echo "FAIL publish: $ops/checks/release-gpl-check.sh missing"; exit 2; }
[ -f "$ops/checks/publish-private.txt" ] || { echo "FAIL publish: $ops/checks/publish-private.txt missing (private-info patterns)"; exit 2; }
[ -d "$ops/checks/deny-overlay" ] || { echo "FAIL publish: $ops/checks/deny-overlay missing"; exit 2; }
git -C "$here" rev-parse -q --verify "$ref^{commit}" >/dev/null || { echo "FAIL publish: no ref $ref"; exit 2; }
sha=$(git -C "$here" rev-parse "$ref")
[ -n "$out" ] || out=${TMPDIR:-/tmp}/publish.$$
[ ! -e "$out" ] || [ -z "$(ls -A "$out" 2>/dev/null)" ] || { echo "FAIL publish: $out is not empty"; exit 2; }
mkdir -p "$out" && out=$(cd "$out" && pwd)
side=$(mktemp -d "${TMPDIR:-/tmp}/publish-side.XXXXXX"); trap 'rm -rf "$side"' EXIT

# ---- export
git -C "$here" archive "$ref" | tar -x -C "$out" || { echo "FAIL publish: archive"; exit 1; }
rm -rf "$out/.github"; echo "drop .github/ (the monorepo's internal workflows)"
if [ -d "$out/tools/ci/github/workflows" ]; then
  mkdir -p "$out/.github/workflows"
  for f in "$out"/tools/ci/github/workflows/*.yml; do [ -f "$f" ] && mv "$f" "$out/.github/workflows/"; done
  rm -rf "$out/tools/ci/github"; echo "ci: tools/ci/github/workflows/ -> .github/workflows/ ($(ls "$out/.github/workflows" | tr '\n' ' '))"
fi
git -C "$here" show "$ref:tools/publish-exclude.txt" > "$side/exclude" 2>/dev/null || { echo "FAIL publish: no tools/publish-exclude.txt in $ref"; exit 1; }
while read -r g why; do case $g in ""|"#"*) continue;; esac
  n=0; for p in $out/$g; do [ -e "$p" ] || continue; rm -rf "$p"; n=$((n+1)); done
  echo "drop $g ($n paths): $why"
done < "$side/exclude"
echo "INFO publish: export of $ref ($sha) in $out"

# ---- one fresh commit
git -C "$out" init -q -b main || exit 1
git -C "$out" add -A
git -C "$out" -c user.name=pioux-behrt -c user.email=noreply@users.noreply.github.com commit -q -m "${msg:-nxglue: export of main $sha (fresh history)}" || exit 1

# ---- checks
fails=0
run() { local name=$1; shift; local o; o=$("$@" 2>&1); local r=$?; echo "$o" | sed "s/^/  [$name] /" | head -80
  if [ $r -ne 0 ]; then echo "FAIL $name"; fails=$((fails+1)); else echo "PASS $name"; fi; }
run release-gpl-check "$ops/checks/release-gpl-check.sh" "$out"
if command -v python3 >/dev/null; then run deny-check env NXGLUE_DENY_OVERLAY="$ops/checks/deny-overlay" python3 "$here/tools/deny_check.py" --root "$out"
else echo "FAIL deny-check: python3 missing"; fails=$((fails+1)); fi
grephits() { # <label> <ERE> [-i]: paths and contents of tracked files
  local l=$1 re=$2 ci=${3:-}
  { git -C "$out" ls-files | grep -E $ci -e "$re" | sed "s/^/path /"
    git -C "$out" grep -n -I -E $ci -e "$re" | cut -c1-200 | sed "s/^/content /"; } | sed "s/^/$l /" ; }
labpaths() { grephits lab '/s[r]v/|\b[A-Za-z0-9-]+\.l[a]n\b|\b192\.168\.' > "$side/lab"; cat "$side/lab"; [ ! -s "$side/lab" ]; }
run lab-paths labpaths
private() { : > "$side/priv"; while IFS= read -r re; do case $re in ""|"#"*) continue;; esac
    grephits private "$re" -i >> "$side/priv"; done < "$ops/checks/publish-private.txt"
  sed 's/^private \(path\|content\) \([^:]*\).*/private \1 \2 (pattern hit)/' "$side/priv"; [ ! -s "$side/priv" ]; }
run private-info private
gamederived() { local bad=0 f n e c first
  git -C "$out" ls-files | grep -E -i '\.sav$|(^|/)saves?/|(^|/)(exefs|romfs)/|(^|/)dumps?/' | sed 's/^/game-derived path /' > "$side/gd"
  [ -s "$side/gd" ] && { cat "$side/gd"; bad=1; }
  while IFS= read -r f; do   # hand-written name lists: entries and how they were made
    n=$(wc -l < "$out/$f"); e=$(grep -cv '^[[:space:]]*\(#\|$\)' "$out/$f")
    c=$(git -C "$here" log --format=%h "$ref" -- "$f" | wc -l)
    first=$(git -C "$here" log --reverse --format='%h %ad %an: %s' --date=short "$ref" -- "$f" | head -1 | cut -c1-120)
    echo "name-list $f lines=$n entries=$e commits=$c first=[$first]"
    [ "$e" -le 200 ] || { echo "name-list $f: $e entries, looks extracted (owner call)"; bad=1; }
  done < <(git -C "$out" ls-files 'ports/' | grep -E '^ports/[^/]+/runtime/hle_[^/]*\.txt$|^ports/.*(symbol|names)[^/]*$')
  while IFS=: read -r f k; do [ "$k" -le 100 ] || { echo "mangled-names $f: $k lines, looks extracted (owner call)"; bad=1; }
  done < <(git -C "$out" grep -c -I -E '_Z[NZ]?[0-9]+[A-Za-z_]' || true)
  return $bad; }
run game-derived gamederived
pubwf() { local bad=0 f b want have
  want=$(git -C "$here" ls-tree --name-only "$ref" tools/ci/github/workflows/ | grep '\.yml$' | sed 's|.*/|.github/workflows/|' | sort)
  have=$(cd "$out" && { [ ! -e .github ] || find .github \( -type f -o -type l \); } | sort)
  [ ! -e "$out/tools/ci/github" ] || { echo "tools/ci/github/ left in the export"; bad=1; }
  [ "$want" = "$have" ] || { echo "files under .github/: want [$(echo $want)] have [$(echo $have)]"; bad=1; }
  for f in $have; do b=${f##*/}; [ -f "$out/$f" ] || continue
    git -C "$here" show "$ref:tools/ci/github/workflows/$b" 2>/dev/null | cmp -s - "$out/$f" || { echo "$f differs from $ref:tools/ci/github/workflows/$b"; bad=1; }
    grep -nE '^[[:space:]]*(-[[:space:]]+)?uses:' "$out/$f" | grep -vE 'uses:[[:space:]]*([^@[:space:]]+@[0-9a-f]{40}|\./)([[:space:]]|$)' \
      | sed "s|^|$f: action not pinned by a commit SHA: |" | grep . && bad=1
    grep -qE '^permissions:' "$out/$f" || { echo "$f: no top-level permissions block"; bad=1; }
    grep -n 'pull_request_target' "$out/$f" | sed "s|^|$f: pull_request_target: |" | grep . && bad=1
    if [ "$b" = release.yml ]; then
      grep -noE 'secrets\.[A-Za-z0-9_]+' "$out/$f" | grep -v ':secrets\.GAMEDATA_PKG_DEPLOY_KEY$' | sed "s|^|$f: secret: |" | grep . && bad=1
    else
      grep -nE 'secrets\.|contents:[[:space:]]*write' "$out/$f" | sed "s|^|$f: secret or write permission: |" | grep . && bad=1
    fi
    echo "workflow $f: checked"
  done
  # no blob of REF's internal .github/ in the export under any name (a byte-identical public workflow excepted)
  git -C "$here" ls-tree -r "$ref" tools/ci/github/ | awk '{print $3}' > "$side/pubblobs"; echo none >> "$side/pubblobs"
  git -C "$out" ls-files -s > "$side/outblobs"
  while read -r m; do
    awk -v h="$m" '$2 == h {print "internal workflow blob " h " in the export: " $4}' "$side/outblobs" | grep . && bad=1
  done < <(git -C "$here" ls-tree -r "$ref" .github/ | awk '{print $3}' | grep -vxF -f "$side/pubblobs")
  return $bad; }
run public-workflows pubwf
if [ $fails -ne 0 ]; then echo "FAIL publish: $fails check(s) failed; nothing pushed; export left in $out"; exit 1; fi
echo "PASS publish: all checks passed ($out, commit $(git -C "$out" rev-parse --short HEAD), $(git -C "$out" ls-files | wc -l) files)"
if [ -n "$push" ]; then git -C "$out" push ${force:+--force} "$push" HEAD:main || { echo "FAIL publish: push"; exit 1; }; echo "PUSHED $push main $(git -C "$out" rev-parse HEAD)"; fi
