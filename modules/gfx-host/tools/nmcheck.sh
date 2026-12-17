#!/bin/sh
# nmcheck.sh <archive>...: the release archives import no process-exit or signal machinery (
# N7.4). The port owns exit: no atexit / quick_exit handler, no signal handler, and no
# call that ends the process (abort, exit, _exit, assert's failure path, std::terminate). The testing archive is not
# checked: GFXHOST_FAULT_KILL calls _exit there on purpose.
bad='^(atexit|at_quick_exit|quick_exit|__cxa_atexit|__cxa_thread_atexit|on_exit|signal|sigaction|sigset|bsd_signal|sysv_signal|abort|exit|_exit|_Exit|__assert_fail|__assert|__assert_rtn|__assert2|_ZSt9terminatev|terminate)$'
# The C0 core bridge lives in the testing archive only: a release archive that defines or
# needs a core symbol (the bridge, the core's bodies, an NVN entry point, the core's device state) fails.
core='^(gfxhost__bridge_|gfxhost__core_|gfxhost__p_|g_vk$|vk_exec_init$|null_port_quit$)'
rc=0
for a in "$@"; do
  chits=$(nm "$a" 2>/dev/null | awk 'NF >= 2 { print $NF }' | sed 's/@.*//' | sort -u | grep -E "$core")
  if [ -n "$chits" ]; then
    echo "nm-check: $a has core (C0 bridge) symbols:" $chits
    rc=1
  fi
  hits=$(nm "$a" 2>/dev/null | awk '$1 == "U" { print $2 }' | sed 's/@.*//' | sort -u | grep -E "$bad")
  if [ -n "$hits" ]; then
    echo "nm-check: $a imports:" $hits
    for s in $hits; do
      nm -A "$a" 2>/dev/null | awk -v s="$s" '$2 == "U" && $3 == s { print "  " $1 }'
    done
    rc=1
  else
    echo "nm-check: $a: no exit, abort or signal imports"
  fi
done
exit $rc
