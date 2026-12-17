#!/bin/sh
# tests/test_profile_cpp.sh [glgen] [--bless] [extra profiles...]: `glgen profile` (glgen/profile.cpp, what
# mk/guestlifter.mk runs) against the recorded answers tests/profiles/profile-expect.txt: every query on the test
# profiles and every refusal below must give the recorded exit status, stdout and stderr (paths normalised).
# The record was taken from the retired Python reader (guestlifter/profile.py, deleted 11-25) when both agreed;
# --bless rewrites it from glgen (an intended profile change). An extra profile (a port's guestlifter.profile) must
# pass `check`. No Python. SPDX-License-Identifier: MIT
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
G=${1:-$here/build/glgen-cpp}; [ $# -gt 0 ] && shift
bless=0; [ "${1:-}" = --bless ] && { bless=1; shift; }
EXPECT=$here/tests/profiles/profile-expect.txt
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
out=$t/got.txt; : > "$out"
n=0
norm() { sed -e "s|$t|<T>|g" -e "s|$here|<H>|g" "$1"; }
q() {  # q <rc-only 0|1> <profile> <query...>: one recorded answer
    full=$1; shift
    "$G" profile "$@" > "$t/o" 2> "$t/e"; rc=$?
    n=$((n + 1))
    { printf '### %s\n' "$(echo "$*" | sed -e "s|$t|<T>|g" -e "s|$here|<H>|g")"; echo "rc $rc"
      if [ "$full" = 1 ]; then norm "$t/o"; echo "--- stderr"; norm "$t/e"; fi; } >> "$out"
}
one() { q 1 "$@"; }
one_rc() { q 0 "$@"; }  # a usage or file error: the status only (the texts are the reader's own)
all() {  # every query on one profile
    p=$1; one "$p" check; one "$p" modules; one "$p" hle-modules; one "$p" aliases
    for k in arch prefix modules exefs hle hle_modules hle_keep patches regs vlocal simd gencold gencold_keep coldmode coldsplit ret_regs \
             guest_syms preempt barrier mod0_seeds jt_window adr_table adr_window libsig llm_names module_alias sdk_bind \
             sdk_bind_deny sdk_prune prune_keep _aliases nokey; do one "$p" get $k; done
    for m in main sdk subsdk0 nope; do one "$p" base $m; done
    one_rc "$p" bogus; one_rc "$p" get; one "$p" check extra
}
all "$here/tests/profiles/ref-a64.profile"
all "$here/tests/profiles/ref-a32.profile"
i=0
while IFS= read -r body; do  # one refusal (or edge) per line: \n separates profile lines
    i=$((i + 1)); printf "$body\n" > "$t/c$i.profile"; one "$t/c$i.profile" check; one "$t/c$i.profile" get regs
done <<'CASES'
prefix = X\nmodules = main@0x7000000000\nbarrier = arm64
prefix = X\nmodules = main@0x7000000000\nnokey = 1
prefix = X\nmodules = main@0x7000000000\nregs = lazy\nregs = mem
prefix = X\nmodules = main@0x7000000000\njust words
modules = main@0x7000000000
prefix = X
prefix = x\nmodules = main@0x7000000000
prefix = X\nmodules = main@0x7000000000 sdk@0x7004000000\nhle_modules = sdk main
prefix = X\nmodules = main@0x7000000000\nhle_modules = sdk
prefix = X\nmodules = main@0x7000000000\nhle = h.txt\nhle_modules = main\nhle_keep = k.txt
prefix = X\nmodules = main@0x7000000000\nhle_keep = k.txt
arch = a32\nprefix = X\nmodules = main@0x400000\nhle = h.txt\nhle_keep = k.txt
prefix = X\nmodules = main@0x7000000000\npatches = tools/p.txt
prefix = X\nmodules = main@0x7000000000\npatches = none
prefix = X\nmodules = main@0x7000000000\npatches = tools/game_patches.py
prefix = X  # a comment\n# only a comment\n\n   modules =   main@0x7000000000   sdk@0x7004000000  \njt_window = 0
prefix = X\nmodules = main@0x7000000000\nsdk_bind = util,os.mutex\nsdk_bind_deny = fs
prefix = X\nmodules = main@0x7000000000\nsdk_bind = Util
prefix = X\nmodules = main@0x7000000000 subsdk0@0x7003000000 sdk@0x7004000000\nmodule_alias = sdk=subsdk0
prefix = X\nmodules = main@0x7000000000 sdk@0x7004000000 subsdk0@0x7003000000\nmodule_alias = sdk=subsdk0
arch = a32\nprefix = X\nmodules = main@0x400000\nregs = lazy
arch = a32\nprefix = X\nmodules = main@0x400000\nsimd = c
arch = a32\nprefix = X\nmodules = main@0x400000\njt_window = 16
arch = a32\nprefix = X\nmodules = main@0x400000\nregs = mem\nguest_syms = off
arch = a32\nprefix = X\nmodules = main@0x400000\npatches = none
arch = a32\nprefix = X\nmodules = main@0x400000\npatches = tools/game_patches.tsv
arch = a64\nprefix = X\nmodules = main@0x7000000000\nsimd = neon
prefix = X\nmodules = main@0x7000000000\nsdk_bind = util,os.mutex\nsdk_prune = 1\nprune_keep = keep.txt
prefix = X\nmodules = main@0x7000000000\nsdk_prune = 3
prefix = X\nmodules = main@0x7000000000\nsdk_bind = util,
arch = a32\nprefix = X\nmodules = main@0x400000\nsdk_bind = util
CASES
one_rc "$t/absent.profile" check
fails=0
if [ $bless = 1 ]; then cp "$out" "$EXPECT"; echo "test_profile_cpp: blessed $n answers into $EXPECT"
elif ! cmp -s "$EXPECT" "$out"; then
    fails=$(diff "$EXPECT" "$out" | grep -c '^[<>]'); echo "test_profile_cpp: FAIL ($fails differing line(s) vs $EXPECT)"
    diff "$EXPECT" "$out" | head -20
fi
for p in "$@"; do  # extra profiles: they must pass check
    n=$((n + 1)); "$G" profile "$p" check > /dev/null 2>&1 || { fails=$((fails + 1)); echo "test_profile_cpp: FAIL check $p"; }
done
echo "test_profile_cpp: $n cases, $fails failure(s)"
[ $fails = 0 ]
