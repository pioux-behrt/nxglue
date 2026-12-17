#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/check-port-values.sh [--names-from <library tree>] [<tree>]: port values have no environment name (owner 12-06
# "no setenv to configure a library"; proposal multi/20261211-port-field-typed; no bridges, owner 12-07). Seconds, no
# build. Exit 1 on any hit.
#  1. A port value (gfx-host settings.tsv: port column value 2, GFXHOST_SETTING_INFO_PORT_ONLY) comes from the port profile
#     ([nvn] <X>) or the port's compiled defaults only: no tracked file sets it in the environment (a shell-like file's
#     X=... / export / env outside a comment line, setenv / putenv in C) under its GFXHOST_<X> name, a port prefix
#     P_<X> / P_VK_<X> or a placeholder spelling. (X=<value> in prose and comments is value notation: allowed.)
#  2. sys-host's amiibo reader is the port's value (syshost_nfp_setup enable / nfp in the services list): SYSHOST_NFP
#     and its port spellings are written nowhere.
#  3. The movie library facts EOS_RESULT, BUFFER_LAYOUT, EX_SLOT2, EX_SLOT3, GAME_ALLOC are [hos] MOVIE_<X> profile
#     values only: no SYSHOST_MOVIE_<X> / P_MOVIE_<X> spelling.
#  Test files are the tests' own embedders and never count (any tests/ or port-tests/ directory, t_*.c, *_selftest.sh), nor CHANGELOG
#  history lines. --names-from: check another tree (the ops repo: its ops-check row) against this library tree's rows,
#  with any upper-case prefix.
lib=; [ "${1:-}" = --names-from ] && { lib=$(cd "$2" && pwd) || exit 2; shift 2; }
tree=${1:-.}
cd "$tree" || { echo "FAIL port-values: no tree $tree"; exit 2; }
git rev-parse --show-toplevel >/dev/null 2>&1 || { echo "FAIL port-values: $tree is not a git tree"; exit 2; }
L0=${lib:-.}
G=$L0/modules/gfx-host/src/settings/settings.tsv
[ -f "$G" ] || { echo "FAIL port-values: $G missing"; exit 2; }
pv=$(grep -v '^#' "$G" | awk -F'\t' '$5 == "2" { print $1 }' | sed 's/^GFXHOST_//' | sort -u)   # (port: column 5 of the one settings format)
[ -n "$pv" ] || { echo "FAIL port-values: no port value rows (port column 2) in $G"; exit 2; }
sfx=$(printf '%s\n' $pv | paste -sd'|' -)
ports=$( { for p in $L0/ports/*/nxglue.profile; do [ -f "$p" ] && awk -F' *= *' '/^\[port\]/{s=1;next} /^\[/{s=0} s&&$1=="prefix"{print $2}' "$p"; done
           git -C $L0 grep -hoE 'env_prefix *= *"[A-Z0-9_]+"' -- ports core 2>/dev/null | sed -E 's/.*"([A-Z0-9_]+)"/\1/'; } | sort -u | paste -sd'|' -)
pre="GFXHOST|<P>|<PREFIX>|<prefix>|<pfx>|MYPORT${ports:+|$ports}"
[ -n "$lib" ] && pre='[A-Z][A-Z0-9]*'
ex="-- . :!*CHANGELOG*.md :!**/tests/** :!**/port-tests/** :!**/t_*.c :!*_selftest.sh :!tools/check-port-values.sh"
n=0
report() {   # report <hits> <why>
    [ -n "$1" ] || return 0
    n=$((n + $(printf '%s\n' "$1" | grep -c .)))
    printf '%s\n' "$1" | head -30 | cut -c1-200 | sed 's/^/  /'
    echo "  ^ $2"
}
nm="(($pre)_(VK_)?($sfx))"
sh_files="*.sh *.bash *.mk Makefile *.yml *.yaml *.service *.desktop *.env"   # (shell-like: a NAME=value there sets it)
h1=$( { git grep -naE "(^|[[:space:];&|(\`])(export[[:space:]]+|env[[:space:]]+)?$nm=" -- $sh_files ':!*_selftest.sh' ':!*CHANGELOG*.md' ':!**/tests/**' ':!**/port-tests/**' 2>/dev/null |
        grep -avE '^[^:]+:[0-9]+:[[:space:]]*#'
        git grep -naE "(setenv|putenv)[[:space:]]*\([[:space:]]*\"$nm[\"=]" -- '*.c' '*.h' '*.cc' '*.cpp' ':!**/tests/**' ':!**/port-tests/**' ':!**/t_*.c' 2>/dev/null; } )
report "$h1" "a port value set in the environment: give it in the port's nxglue.profile [nvn] (or NXGLUE_PORT_NVN_DEFAULTS); the environment is never read"
h2=$(git grep -naE "(^|[^A-Za-z0-9_])(SYSHOST|$pre)_NFP([^A-Za-z0-9_]|\$)" $ex 2>/dev/null)
report "$h2" "the amiibo reader is the port's value (syshost_nfp_setup enable, nfp in the services list): no environment name"
h3=$(git grep -naE "(^|[^A-Za-z0-9_])(SYSHOST|$pre)_MOVIE_(EOS_RESULT|BUFFER_LAYOUT|EX_SLOT2|EX_SLOT3|GAME_ALLOC)([^A-Za-z0-9_]|\$)" $ex 2>/dev/null)
report "$h3" "a movie library fact is the profile value [hos] MOVIE_<X> only: no environment name"
if [ $n = 0 ]; then echo "port-values: ok ($(printf '%s\n' $pv | grep -c .) port value rows, 0 environment spellings)"; exit 0; fi
echo "FAIL port-values: $n hit(s)"
exit 1
