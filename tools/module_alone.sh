#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/module_alone.sh <module> [make vars...]: build and test one module from `git archive HEAD <dir> shared` in a scratch
# dir (the module-alone rule: a module needs only its own tree, shared/ and its external deps). <module> is a name under
# modules/. Targets: the module's build and tests, plus `example` when the module has that target
# (the minimal-integration example, docs/STANDALONE.md).
# Exit 0 = ok, 1 = the module failed, 2 = not run (bad module, or a declared external input is missing: not a module fault).
#   gfx-host        needs DEPS=<prefix with include/vk_mem_alloc.h, Vulkan headers, SDL3, shaderc> (README Build)
#   guest-lifter    needs python3 for its test drivers (PY=<python>; no capstone or lz4)
set -eu
m=${1:?module}; shift
cd "$(dirname "$0")/.."
if [ -d "modules/$m" ]; then dir=modules/$m
else echo "module_alone: no modules/$m"; exit 2; fi
case $m in
gfx-host)
    deps=; for a in "$@"; do case $a in DEPS=*) deps=${a#DEPS=};; esac; done
    [ -n "$deps" ] && [ -f "$deps/include/vk_mem_alloc.h" ] || {
        echo "module_alone: gfx-host needs DEPS=<prefix> (or SDL3_PREFIX=<prefix>) with include/vk_mem_alloc.h, the Vulkan headers, SDL3 and shaderc (modules/gfx-host/README.md, Build; docs/STANDALONE.md); got '${deps:-nothing}'"
        exit 2; };;
esac
t=$(mktemp -d "${TMPDIR:-/tmp}/nxglue-alone-$m.XXXXXX")
trap 'rm -rf "$t"' EXIT
# sys-host forwards its audio services to audio-host (and bundles it during the staging window): both trees
case $m in sys-host) extra=modules/audio-host;; *) extra=;; esac
git archive HEAD "$dir" $extra shared | tar -x -C "$t"
case $m in gfx-host) tg="all test-core";; guest-lifter) tg="check test";; *) tg="all test";; esac
# the example target, when the module has one
if make -C "$t/$dir" -n example >/dev/null 2>&1; then tg="$tg example"; fi
rc=0; for x in $tg; do make -C "$t/$dir" "$@" $x > "$t/log" 2>&1 || { rc=1; tail -20 "$t/log"; echo "module_alone: $m: make $x FAILED"; }; done
[ $rc = 0 ] && echo "module_alone: $m ok (make $tg from git archive HEAD $dir shared)"
exit $rc
