#!/bin/sh
# glibc_check.sh: the release floor (README, "Release floor"): what the built files need from glibc and libstdc++.
# Usage: tools/glibc_check.sh [--glibc V] [--glibcxx V] [--cxxabi V] [--table] [--objects <.o|.a>...]
#                             [--elf <file|dir>...]
#   --objects  relocatable objects and archives: fail on an undefined reference to a name glibc added after 2.35
#              (the C23 __isoc23_* redirects of glibc 2.38+ headers, strlcpy / strlcat (2.38), arc4random* (2.36),
#              and the others below). Their version is bound only when a port links them, so only the name shows.
#   --elf      executables and shared objects (a directory: every ELF executable or shared object in it, recursively):
#              fail when the highest GLIBC_ / GLIBCXX_ / CXXABI_ version they need is above the floor.
#   --table    print one line per ELF file (highest versions and a symbol that needs the highest GLIBC_) and fail
#              on nothing.
# Defaults: --glibc 2.35 --glibcxx 3.4.30 --cxxabi 1.3.13 (Ubuntu 22.04: glibc 2.35, GCC 12's libstdc++).
# READELF / NM: the tools (default readelf, nm; binutils reads every architecture's ELF).
GLIBC=2.35 GLIBCXX=3.4.30 CXXABI=1.3.13 table=0 mode= objs= elfs=
while [ $# -gt 0 ]; do
    case $1 in
    --glibc) GLIBC=$2; shift ;;
    --glibcxx) GLIBCXX=$2; shift ;;
    --cxxabi) CXXABI=$2; shift ;;
    --table) table=1 ;;
    --objects) mode=o ;;
    --elf) mode=e ;;
    -*) echo "glibc_check: unknown option $1" >&2; exit 2 ;;
    *) case $mode in o) objs="$objs $1" ;; e) elfs="$elfs $1" ;; *) echo "glibc_check: $1: --objects or --elf first" >&2; exit 2 ;; esac ;;
    esac
    shift
done
READELF=${READELF:-readelf}
NM=${NM:-nm}
# names glibc added after 2.35 that C code calls directly (2.36: arc4random*, pidfd_*, the mount API, process_m*;
# 2.38: strl*, wcsl*, the __isoc23_* redirects; 2.39: pidfd_spawn*, pidfd_getpid, <stdbit.h>; 2.40 / 2.41: C23 maths,
# sched_[gs]etattr). A new version of an old name (fmod@GLIBC_2.38) only shows in --elf.
NEW='^(__isoc23_[a-z0-9_]+|strlcpy|strlcat|wcslcpy|wcslcat|arc4random|arc4random_buf|arc4random_uniform|'\
'pidfd_open|pidfd_getfd|pidfd_send_signal|pidfd_spawn|pidfd_spawnp|pidfd_getpid|process_madvise|process_mrelease|'\
'mount_setattr|open_tree|move_mount|fsopen|fsmount|fsconfig|fspick|sched_getattr|sched_setattr|stdc_[a-z_]+|'\
'exp2m1f?|exp10m1f?|log2p1f?|log10p1f?|logp1f?|sinpif?|cospif?|tanpif?|acospif?|asinpif?|atanpif?|atan2pif?)$'
rc=0
vmax() { sort -V | tail -1; }
vgt() { [ "$1" != "$2" ] && [ "$(printf '%s\n%s\n' "$1" "$2" | sort -V | tail -1)" = "$1" ]; }

for f in $objs; do
    [ -e "$f" ] || { echo "glibc-check: $f: missing" >&2; rc=1; continue; }
    hits=$("$NM" -A "$f" 2>/dev/null | awk '$(NF-1) == "U" { print $1, $NF }' | sed 's/@.*//' |
           awk -v re="$NEW" '{ if ($2 ~ re) print }' | sort -u)
    if [ -n "$hits" ]; then
        echo "glibc-check: $f references names newer than glibc 2.35:"
        echo "$hits" | sed 's/^/    /'
        rc=1
    else
        [ "$table" = 1 ] || echo "glibc-check: $f: no glibc >2.35 names"
    fi
done

files=
for e in $elfs; do
    if [ -d "$e" ]; then
        files="$files $(find "$e" -type f -perm -u+x -o -type f -name '*.so*' | sort)"
    elif [ -e "$e" ]; then
        files="$files $e"
    else
        echo "glibc-check: $e: missing" >&2; rc=1
    fi
done
[ "$table" = 1 ] && [ -n "$files" ] && printf '%-60s %-8s %-9s %-8s %s\n' file GLIBC GLIBCXX CXXABI "needs top GLIBC for"
for f in $files; do
    t=$("$READELF" -h "$f" 2>/dev/null | awk '/Type:/ { print $2 }')
    case $t in EXEC|DYN) ;; *) continue ;; esac
    need=$("$READELF" -V -W "$f" 2>/dev/null | grep -oE 'Name: (GLIBC|GLIBCXX|CXXABI)_[0-9.]+' | sed 's/Name: //' | sort -u)
    g=$(echo "$need" | sed -n 's/^GLIBC_//p' | vmax)
    x=$(echo "$need" | sed -n 's/^GLIBCXX_//p' | vmax)
    a=$(echo "$need" | sed -n 's/^CXXABI_//p' | vmax)
    syms=
    [ -n "$g" ] && syms=$("$READELF" --dyn-syms -W "$f" 2>/dev/null | awk '$7 == "UND" { print $8 }' |
                          grep -F "@GLIBC_$g" | sed 's/@.*//' | sort -u | head -4 | tr '\n' ' ')
    if [ "$table" = 1 ]; then
        printf '%-60s %-8s %-9s %-8s %s\n' "$f" "${g:--}" "${x:--}" "${a:--}" "$syms"
        continue
    fi
    bad=
    [ -n "$g" ] && vgt "$g" "$GLIBC" && bad="$bad GLIBC_$g ($syms)"
    [ -n "$x" ] && vgt "$x" "$GLIBCXX" && bad="$bad GLIBCXX_$x"
    [ -n "$a" ] && vgt "$a" "$CXXABI" && bad="$bad CXXABI_$a"
    if [ -n "$bad" ]; then
        echo "glibc-check: $f needs$bad: above the floor (GLIBC_$GLIBC, GLIBCXX_$GLIBCXX, CXXABI_$CXXABI)"
        rc=1
    else
        echo "glibc-check: $f: GLIBC_${g:-none} GLIBCXX_${x:-none} CXXABI_${a:-none}"
    fi
done
[ "$table" = 1 ] && exit 0
exit $rc
