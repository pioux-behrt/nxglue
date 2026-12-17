#!/bin/sh
# The regression tests must catch the faults they are named for. Builds the library twice with a known fault and
# checks that the named tests FAIL on it (and, by the normal run, pass on the real library).
#   old condvar code, each fault alone: a timeout retakes the mutex in the kernel; a wake racing the timeout counts
#   as a timeout (the race test runs longer here, TK_LONG, and stops at the first violation)
#   key late: the condvar key is set after the mutex is released (a lost wake for a signaller that reads the key)
#   no "already ours": a signalled thread whose mutex word already names it becomes its own waiter
#   newest first (12-01): equal priorities wake the most recent waiter first (mutex, condvar, arbiter)
#   no keep-bit (12-01): a kernel take of a free mutex word drops the waiters bit while threads still wait
#   arbiter store (12-01): SignalToAddress updates the word with a plain store, losing a racing guest atomic
# SPDX-License-Identifier: MIT
MAKE=$1; B=$2; rc=0
expect_fail() {  # <variant dir> <define> <test binary> <test name>
    $MAKE -s B="$B/$1" XFLAGS="-D$2" "$B/$1/tests/$3" >/dev/null 2>&1 || { echo "variants: FAIL (cannot build $1)"; rc=1; return; }
    if TH_TIMEOUT=20 TK_LONG=1 "$B/$1/tests/$3" "$4" >"$B/$1/$4.log" 2>&1; then
        echo "variants: FAIL ($4 passes on the $1 library: it does not catch the fault)"; rc=1
    else
        echo "variants: ok ($4 fails on the $1 library)"
    fi
}
expect_fail var-retake NXRT_TEST_VARIANT_OLD_RETAKE t_sync t_condvar_no_retake
expect_fail var-race NXRT_TEST_VARIANT_OLD_RACE t_sync t_condvar_timeout_race
expect_fail var-keylate NXRT_TEST_VARIANT_KEY_LATE t_sync t_condvar_key_before_release
expect_fail var-noours NXRT_TEST_VARIANT_NO_OURS t_sync t_already_ours
expect_fail var-newest NXRT_TEST_VARIANT_NEWEST_FIRST t_sync t_mutex_tie_oldest_first
expect_fail var-newest NXRT_TEST_VARIANT_NEWEST_FIRST t_sync t_condvar_tie_oldest_first
expect_fail var-newest NXRT_TEST_VARIANT_NEWEST_FIRST t_arbiter t_signal_tie_order
expect_fail var-nokeepbit NXRT_TEST_VARIANT_NO_KEEPBIT t_sync t_mutex_take_keeps_waiters_bit
expect_fail var-arbstore NXRT_TEST_VARIANT_ARB_STORE t_arbiter t_arbiter_cas_race
exit $rc
