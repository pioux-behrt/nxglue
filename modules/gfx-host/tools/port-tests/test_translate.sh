#!/bin/sh
# Fuzz test of src/nvn/maxwell/translate.c (see test_translate.c): MSL output identical to the translate.c of
# REF (default HEAD = self-compare; REF=<commit> for a differential), and with GLSL=1 every GLSL translation
# compiles (shaderc) and validates (SPIRV-Tools; needs their dev packages).
# usage: tools/port-tests/test_translate.sh [count] [seed] [mode msl|glsl|both]   (REF=, GLSL=1)
set -e
cd "$(dirname "$0")/../.."
MODE=${3:-msl}
if [ "${GLSL:-0}" = 1 ]; then
  exec make test-port-tools PT_COUNT="${1:-20000}" PT_SEED="${2:-1}" PT_MODE="${MODE:-both}" PT_REF="${REF:-HEAD}" \
    PT_DEFS=-DWITH_GLSL PT_LDLIBS="-lshaderc_shared -lSPIRV-Tools-shared"
fi
exec make test-port-tools PT_COUNT="${1:-20000}" PT_SEED="${2:-1}" PT_MODE=msl PT_REF="${REF:-HEAD}"
