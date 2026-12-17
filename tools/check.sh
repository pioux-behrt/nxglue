#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/check.sh: `make check`, the framework rules (no build). One PASS/FAIL line per rule; exit 1 if any fails.
#   layers    tools/layering_check.py (tools/layers.tsv)
#   deny      tools/deny_check.py over the tracked tree (paths, words, big files); --history is run by the import
#             verify and before a push
#   licence   tools/licence_check.sh
#   shared    tools/sync_shared.sh --check
#   settings-one tools/one_setdesc_check.sh: exactly one settings_desc.h and one setdesc_conformance.h (shared/settings, CONTRACTS.md 5)
#   version   tools/version_sync.sh --check
#   rt-names  core/rt/tests/names.sh: no game, title id or port name in the runtime core (port words: NXGLUE_PORT_WORDS,
#             a private list; unset = the generic words only). Runs once core/rt exists.
#   lifter    the guest-lifter MANIFEST.sha256 (make -C modules/guest-lifter check)
#   lifter-rt-impl  tools/sdk/lifter_rt_check.sh: the lifter runtime is header-only (GUESTLIFTER_RT_SRCS and src/*.c: only the r13 transition file) and
#             each port on guestlifter_rt.h has exactly one file defining GUESTLIFTER_RT_IMPLEMENTATION (CONTRACTS r13)
#   nm        tools/nm_check.py over the archives that are built (none built: nothing to check)
#   dup       tools/dup_check.py --check: no port keeps (and calls) its own copy of library code. Port list and allowlist
#             are private (NXGLUE_DUP_PORTS / NXGLUE_DUP_ALLOW, default ~/.config/nxglue/dup-*.tsv; none = nothing to check).
#             Fails on a called copy not in the allowlist (the ratchet) or on deleted code that came back (each port
#             tree's .nxglue-deleted.tsv). Its self-test: tools/dup_check_selftest.sh
#   old-names   tools/check-old-names.sh: no pre-rename library name in any tracked file or file name (CHANGELOG history lines excepted; lib-rename S3,
#             owner 12-07) and its self-test
#   env-names tools/check-env-names.sh: one env prefix: a player or launcher setting is NXGLUE_<X> with no module, port
#             or placeholder spelling anywhere, and every menu row is NXGLUE_<X> (S2L F1, owner 12-07 no bridges)
#   port-values tools/check-port-values.sh: a port value (gfx-host port column 2, sys-host nfp, the movie library
#             facts) is never set in the environment and has no environment spelling (owner 12-06; port-field typed)
#   no-python-selftest  tools/check_no_python_selftest.sh (the guard tools/check-no-python.sh itself runs on bundles, not here)
#   settings-kinds tools/settings_kinds.py: every settings row has a kind, per-kind budgets (tools/settings-budget.tsv),
#             docs/PROFILE.md current (owner 11-21 profile-consolidation step 1)
#   plat-ratchet shared/plat/ratchet.sh: OS #ifdef lines and direct OS primitive calls per library only go down (winand P2;
#             shared/plat/ratchet.tsv)
#   ports     tools/ports/ports-check.sh (make ports-check): the ports/<code>/ folder rules, and its self-test (owner 12-08)
#   xos-selftest tools/xos/xos-check_selftest.sh: the rules of the cross-OS compile ratchet (make xos-win / xos-and, G0 rows xos-win / xos-and)
#   zigcc-android-selftest tools/zigcc_android_selftest.sh: shared/zig-cc's Android rules (--libc, -dynamic, 16 KB pages), Linux links unchanged
#   stagea    modules/gfx-host/tools/stage_a_guard.sh: new uses of the deprecated stage-A names (warn mode: passes;
#             an error from v0.3.0, CONTRACTS r58)
set -u
cd "$(dirname "$0")/.."
fails=0
row() { name=$1; shift; out=$("$@" 2>&1); rc=$?
    if [ $rc = 0 ]; then echo "PASS $name: $(printf '%s\n' "$out" | tail -1)"
    else printf '%s\n' "$out" | tail -15 | sed 's/^/  /'; echo "FAIL $name"; fails=$((fails + 1)); fi; }
row layers python3 tools/layering_check.py
row deny python3 tools/deny_check.py
row licence sh tools/licence_check.sh
row shared sh tools/sync_shared.sh --check
row settings-one sh tools/one_setdesc_check.sh
row version sh tools/version_sync.sh --check
[ -f core/rt/tests/names.sh ] && row rt-names sh core/rt/tests/names.sh
row lifter make -s -C modules/guest-lifter check
row lifter-rt-impl sh tools/sdk/lifter_rt_check.sh
row nm python3 tools/nm_check.py
row dup python3 tools/dup_check.py --check
row old-names sh tools/check-old-names.sh --changelog-ok
row old-names-selftest sh tools/check-old-names_selftest.sh
row env-names sh tools/check-env-names.sh
row env-names-selftest sh tools/check-env-names_selftest.sh
row port-values sh tools/check-port-values.sh
row port-values-selftest sh tools/check-port-values_selftest.sh
row dup-selftest sh tools/dup_check_selftest.sh
row served-by-selftest sh tools/served_by_selftest.sh
row no-python-selftest sh tools/check_no_python_selftest.sh
row stagea sh modules/gfx-host/tools/stage_a_guard.sh
row launcher bash tools/launcher/selftest.sh
row settings-kinds python3 tools/settings_kinds.py
row ports bash tools/ports/ports-check.sh
row ports-selftest bash tools/ports/ports-check_selftest.sh
row games-selftest bash tools/ports/games-doc_selftest.sh
row screens-rows-selftest bash tools/ports/screens-rows_selftest.sh
row screens-rows bash tools/ports/screens-rows.sh
row xos-selftest bash tools/xos/xos-check_selftest.sh
row zigcc-android-selftest bash tools/zigcc_android_selftest.sh
row games bash tools/ports/games-doc.sh --check
row plat-ratchet sh shared/plat/ratchet.sh
[ $fails = 0 ] && echo "make check: ok" || echo "make check: $fails rule(s) failed"
[ $fails = 0 ]
