#!/bin/bash
# tools/ports/release-tag.sh <version> --gate <gate-out.log>... --canary <log>... [--commit <sha>] [--remote origin] [--dry]
# Tags a release (ports-in-monorepo 9.3/9.4, step R2) and pushes main + the tag to the PRIVATE origin, which starts
# .github/workflows/release.yml (a draft release; tools/ports/release-verify.sh checks the draft; the owner publishes).
# Refuses unless (without --dry):
#   - <version> = the VERSION file at the commit (tag v<version>), the commit is main's tip here (default: `git rev-parse main`)
#   - the gate evidence covers that exact commit (9.3): a "GATE <name> <branch> <tip> vs ... overall=PASS" line whose tested tip
#     (field 4, as the gate prints it: 8+ hex digits) is a prefix of the commit, with G0 and G1 PASS, a "G1 PASS <port>-new" and a
#     "G1-arm64 PASS <port>-new" line for EVERY `ship` row of ports/ship.tsv, and pkg=[app:PASS];
#     the canary evidence holds a PASS line naming the commit (a word of 8+ hex digits that is a prefix of it)
#   (12-12: these used to grep for the first 12 hex digits, which no gate line holds: the gate prints --short=8, the canary 10.)
#   - the tag does not exist yet (locally or on the remote), the remote repo is private (GitHub API, GH_TOKEN)
#   - the remote main is an ancestor of the commit (fast-forward only; never a force push)
# --evidence-only: run the commit, VERSION, gate and canary checks above, print OK, and stop (no GH_TOKEN, no tag, no push;
#   tools/ports/release-tag_selftest.sh and a pre-check before the real tag).
# --dry: a test tag (<version> must contain "-dry"): no gate/canary/main checks, the tag goes to the remote alone (main untouched);
#   its draft is deleted with the tag after the check. Pushes use GH_TOKEN through a one-shot credential helper.
# SPDX-License-Identifier: MIT
set -euo pipefail
VER=${1:?usage: release-tag.sh <version> --gate <log>... --canary <log>... [--commit sha] [--remote origin] [--dry]}; shift
GATES=() CANS=() COMMIT= REMOTE=origin DRY=0 EVONLY=0
while [ $# -gt 0 ]; do case "$1" in
  --gate) GATES+=("$2"); shift 2;; --canary) CANS+=("$2"); shift 2;; --commit) COMMIT=$2; shift 2;;
  --remote) REMOTE=$2; shift 2;; --dry) DRY=1; shift;; --evidence-only) EVONLY=1; shift;; *) echo "release-tag: unknown $1" >&2; exit 2;; esac; done
cd "$(dirname "$0")/../.."
die() { echo "release-tag: REFUSED: $*" >&2; exit 1; }
VER=${VER#v}; TAG=v$VER
[ $EVONLY = 1 ] || : "${GH_TOKEN:?release-tag: GH_TOKEN (push + the private check)}"
COMMIT=$(git rev-parse --verify "${COMMIT:-main}^{commit}")
C12=${COMMIT:0:12}
# gate_tip_lines <log>: the PASS GATE lines whose tested tip (field 4) is an 8+ hex prefix of COMMIT
gate_tip_lines() { awk -v c="$COMMIT" '$1 == "GATE" && $4 ~ /^[0-9a-f]+$/ && length($4) >= 8 && index(c, $4) == 1 && / overall=PASS /' "$1"; }
# names_commit: stdin has a PASS line with a word of 8+ hex digits that is a prefix of COMMIT
names_commit() { awk -v c="$COMMIT" '/PASS/ { for (i = 1; i <= NF; i++) if ($i ~ /^[0-9a-f]+$/ && length($i) >= 8 && index(c, $i) == 1) f = 1 } END { exit !f }'; }
[ $DRY = 1 ] && [ $EVONLY = 1 ] && die "--dry and --evidence-only do not mix"
if [ $DRY = 1 ]; then
  case $VER in *-dry*) ;; *) die "--dry needs a version with -dry (e.g. $(git show "$COMMIT:VERSION")-dry.1)";; esac
else
  [ "$(git show "$COMMIT:VERSION" | tr -d '[:space:]')" = "$VER" ] || die "VERSION at $C12 is $(git show "$COMMIT:VERSION"), not $VER"
  [ "$COMMIT" = "$(git rev-parse main)" ] || die "$C12 is not main's tip ($(git rev-parse --short=12 main))"
  [ ${#GATES[@]} -gt 0 ] && [ ${#CANS[@]} -gt 0 ] || die "gate and canary evidence are required (--gate, --canary)"
  mapfile -t SHIP < <(git show "$COMMIT:ports/ship.tsv" | awk -F'\t' '!/^#/ && $1 != "code" && $2 == "ship" {print $1}')
  [ ${#SHIP[@]} -gt 0 ] || die "ports/ship.tsv at $C12 ships no port"
  ok=0; miss=
  for g in "${GATES[@]}"; do [ -r "$g" ] || die "cannot read $g"
    gl=$(gate_tip_lines "$g" | tail -1) || true
    [ -n "$gl" ] || continue
    case "$gl" in *tiers=*G0*G1*) ;; *) continue;; esac
    case "$gl" in *pkg=*app:PASS*) ;; *) continue;; esac
    m=; for p in "${SHIP[@]}"; do
      grep -aq "^\[gate\] G1 PASS $p-new " "$g" || m="$m $p:G1-x86"; grep -aq "^\[gate\] G1-arm64 PASS $p-new " "$g" || m="$m $p:G1-arm64"; done
    [ -z "$m" ] && { ok=1; echo "release-tag: gate evidence $g: $gl"; break; }; miss="$miss [$g:$m]"
  done
  [ $ok = 1 ] || die "no gate log with a PASS GATE line for $C12 covering G0, G1 x86 + arm64 of every shipped port (${SHIP[*]}) and the app PKG leg$miss"
  ok=0; for c in "${CANS[@]}"; do [ -r "$c" ] || die "cannot read $c"
    names_commit < "$c" && { ok=1; echo "release-tag: canary evidence $c"; break; }; done
  [ $ok = 1 ] || die "no canary PASS line naming $C12"
fi
[ $EVONLY = 0 ] || { echo "release-tag: evidence OK for $TAG = $C12 (--evidence-only: no tag, no push)"; exit 0; }
git rev-parse -q --verify "refs/tags/$TAG" > /dev/null && die "tag $TAG exists here"
URL=$(git remote get-url "$REMOTE"); SLUG=$(sed -E 's#^(https://github.com/|git@github.com:)##; s#\.git$##' <<< "$URL")
priv=$(curl -fsSL -H "Authorization: Bearer $GH_TOKEN" "https://api.github.com/repos/$SLUG" | jq -r .private)
[ "$priv" = true ] || die "$SLUG is not private (private=$priv)"
cred=(-c credential.helper= -c "credential.helper=!f(){ echo username=x-access-token; echo password=\$GH_TOKEN; }; f")
git "${cred[@]}" ls-remote --exit-code --tags "$REMOTE" "refs/tags/$TAG" > /dev/null 2>&1 && die "tag $TAG exists on $REMOTE"
refs=("refs/tags/$TAG:refs/tags/$TAG")
if [ $DRY = 0 ]; then
  rm_main=$(git "${cred[@]}" ls-remote "$REMOTE" refs/heads/main | cut -f1)
  [ -z "$rm_main" ] || { git cat-file -e "$rm_main^{commit}" 2>/dev/null && git merge-base --is-ancestor "$rm_main" "$COMMIT"; } \
    || die "$REMOTE main ${rm_main:0:12} is not an ancestor of $C12 (fast-forward only; reconcile the remote first)"
  refs=("$COMMIT:refs/heads/main" "${refs[@]}")
fi
git tag "$TAG" "$COMMIT"
git "${cred[@]}" push "$REMOTE" "${refs[@]}" || { git tag -d "$TAG" > /dev/null; die "push failed (local tag removed)"; }
echo "release-tag: $TAG = $C12 pushed to $SLUG$([ $DRY = 1 ] && echo ' (dry: tag only)' || echo ' with main'); release.yml builds the draft"
