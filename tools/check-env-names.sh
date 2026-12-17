#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/check-env-names.sh [--names-from <library tree>] [<tree>]: one env prefix (S2L F1, owner lib-api-env-prefix; no bridges, owner 12-07).
# Seconds, no build. Exit 1 on any hit.
#  1. Every player / launcher setting is NXGLUE_<X> and has no other spelling: for each NXGLUE_<X> row of the module
#     settings tables (gfx-host, sys-host, input-host, audio-host) and each name of tools/env-launcher.tsv, no tracked
#     file (CHANGELOG history lines excepted) spells <M>_<X> or <M>_VK_<X> with M a module prefix, a port's env prefix
#     (ports/*/nxglue.profile [port] prefix, env_prefix in ports/ and core/) or a doc placeholder (<P>, <PREFIX>, ...).
#  2. A menu row (audience player or advanced) of a module table is NXGLUE_<X>, with no exception (S2L F1c folded the
#     last module-named rows).
#  3. Every developer setting (S2L F1b) is its NXGLUE_DEBUG_<FAMILY> list entry alone: the keys of the module tables and
#     shared/debug/ids.tsv give the spellings that must be gone (<M>_<ID>, <M>_NO_<ID>, "<ID>", a tool's bare <ID>).
#  --names-from: check another tree (the ops repo: its ops-check row) against this library tree's names: rule 1 with
#     any upper-case prefix (old port names too), except the tree's own variables listed in OWN below; no rule 2.
# The tree's own lists name the new spellings only: no old name is written down anywhere.
OWN="BENCH|GAMERUN|FAKE|BUILDSLOT|GATE|GUESTLIFTER|ALONE|RULES"   # (ops variables whose names end like a setting: BENCH_SAVE_DIR, GAMERUN_GPU, FAKE_GAME_LIB, ALONE_STRICT, RULES_REMOVE_INPUT)
lib=; [ "${1:-}" = --names-from ] && { lib=$(cd "$2" && pwd) || exit 2; shift 2; }
tree=${1:-.}
cd "$tree" || { echo "FAIL env-names: no tree $tree"; exit 2; }
git rev-parse --show-toplevel >/dev/null 2>&1 || { echo "FAIL env-names: $tree is not a git tree"; exit 2; }
L0=${lib:-.}
G=modules/gfx-host/src/settings/settings.tsv S=modules/sys-host/src/settings/settings.tsv
I=modules/input-host/src/settings/settings.tsv A=modules/audio-host/src/settings/settings.tsv L=tools/env-launcher.tsv
G=$L0/$G S=$L0/$S I=$L0/$I A=$L0/$A L=$L0/$L
for f in $G $S $I $A $L; do [ -f "$f" ] || { echo "FAIL env-names: $f missing"; exit 2; }; done
# the env name of each row of the module tables (the one settings format, sys-host docs/SETTINGS-FORMAT.md: column 2,
# "-" = the name in column 1; a state row has none); envs "<tables>" [menu]: menu = the player / advanced rows only
envs() { m=; [ "${2:-}" = menu ] && m=1; grep -hv '^#' $1 | awk -F'\t' -v m="$m" 'NF == 17 && $8 != "state" && (!m || $8 == "player" || $8 == "advanced") { print ($2 == "-" ? $1 : $2) }'; }
names=$( { envs "$G $S $I $A"; grep -v '^#' $L | cut -f1; } | grep '^NXGLUE_[A-Z0-9_]*$' | sort -u)
[ -n "$names" ] || { echo "FAIL env-names: no NXGLUE_ names found"; exit 2; }
sfx=$(printf '%s\n' $names | sed 's/^NXGLUE_//' | paste -sd'|' -)
ports=$( { for p in $L0/ports/*/nxglue.profile; do [ -f "$p" ] && awk -F' *= *' '/^\[port\]/{s=1;next} /^\[/{s=0} s&&$1=="prefix"{print $2}' "$p"; done
           git -C $L0 grep -hoE 'env_prefix *= *"[A-Z0-9_]+"' -- ports core 2>/dev/null | sed -E 's/.*"([A-Z0-9_]+)"/\1/'; } | sort -u | paste -sd'|' -)
mods="GFXHOST|SYSHOST|INPUTHOST|AUDIOHOST"   # (a module name has no VK_ form: GFXHOST_VK_<X> is another knob)
pre="<P>|<PREFIX>|<prefix>|<settings_prefix>|<env_prefix>|<pfx>|MYPORT|MYAPP${ports:+|$ports}"
n=0
[ -n "$lib" ] && pre="$pre|[A-Z][A-Z0-9]*|\\\$\\{?[A-Za-z0-9_]+\\}?"   # (another tree: any prefix, a shell variable too)
hits=$(git grep -naE "(^|[^A-Za-z0-9_<])(($mods)_|($pre)_(VK_)?)($sfx)([^A-Za-z0-9_]|\$)" -- . ':!*CHANGELOG*.md' 2>/dev/null |
       sed -E ":a;s/(^|[^A-Za-z0-9_])NXGLUE_($sfx)([^A-Za-z0-9_]|\$)/\1\3/;ta" | sed -E ":b;s/(^|[^A-Za-z0-9_])($OWN)(_[A-Z0-9_]*)?([^A-Za-z0-9_]|\$)/\1\4/;tb" | grep -E "(^|[^A-Za-z0-9_<])(($mods)_|($pre)_(VK_)?)($sfx)([^A-Za-z0-9_]|\$)" | cut -c1-160)
if [ -n "$hits" ]; then
    n=$((n + $(printf '%s\n' "$hits" | grep -c .)))
    printf '%s\n' "$hits" | head -30 | sed 's/^/  /'
    echo "  ^ a player or launcher setting under another spelling: the only name is NXGLUE_<X> (one env prefix, no alias)"
fi
# 3. developer settings (S2L F1b, owner devfamily): each NXGLUE_DEBUG_<FAMILY>:<id> key of the module tables and of
#    shared/debug/ids.tsv is written only as its list entry: no tracked file spells <M>_<ID> (ID: the id in upper case,
#    '.' as '_'; M: a module prefix, SYSHOST_MOVIE, a port prefix or a placeholder; a FEATURE id also <M>_NO_<ID>),
#    a "<ID>" string for an ids.tsv entry (the old suffix lookups), or the bare <ID> for a tool entry (reader tool:...).
D=$L0/shared/debug/ids.tsv
[ -f "$D" ] || { echo "FAIL env-names: $D missing"; exit 2; }
keys=$( { envs "$G $S $I $A"; grep -v '^#' $D | cut -f1; } | grep -E '^NXGLUE_DEBUG_[A-Z]+:[a-z][a-z0-9_.]*$' | sort -u)
[ -n "$keys" ] || { echo "FAIL env-names: no NXGLUE_DEBUG_ keys found"; exit 2; }
up() { sed 's/^[^:]*://' | tr 'a-z.' 'A-Z_' | sort -u | paste -sd'|' -; }
ids=$(printf '%s\n' $keys | up)
fids=$(printf '%s\n' $keys | grep '^NXGLUE_DEBUG_FEATURE:' | up)
lids=$(grep -v '^#' $D | cut -f1 | up)
tids=$(grep -v '^#' $D | awk -F'\t' '$2 ~ /^tool:/ { print $1 }' | up)
dm="GFXHOST|SYSHOST|INPUTHOST|AUDIOHOST|SYSHOST_MOVIE"
dhits=$( { git grep -naE "(^|[^A-Za-z0-9_<])(($dm|$pre)_)($ids)([^A-Za-z0-9_]|\$)" -- . ':!*CHANGELOG*.md'
           git grep -naE "(^|[^A-Za-z0-9_<])(($dm|$pre)_)NO_($fids)([^A-Za-z0-9_]|\$)" -- . ':!*CHANGELOG*.md'
           [ -n "$lib" ] || git grep -naE "\"($lids)\"" -- '*.c' '*.h' '*.cpp'
           git grep -naE "(^|[^A-Za-z0-9_])($tids)([^A-Za-z0-9_]|\$)" -- . ':!*CHANGELOG*.md'; } 2>/dev/null |
       sed -E ":b;s/(^|[^A-Za-z0-9_])($OWN)(_[A-Z0-9_]*)?([^A-Za-z0-9_]|\$)/\1\4/;tb" |
       grep -E "(^|[^A-Za-z0-9_<])((($dm|$pre)_)(NO_)?($ids)|$tids)([^A-Za-z0-9_]|\$)|\"($lids)\"" | sort -u | cut -c1-160)
if [ -n "$dhits" ]; then
    n=$((n + $(printf '%s\n' "$dhits" | grep -c .)))
    printf '%s\n' "$dhits" | head -30 | sed 's/^/  /'
    echo "  ^ a developer setting under another spelling: the only name is its NXGLUE_DEBUG_<FAMILY> list entry (no alias)"
fi
[ -n "$lib" ] && { G=/dev/null S=/dev/null I=/dev/null; }   # (rule 2: the library tree only)
menu=$(envs "$G $S $I" menu | grep -v '^NXGLUE_' | sort -u)
for m in $menu; do
    echo "  menu row $m: a player setting is NXGLUE_<X> (one env prefix)"; n=$((n + 1))
done
if [ $n = 0 ]; then echo "env-names: ok ($(printf '%s\n' $names | grep -c .) NXGLUE_ names, 0 other spellings)"; exit 0; fi
echo "FAIL env-names: $n hit(s)"
exit 1
