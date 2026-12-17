#!/bin/sh
# difftest DT_RUNNER_<HOST> helper: run one harness on another machine (e.g. a board) so its arms run natively there,
# without qemu. Usage, as a runner prefix:  DT_RUNNER_A64=tests/difftest/remote-run.sh DT_REMOTE=root@board ...
#   DT_REMOTE      ssh destination (required)
#   DT_REMOTE_DIR  scratch folder on the remote (default /tmp/gl-difftest); files are cached there by content hash
#   DT_SSH         ssh command (default "ssh"); put -o options, a ControlPath, etc. here
# Arguments: exe img cases seed [fnidx case dumpfile]. DT_* and NCE_* variables are passed to the remote. The dump
# file of dump mode (7th argument) is copied back. The remote needs only a POSIX shell (the harness is static).
set -eu
: "${DT_REMOTE:?DT_REMOTE not set}"
R=${DT_REMOTE_DIR:-/tmp/gl-difftest}
SSH=${DT_SSH:-ssh}
put() {  # put <local file> -> prints the remote path (content-addressed, so parallel uploads of one file are safe)
    h=$(sha1sum "$1" | cut -c1-16)
    rp="$R/$h"
    $SSH "$DT_REMOTE" "[ -f $rp ] || { mkdir -p $R && cat > $rp.\$\$ && chmod +x $rp.\$\$ && mv $rp.\$\$ $rp; }" < "$1"
    echo "$rp"
}
exe=$(put "$1"); img=$(put "$2"); shift 2
envs=$(env | grep -E '^(DT|NCE)_[A-Z0-9_]*=' | grep -vE '^DT_(REMOTE|REMOTE_DIR|SSH|RUNNER_[A-Z0-9]*)=' |
       sed "s/'/'\\\\''/g; s/=\(.*\)/='\1'/" | tr '\n' ' ')
if [ $# -ge 5 ]; then  # dump mode: cases seed fnidx case dumpfile
    dump=$5; rd="$R/dump.$$"
    rc=0; $SSH "$DT_REMOTE" "env $envs $exe $img $1 $2 $3 $4 $rd" </dev/null || rc=$?
    $SSH "$DT_REMOTE" "cat $rd; rm -f $rd" > "$dump" </dev/null
    exit $rc
fi
exec $SSH "$DT_REMOTE" "env $envs $exe $img $*" </dev/null
