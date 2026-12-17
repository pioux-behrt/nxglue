#!/bin/sh
# The rules of core/rt that a compiler does not check (run from core/rt; $1 = build dir). One line per rule.
# SPDX-License-Identifier: MIT
B=${1:-build}; rc=0
rule() { if [ -n "$2" ]; then echo "rules: FAIL $1"; echo "$2" | sed 's/^/    /' | head -20; rc=1; else echo "rules: ok   $1"; fi; }

# 1. the archive links no module and no lifter: undefined symbols are libc / pthread, or nxglue_ (main.o only)
und=$(nm -u "$B/libnxglue_rt.a" | awk 'NF==2 && $1=="U" {print $2}' | sort -u)
def=$(nm --defined-only "$B/libnxglue_rt.a" | awk 'NF==3 {print $3}' | sort -u)
ext=$(echo "$und" | grep -vxF "$def")
rule "no undefined symbol of a module, the lifter or a port" \
     "$(echo "$ext" | grep -E '^(syshost|inputhost|gfxhost|nethost|guestlifter|SDL|rt|plat|kernel|loader|hle|gamelib|mods)_|^(guest_call|g_[a-z])' )"
rule "nxglue_ symbols are used by main.o only" \
     "$(for o in $(ar t "$B/libnxglue_rt.a" | grep -v '^main.o$'); do ar p "$B/libnxglue_rt.a" "$o" | nm -u - 2>/dev/null | grep ' nxglue_' | sed "s/^/$o:/"; done)"
rule "every defined global symbol starts with nxrt_" \
     "$(nm --defined-only "$B/libnxglue_rt.a" | awk 'NF==3 && $2 ~ /^[A-Z]$/ && $3 !~ /^nxrt_/ {print $3}' | sort -u)"
# 1b. the bridge archive (layer rt-bridge): undefined symbols are libc / pthread, nxrt_, syshost_, audiohost_, inputhost_ only
if [ -f "$B/libnxglue_rt_bridge.a" ]; then
    bund=$(nm -u "$B/libnxglue_rt_bridge.a" | awk 'NF==2 && $1=="U" {print $2}' | sort -u)
    rule "the bridge links only the runtime, sys-host, audio-host and input-host" \
         "$(echo "$bund" | grep -E '^(gfxhost|nethost|guestlifter|SDL|rt|plat|kernel|loader|hle|gamelib|mods|nxglue)_|^(guest_call|g_[a-z])')"
    rule "every defined global symbol of the bridge starts with nxrt_bridge_ or nxmod_ (bridge/nxmod.h)" \
         "$(nm --defined-only "$B/libnxglue_rt_bridge.a" | awk 'NF==3 && $2 ~ /^[A-Z]$/ && $3 !~ /^(nxrt_bridge_|nxmod_)/ {print $3}' | sort -u)"
fi
# 2. sources: no module or lifter name, no environment, no process exit, no wall-clock deadline
rule "src names no module and no lifter" "$(grep -rnE 'syshost|inputhost|guestlifter|gfxhost' src)"
rule "src reads no environment and never ends the process" "$(grep -rnE '\b(getenv|setenv|_exit|exit|atexit|signal|sigaction) *\(' src)"
rule "wait deadlines are monotonic (the wall clock only in time.c's WAIT_WALL branch: macOS, Windows)" \
     "$(grep -rn 'CLOCK_REALTIME' src; grep -rn 'nxplat_wall_ns' src | grep -v 'src/kernel/time.c:.*WAIT_WALL ?')"
rule "src includes only system headers, its own, the shared settings_desc.h (cheats.c), shared/plat nxplat_*.h and the core's nxglue.h (main.c)" \
     "$(grep -rnE '^#include "' src | grep -vE '"(\.\./)?(kernel/)?internal\.h"|"ipc_internal\.h"|"nxglue_rt(_trace)?\.h"|"nxglue_cheats\.h"|"nxglue_hookrows\.h"|"nxglue_ident\.h"|"settings_desc\.h"|"nxplat_[a-z]+\.h"|main\.c:.*"nxglue\.h"')"
# 3. no title id in the library (tests use made-up ids)
rule "no title id in the library" "$(grep -rnE '0x?0100[0-9A-Fa-f]{12}' src include/nxglue_rt.h)"
# (port and game names: the framework deny patterns of `make check` at the top level cover core/rt)
exit $rc
