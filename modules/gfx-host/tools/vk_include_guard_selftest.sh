#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/vk_include_guard_selftest.sh: tools/vk_include_guard.sh on a small made-up module tree (a temp dir, a git repo for
# the base step): clean pass, NEW (direct and through a header two levels down), STALE, GROWN, a rename, backend folders.
set -u
G=$(cd "$(dirname "$0")" && pwd)/vk_include_guard.sh
T=$(mktemp -d) || exit 2; trap 'rm -rf "$T"' EXIT
fails=0
ok() { echo "ok   $1"; }
bad() { echo "FAIL $1"; fails=$((fails + 1)); }
run() { ( cd "$T/m" && VK_GUARD_BASE=${BASEREF-} sh tools/vk_include_guard.sh ) > "$T/out" 2>&1; echo $?; }
mkdir -p "$T/m/tools" "$T/m/src/nvn/vulkan" "$T/m/src/api" "$T/m/include"
cp "$G" "$T/m/tools/"
cd "$T/m" || exit 2
printf '#include <vulkan/vulkan.h>\n' > src/nvn/vulkan/vk.h
printf '#include "vk.h"\n' > src/nvn/vulkan/exec.c
printf '#include "../nvn/vulkan/vk.h"\n' > src/api/api.h
printf '#include "api.h"\n' > src/api/create.c
printf '#include "nvn.h"\n' > src/nvn/objects.c
printf '#include <stdint.h>\n' > src/nvn/nvn.h
printf '#include <vulkan/vulkan.h>\n' > include/gfxhost_vulkan.h
printf '# list\nsrc/api/api.h\nsrc/api/create.c\n' > tools/vk_include_allow.txt
BASEREF=
[ "$(run)" = 0 ] && grep -q '5 file(s) see Vulkan: 3 backend, 2 listed' "$T/out" && ok "clean tree passes, backend folders and gfxhost_vulkan.h allowed" || bad "clean: $(cat "$T/out")"
printf '#include "regions.h"\n' > src/nvn/objects.c; printf '#include "vulkan/exec_int.h"\n' > src/nvn/regions.h
printf '#include "vk.h"\n' > src/nvn/vulkan/exec_int.h
[ "$(run)" = 1 ] && grep -q 'FAIL NEW src/nvn/objects.c' "$T/out" && grep -q 'FAIL NEW src/nvn/regions.h' "$T/out" && ok "NEW through two headers" || bad "new: $(cat "$T/out")"
printf '#include <stdint.h>\n' > src/nvn/regions.h
[ "$(run)" = 0 ] || bad "back to clean: $(cat "$T/out")"
printf '#include <stdint.h>\n' > src/api/create.c
[ "$(run)" = 1 ] && grep -q 'FAIL STALE src/api/create.c' "$T/out" && ok "STALE entry fails" || bad "stale: $(cat "$T/out")"
printf '# list\nsrc/api/api.h\n' > tools/vk_include_allow.txt
git init -q . && git add -A && git -c user.name=t -c user.email=t@t commit -qm base && git branch -q -f main
BASEREF=main
[ "$(run)" = 0 ] && grep -q 'base=main:1' "$T/out" && ok "base list read from main" || bad "base: $(cat "$T/out")"
printf '#include "api.h"\n' > src/api/xlat.c; printf 'src/api/api.h\nsrc/api/xlat.c\n' > tools/vk_include_allow.txt
[ "$(run)" = 1 ] && grep -q 'FAIL GROWN src/api/xlat.c' "$T/out" && ok "GROWN entry fails" || bad "grown: $(cat "$T/out")"
git mv src/api/api.h src/api/api2.h; printf '#include "api2.h"\n' > src/api/xlat.c; rm -f src/api/xlat.c
printf 'src/api/api2.h  # renamed from src/api/api.h\n' > tools/vk_include_allow.txt
[ "$(run)" = 0 ] && ok "a rename keeps its place" || bad "rename: $(cat "$T/out")"
BASEREF=
[ $fails = 0 ] && echo "vk_include_guard_selftest: ok" || echo "vk_include_guard_selftest: $fails failure(s)"
[ $fails = 0 ]
