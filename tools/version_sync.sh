#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/version_sync.sh [--check | --table]: versions, the library version number and CONTRACTS revisions, read from the
# headers and the CONTRACTS files at run time (nothing is copied or generated in git).
#   --check (default)  the framework version (VERSION) equals core's NXGLUE_VERSION_STRING; every module version triple
#                      and NXGLUE_ABI are found (a header that moves a macro makes this fail loudly, not silently); no
#                      public header defines a version number of its own again (lib-rename S2L F2, owner lib-api-versions
#                      12-06: one NXGLUE_ABI; only real boundaries keep theirs, see shared/abi/nxglue_abi.h)
#   --table            `make abi`: one row per part; only the nxglue row has an abi (NXGLUE_ABI)
set -eu
cd "$(dirname "$0")/.."
mode=${1:---check}
def() {   # def <file> <macro>: the macro's value (first token after the name), or empty
    sed -n "s/^#[[:space:]]*define[[:space:]]\{1,\}$2[[:space:]]\{1,\}\([^[:space:]/]*\).*/\1/p" "$1" | head -1 | tr -d 'u"'; }
rev() {   # rev <CONTRACTS file>: the first rN of its first line
    head -1 "$1" | grep -o 'r[0-9]\{1,\}' | head -1; }
tri() { echo "$(def "$1" "$2_MAJOR").$(def "$1" "$2_MINOR").$(def "$1" "$2_PATCH")"; }

FW=$(tr -d ' \n' < VERSION)
CORE_V=$(def core/include/nxglue.h NXGLUE_VERSION_STRING)
ABI=$(def shared/abi/nxglue_abi.h NXGLUE_ABI)   # the one library version (S2L F2)
NH=modules/gfx-host/include/gfxhost_next.h
NH_V=$(tri $NH GFXHOST_LIB_VERSION)
NH_PLUG=$(def $NH GFXHOST_PLUGIN_ABI)
HH=modules/sys-host/include/syshost.h
HH_V=$(tri $HH SYSHOST_VERSION)
IH=modules/input-host/include/inputhost.h
IH_V=$(tri $IH INPUTHOST_VERSION)
AH=modules/audio-host/include/audiohost.h
AH_V=$(tri $AH AUDIOHOST_VERSION)
GL_V=$(tr -d ' \n' < modules/guest-lifter/VERSION); GL_ABI=$(def modules/guest-lifter/include/guestlifter/hooks.h GUESTLIFTER_ABI)
RT=core/rt/include/nxglue_rt.h; RB=core/rt/bridge/nxglue_rt_bridge.h   # the runtime core (rows once it exists)
RT_V=; RT_GL=
if [ -f $RT ]; then RT_V=$(def $RT NXGLUE_RT_VERSION_STRING); RT_GL=$(def $RT NXRT_GAMELIB_ABI); fi
PE=core/port/include/nxglue_port.h   # the port entry: it checks NXGLUE_ABI once for the library
SD=shared/settings/settings_desc.h
SD_F=$(def $SD SETDESC_F_KNOWN_V1)

if [ "$mode" = --table ]; then
    printf '%-13s %-10s %-22s %-8s %s\n' part version abi oldest contracts
    printf '%-13s %-10s %-22s %-8s %s\n' nxglue "$FW" "NXGLUE_ABI $ABI" - "CONTRACTS.md $(rev CONTRACTS.md)"
    printf '%-13s %-10s %-22s %-8s %s\n' core "$CORE_V" - - "core/CONTRACTS.md $(rev core/CONTRACTS.md)"
    [ -f $RT ] && printf '%-13s %-10s %-22s %-8s %s\n' core/rt "$RT_V" - - "core/rt/CONTRACTS.md $(rev core/rt/CONTRACTS.md) (game code: NXRT_GAMELIB_ABI $RT_GL)"
    [ -f $PE ] && printf '%-13s %-10s %-22s %-8s %s\n' core/port "$FW" - - "core/port/CONTRACTS.md $(rev core/port/CONTRACTS.md)"
    printf '%-13s %-10s %-22s %-8s %s\n' gfx-host "$NH_V" - - "docs/CONTRACTS.md $(rev modules/gfx-host/docs/CONTRACTS.md) (PLUGIN_ABI $NH_PLUG)"
    printf '%-13s %-10s %-22s %-8s %s\n' sys-host "$HH_V" - - "CONTRACTS.md $(rev modules/sys-host/CONTRACTS.md)"
    printf '%-13s %-10s %-22s %-8s %s\n' audio-host "$AH_V" - - "CONTRACTS.md $(rev modules/audio-host/CONTRACTS.md)"
    printf '%-13s %-10s %-22s %-8s %s\n' input-host "$IH_V" - - "CONTRACTS.md $(rev modules/input-host/CONTRACTS.md)"
    printf '%-13s %-10s %-22s %-8s %s\n' guest-lifter "$GL_V" - - "CONTRACTS.md $(rev modules/guest-lifter/CONTRACTS.md) (build-time tool, GUESTLIFTER_ABI $GL_ABI)"
    printf '%-13s %-10s %-22s %-8s %s\n' settings-fmt - - - "flags SETDESC_F_KNOWN_V1 $SD_F (shared/settings)"
    exit 0
fi
bad=0
[ "$FW" = "$CORE_V" ] || { echo "version: VERSION $FW != core NXGLUE_VERSION_STRING $CORE_V"; bad=1; }
if [ -f $RT ]; then [ "$RT_V" = "$FW" ] || { echo "version: core/rt $RT_V != VERSION $FW"; bad=1; }; fi   # the runtime core follows the framework version
for v in "nxglue:$ABI" "gfx-host:$NH_V" "sys-host:$HH_V" "input-host:$IH_V" "audio-host:$AH_V" "guest-lifter:$GL_V:$GL_ABI" \
         "settings:$SD_F"; do
    case "$v" in *::*|*:|*..*) echo "version: a macro was not found: $v"; bad=1;; esac
done
case "$ABI" in ''|*[!0-9]*) echo "version: NXGLUE_ABI is not a plain integer: '$ABI'"; bad=1;; esac
if [ -f $RT ] && [ -z "$RT_GL" ]; then echo "version: NXRT_GAMELIB_ABI not found"; bad=1; fi
# One library version (S2L F2): a public header may define a numeric *_ABI / *_VERSION of its own only for a real boundary
# (game code, the lifter, mods, plug-ins, file and log formats). A new per-part version fails here; spell NXGLUE_ABI instead. (input-host settings_desc.h: a
# pending copy, shared/settings/COPIES.tsv; its revendor drops the exception)
keep='GUESTLIFTER_ABI|NXGLUE_ABI|NXRT_GAMELIB_ABI(_A32)?|NXRT_SDK_PLAN_ABI|NXRT_TRACE_VERSION(_OLDEST)?|NXMOD_API(_OLDEST)?|NXGLUE_GAMEDATA_ABI_(MAJOR|MINOR)|GFXHOST_(PLUGIN|GLSL)_ABI|GFXHOST_SETUP_DUMP_VERSION|SYSHOST_DUMP_VERSION_BAD|SYSHOST_SETUP_PR_WRONG_VERSION|SYSHOST_MODS_MANIFEST_VERSION|NXGLUE_LOG_VERSION|[A-Z]+_VERSION_(MAJOR|MINOR|PATCH)|GFXHOST_LIB_VERSION_(MAJOR|MINOR|PATCH)'
extra=$(grep -HnE '^#[[:space:]]*define[[:space:]]+[A-Z0-9_]*_(ABI|VERSION)(_[A-Z0-9_]+)?[[:space:]]+[0-9]' \
        core/include/*.h core/rt/include/*.h core/rt/bridge/*.h core/port/include/*.h core/binders/*.h \
        modules/*/include/*.h modules/*/include/*/*.h shared/*/*.h 2>/dev/null |
    grep -vE "define[[:space:]]+($keep)[[:space:]]" |
    grep -vE 'define[[:space:]]+[A-Z0-9_]*_E_[A-Z0-9_]+[[:space:]]' |
    grep -v "^modules/input-host/include/settings_desc.h:" || true)
[ -z "$extra" ] || { echo "version: a version number of its own (use NXGLUE_ABI, shared/abi/nxglue_abi.h):"; echo "$extra" | sed 's/^/  /'; bad=1; }
[ $bad = 0 ] && echo "version: ok (framework $FW; NXGLUE_ABI $ABI; gfx-host $NH_V, sys-host $HH_V, input-host $IH_V, audio-host $AH_V, guest-lifter $GL_V GUESTLIFTER_ABI $GL_ABI)"
exit $bad
