#!/bin/bash
# tools/ci/unit-tests.sh: the library unit tests of the gate's G0 tier that need no game files, as the public CI runs them
# (.github/workflows/ci.yml, source tools/ci/github/workflows/ci.yml): one make per target, in order (never one parallel make
# over several targets: they share build folders), so one failure hides no other. One `PASS|FAIL|SKIP <dir> <target>` line
# each (a FAIL also prints the log's FAIL lines and tail), exit 1 if any failed. `make check` is its own CI step.
# Env: DEPS (required: the deps prefix, tools/ci/build-deps.sh), J (make jobs, default nproc), LOGS (default build/ci-logs).
# The deps archive's own libraries carry no RUNPATH (the package stage sets $ORIGIN), so the tests get LD_LIBRARY_PATH=$DEPS/lib.
# SKIP rows (below) name a target CI cannot run on this arch yet, with the reason; G0 still runs them on the gate box.
# SPDX-License-Identifier: MIT
set -u
cd "$(dirname "$0")/../.."
: "${DEPS:?unit-tests: DEPS=<deps prefix> (tools/ci/build-deps.sh)}"
ARCH=$(uname -m | sed 's/^arm64$/aarch64/')
J=${J:-$(nproc)}; LOGS=${LOGS:-build/ci-logs}; mkdir -p "$LOGS"
export LD_LIBRARY_PATH="$DEPS/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
V=(DEPS="$DEPS" SDL3_PREFIX="$DEPS")
# dir target...   (G0 x86: core, rt, each module's targets; guest-lifter check + test-oracles + the demangler fixture test)
ROWS=(
  ". test-core"
  ". test-rt"
  "modules/gfx-host all settings-check abi-check abi-layout symcheck nm-check profiles-check test-core test-b2-lib test-varyings test-capture"
  "modules/sys-host test"
  "modules/input-host test"
  "modules/audio-host test"
  "modules/guest-lifter check test-oracles build/glgen-cpp"
)
# arch|any <dir>/<target> reason
SKIPS=(
  "any modules/gfx-host/profiles-check needs the Khronos Vulkan profiles layer (VkLayer_khronos_profiles), which CI does not build yet"
  "aarch64 modules/gfx-host/test-core t_core_menu_settings expects an x86 host (it reads an Arm host as a Mali GPU); G0 runs it on x86"
  "aarch64 modules/guest-lifter/test-oracles its x86 t0 vectors need an x86 machine (T0_NO_SKIP); G0 runs it on x86"
)
# <dir>/<target> <extra make value> reason (printed as a NOTE line)
EXTRA=(
  "modules/sys-host/test MOVIE_MAJORS=63 the FFmpeg 8 and 7 run-time libraries are box-local (the deps archive has their headers only): CI tests the bundled FFmpeg 9 backend"
)
skip_reason() { local s a p r; for s in "${SKIPS[@]}"; do read -r a p r <<< "$s"
    { [ "$a" = any ] || [ "$a" = "$ARCH" ]; } && [ "$p" = "$1" ] && { echo "$r"; return 0; }; done; return 1; }
fails=0
report() { echo "FAIL $1 (log $2)"; grep -aE '(^|[[:space:]])FAIL([[:space:]:]|$)|fail=[1-9]' "$2" | head -20 | sed 's/^/    | /'; tail -12 "$2" | sed 's/^/    /'; fails=$((fails + 1)); }
one() { local d=$1 t=$2 l r s p v x=(); l=$LOGS/$(echo "$d-$t" | tr '/.' '__').log
  if r=$(skip_reason "$d/$t"); then echo "SKIP $d $t ($ARCH: $r)"; return; fi
  for s in "${EXTRA[@]}"; do read -r p v r <<< "$s"; [ "$p" = "$d/$t" ] && { x+=("$v"); echo "NOTE $d $t: $v ($r)"; }; done
  if make -C "$d" -j"$J" "${V[@]}" "${x[@]}" "$t" > "$l" 2>&1; then echo "PASS $d $t"; else report "$d $t" "$l"; fi; }
for r in "${ROWS[@]}"; do read -r d ts <<< "$r"; for t in $ts; do one "$d" "$t"; done; done
if [ -f modules/guest-lifter/tests/test_demangle.sh ] && [ -x modules/guest-lifter/build/glgen-cpp ]; then
  l=$LOGS/guest-lifter-demangle.log
  if (cd modules/guest-lifter && sh tests/test_demangle.sh build/glgen-cpp) > "$l" 2>&1; then echo "PASS modules/guest-lifter test_demangle"
  else report "modules/guest-lifter test_demangle" "$l"; fi
fi
[ $fails = 0 ] && echo "unit-tests: ok ($ARCH)" || { echo "unit-tests: $fails target(s) failed ($ARCH)"; exit 1; }
