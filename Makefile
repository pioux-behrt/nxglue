# nxglue: the framework monorepo. SPDX-License-Identifier: MIT
#   make               core + the three module libraries (each module builds alone too: make -C modules/<m>)
#   make core          core/build/libnxglue.a          make modules   gfx-host, sys-host, audio-host, input-host
#   make app [PORTS="a b"] [ARCH=] DEPS=<prefix>   the app: port units of ports/ (tools/ports/app.sh, ports-in-monorepo 9.1)
#   make app-stage APP_STAGE=<AppDir> [PKG_DEPS= PKG_ZIG=]   the app + its package AppDir (tools/ports/app.sh)
#   make rt            core/rt/build/libnxglue_rt.a (the runtime core; its targets run once core/rt/ exists)
#   make port          core/port/build/libnxglue_port.a (the port entry: the library main(), CONTRACTS core/port)
#   make test          core tests + each module's own test target (G0 of the gate runs the full module target lists)
#   make sdkbind       tools/sdkbind/build/sdkbind (the SDK bind plan tool; make test-sdkbind runs its tests)
#   make check         framework rules, no build: layers (tools/layers.tsv), deny patterns, licences, shared copies,
#                      versions, the guest-lifter manifest (tools/check.sh; one script, one PASS/FAIL line per rule)
#   make sdk TRIPLE=x86_64-linux|aarch64-linux DEPS=<prefix> OUT=<dir> [SYSROOT=<dir>] [TOOLBIN=<dir>] [SDK_LOCAL=1] [GLGEN=<dir>]
#                      the SDK bundle a port links instead of building the libraries (tools/sdk/mksdk.sh; owner 11-21)
#   make test-sdk      a native bundle in a scratch dir + the consumer smoke + the guard checks (tools/sdk/test_sdk.sh; needs DEPS)
#   make xos-win       the Windows compile ratchet: every library source for x86_64-windows-gnu (zig), baseline tools/xos/xos-win.baseline
#   make abi           the version / ABI / CONTRACTS table, read from the headers (nothing generated in git)
#   make module-alone M=<module>   build + test one module (gfx-host sys-host input-host guest-lifter) from `git archive HEAD <dir> shared` in a scratch dir
#   make check-alone   module-alone for every module, one PASS/FAIL/SKIP line each (the standalone guard; needs DEPS for gfx-host, python3 for the guest-lifter test drivers)
# Inputs (no defaults that name a machine): SDL3_PREFIX (include/SDL3, lib/libSDL3.so), DEPS (gfx-host's prefix: Vulkan
# headers + loader, VMA, SDL3, shaderc), CC. Passed through to every sub-make.
SDL3_PREFIX ?=
DEPS ?= $(SDL3_PREFIX)
MODULES := gfx-host sys-host audio-host input-host
PASS := $(if $(SDL3_PREFIX),SDL3_PREFIX=$(SDL3_PREFIX)) $(if $(DEPS),DEPS=$(DEPS))
RT := $(if $(wildcard core/rt/Makefile),rt)
PORTE := $(if $(wildcard core/port/Makefile),port)

all: core $(RT) $(PORTE) modules
core:
	$(MAKE) -C core $(PASS)
rt:
	$(MAKE) -C core/rt $(PASS)
port:
	$(MAKE) -C core/port $(PASS)
modules: $(MODULES)
gfx-host:
	$(MAKE) -C modules/gfx-host $(PASS) all
sys-host:
	$(MAKE) -C modules/sys-host $(PASS)
input-host:
	$(MAKE) -C modules/input-host $(PASS)
audio-host:
	$(MAKE) -C modules/audio-host $(PASS)

test: test-core $(addprefix test-,$(RT)) $(addprefix test-,$(PORTE)) $(addprefix test-,$(MODULES)) test-sdkbind test-sdkmap test-sdk-guard test-launcher test-linux-package $(if $(DEPS),test-sdk)
test-core:
	$(MAKE) -C core $(PASS) test
test-rt:
	$(MAKE) -C core/rt $(PASS) test
test-port:
	$(MAKE) -C core/port $(PASS) test
test-gfx-host:
	$(MAKE) -C modules/gfx-host $(PASS) test-core
test-sys-host:
	$(MAKE) -C modules/sys-host $(PASS) test
test-audio-host:
	$(MAKE) -C modules/audio-host $(PASS) test
test-input-host:
	$(MAKE) -C modules/input-host $(PASS) test
test-sdkmap:
	$(MAKE) -C tools/sdkmap test
test-linux-package:
	bash tools/linux/selftest.sh
test-sdk-guard:
	bash tools/sdk/verify_build_selftest.sh
test-launcher:
	bash tools/launcher/selftest.sh
# make launcher PROFILE=path/nxglue.profile TARGET=desktop|board|rocknix|batocera OUT=launcher.sh [GEN_ARGS="--kind test --gpu 'RX 6400'"]
# (the app package: make app-stage; a port has no Makefile, its unit builds from the SDK bundle's mk/nxglue-port.mk)
launcher:
	bash tools/launcher/gen-launcher.sh --profile $(PROFILE) --target $(TARGET) $(GEN_ARGS) -o $(OUT)
test-sdkbind:
	$(MAKE) -C tools/sdkbind test
sdkbind:
	$(MAKE) -C tools/sdkbind
test-guest-lifter:
	$(MAKE) -C modules/guest-lifter check

# SDK bundle (tools/sdk): TRIPLE OUT DEPS [SYSROOT TOOLBIN SDK_LOCAL GLGEN] go to mksdk.sh through the environment
sdk:
	@TRIPLE="$(TRIPLE)" OUT="$(OUT)" DEPS="$(DEPS)" SYSROOT="$(SYSROOT)" TOOLBIN="$(TOOLBIN)" SDK_LOCAL="$(SDK_LOCAL)" GLGEN="$(GLGEN)" bash tools/sdk/mksdk.sh
test-sdk:
	@DEPS="$(DEPS)" bash tools/sdk/test_sdk.sh

check:
	@sh tools/check.sh
# the port folder rules over every ports/<code>/ (tools/ports/ports-check.sh: files, boundary, deny, setenv, budget, ship;
# no build). The library never builds ports in all / test (ports-in-monorepo section 3).
# the app (ports-in-monorepo 9.1, U1 + U2): every ship port of ports/ship.tsv (or PORTS="a b") as port units, A64 and A32 alike
# in build/app/<arch>/bin/nxglue (owner 12-13), each unit's profile in build/app/<arch>/share/nxglue/ports/<code>/, from
# this tree's SDK bundle; app-stage also stages the package AppDir APP_STAGE (tools/ports/app.sh)
app:
	@PORTS="$(PORTS)" ARCH="$(ARCH)" APP_OS="$(APP_OS)" DEPS="$(DEPS)" NXGLUE_SDK="$(NXGLUE_SDK)" APP_B="$(APP_B)" bash tools/ports/app.sh
app-stage:
	@[ -n "$(APP_STAGE)" ] || { echo "make app-stage APP_STAGE=<AppDir> [PKG_DEPS=<prefix>] [PKG_ZIG=<dir>] [PKG_BUILDER=<dir>] (+ make app values)"; exit 2; }
	@PORTS="$(PORTS)" ARCH="$(ARCH)" APP_OS="$(APP_OS)" DEPS="$(DEPS)" NXGLUE_SDK="$(NXGLUE_SDK)" APP_B="$(APP_B)" APP_STAGE="$(APP_STAGE)" \
	  PKG_DEPS="$(PKG_DEPS)" PKG_ZIG="$(PKG_ZIG)" PKG_BUILDER="$(PKG_BUILDER)" bash tools/ports/app.sh
ports-check:
	@bash tools/ports/ports-check.sh $(P)
# the cross-OS compile ratchet (G0 row xos-win, windows-android plan 5.4): every library source compiles for x86_64-windows-gnu
# with the tree's zig except the files in tools/xos/xos-win.baseline, which may only shrink (XOS_BASE=<main's copy of it>);
# the core, core/rt, sys-host, input-host and audio-host archives build (tools/xos/xos-check.sh, scratch B build/xos-<target>)
xos-win:
	@bash tools/xos/xos-check.sh --target x86_64-windows-gnu --baseline tools/xos/xos-win.baseline $(if $(XOS_BASE),--base $(XOS_BASE))
	@bash modules/guest-lifter/tools/gamebuild/xos.sh   # (gamebuild + gbos: Windows x86_64 / aarch64, Android)
# G0 row xos-and (A1): the same ratchet for aarch64-linux-android.30 (the NDK sysroot slice at NXGLUE_ANDROID_SYSROOT,
# tools/ci/build-deps.sh --android), baseline tools/xos/xos-and.baseline
xos-and:
	@bash tools/xos/xos-check.sh --target aarch64-linux-android.30 --baseline tools/xos/xos-and.baseline $(if $(XOS_BASE),--base $(XOS_BASE))
abi:
	@sh tools/version_sync.sh --table
ALONE := gfx-host sys-host audio-host input-host guest-lifter
# the standalone guard : every module builds and tests alone. A module that cannot run here
# (module_alone exit 2: a declared external input is missing) is SKIP, and fails the guard only with ALONE_STRICT=1.
check-alone:
	@L=$${TMPDIR:-/tmp}/nxglue-check-alone.log; fails=0; for m in $(ALONE); do sh tools/module_alone.sh $$m $(PASS) > $$L 2>&1; rc=$$?; \
	  if [ $$rc = 0 ]; then echo "PASS alone $$m"; \
	  elif [ $$rc = 2 ] && [ "$(ALONE_STRICT)" != 1 ]; then echo "SKIP alone $$m: $$(tail -1 $$L)"; \
	  else tail -15 $$L | sed 's/^/  /'; echo "FAIL alone $$m"; fails=$$((fails + 1)); fi; done; \
	  [ $$fails = 0 ] && echo "make check-alone: ok" || { echo "make check-alone: $$fails module(s) failed"; exit 1; }
module-alone:
	@test -n "$(M)" || { echo "usage: make module-alone M=<module>"; exit 2; }
	@sh tools/module_alone.sh $(M) $(PASS)

.PHONY: app app-stage xos-win xos-and sdk test-sdk check-alone sdkbind test-sdkbind test-sdkmap all core rt modules $(MODULES) test test-core test-rt $(addprefix test-,$(MODULES)) test-guest-lifter check ports-check abi module-alone
