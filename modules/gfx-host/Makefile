# gfx-host: static libraries (README.md).
#   make example DEPS=<prefix>   build and run examples/minimal.c against libgfxhost.a alone (docs/STANDALONE.md)
#   make                      native (x86_64 or aarch64): build/<arch>/libgfxhost.a
#   make ARCH=aarch64 DEPS=<prefix with include/vk_mem_alloc.h, vulkan, SDL3...>   cross build for the boards
#   make $(B)/libgfxhost.a $(B)/libgfxhost_port.a   what a port links (the core entry and the port-side helpers)
# libgfxhost.a needs no --whole-archive: its entry points are in a generated name table (tools/gen_tables.sh,
# gfxhost_proc).
HOSTARCH := $(patsubst arm64,aarch64,$(shell uname -m))
ARCH     ?= $(HOSTARCH)
ifneq ($(ARCH),$(HOSTARCH))
CROSS    := --target=$(ARCH)-linux-gnu $(if $(SYSROOT),--sysroot=$(SYSROOT))
endif
include $(dir $(lastword $(MAKEFILE_LIST)))../../shared/toolchain.mk   # zig cc + gnu23 / c++23 (shared/toolchain.mk)
ifeq ($(NXGLUE_TOOLCHAIN),zig)
CROSS    :=   # (zig: -target in CC names the arch and the glibc floor; DEPS gives the target libraries)
endif
B        ?= build/$(ARCH)
# settings_desc.h + setdesc_conformance.h: the one copy (CONTRACTS.md 5); a build outside the monorepo sets it
SETDESC_INC ?= ../../shared/settings
# SHADER_SEED=<file>: optional, a port's list of shader variants to build ahead (the format of
# src/nvn/shader_prep.c's seed); without it the seed is empty. The library names no game.
SHADER_SEED ?=
ifeq ($(origin CC),default)
CC       := clang
endif
ifeq ($(origin CXX),default)
CXX      := clang++
endif
CC       := $(CC) $(CROSS)
CXX      := $(CXX) $(CROSS)
AR       ?= ar
DEPINC   := $(if $(DEPS),-I$(DEPS)/include)
comma    := ,
IMGUI    := third_party/imgui

INCS     := -Iinclude -I$(SETDESC_INC) -Isrc/nvn $(DEPINC) -I$(B)/inc -Ithird_party/smaa/Textures -I$(IMGUI) -I$(IMGUI)/backends
# Release floor (README): glibc 2.35 / GLIBCXX 3.4.30. src/glibc_floor.h keeps glibc 2.38+ headers from naming
# __isoc23_* symbols; make glibc-check checks the objects and the linked files against the FLOOR_ versions.
# Visibility: everything hidden but the GFXHOST_API calls (and the stage-A names), in the archives and the .so.
FLOOR_GLIBC   ?= 2.35
FLOOR_GLIBCXX ?= 3.4.30
FLOOR_CXXABI  ?= 1.3.13
LIBFLAGS := -fPIC -fvisibility=hidden -fno-semantic-interposition -include src/glibc_floor.h
CFLAGS   := $(CSTD) -O2 -g -fno-strict-aliasing -Wall -Wno-unused-function -Wno-format $(LIBFLAGS) $(INCS) \
            -ffile-prefix-map=$(CURDIR)=.
CXXFLAGS := -O2 -g $(CXXSTD) $(LIBFLAGS) $(INCS) -ffile-prefix-map=$(CURDIR)=. -Wno-format

CORE_SRC := $(wildcard src/nvn/*.c src/nvn/maxwell/*.c src/nvn/vulkan/*.c src/nvn/vulkan/*.cpp src/device/*.c src/device/vulkan/*.c src/capture/*.c src/pica/*.c src/pica/vulkan/*.c src/pica/vulkan/lib/*.c)
# the core entry's public names (include/gfxhost.h, gfxhost_entry.h, and the deprecated stage-A ones): libgfxhost.a only, not the core objects the B2 testing bridge links
ENTRY_SRC := src/nvn/entry/names.c
# the driver quirk table (src/device/quirks.tsv, CONTRACTS §1.2 "Driver quirks"): make settings regenerates its field
# list, its C rows and docs/QUIRKS.md; settings-check fails on a malformed row, a stale file, or a vendor / driver
# identity read outside src/device (tools/gen_quirks.sh check)
QUIRKS_TSV := src/device/quirks.tsv
QUIRKS_GEN := src/device/quirks_fields.h src/device/quirks_table.inc docs/QUIRKS.md
HDRS     := src/glibc_floor.h src/device/quirks_table.inc $(wildcard include/*.h src/capture/*.h src/capture/*.inc src/nvn/*.h src/nvn/*/*.h src/device/*.h src/pica/*.h src/pica/vulkan/*.h src/pica/shaders/*.h)
obj       = $(patsubst %,$(B)/obj/%.o,$(basename $(1)))
CORE_OBJ := $(call obj,$(CORE_SRC))
# Arm ASR (third_party/arm-asr, MIT, unmodified: PROVENANCE): the generic library's FSR2-derived core and its Vulkan
# backend, C++20, hidden like the rest. Its shaders are the library's prebuilt SPIR-V headers: no shader compiler and
# no Python run here. Only src/nvn/vulkan/upscaler_asr.cpp includes its headers (src/nvn/vulkan/upscaler.h is the C side).
ASR_DIR  := third_party/arm-asr
ASR_SRC  := $(addprefix $(ASR_DIR)/src/,components/fsr2/ffxm_fsr2.cpp shared/ffxm_assert.cpp shared/ffxm_object_management.cpp \
            backends/shared/ffxm_shader_blobs.cpp backends/shared/blob_accessors/ffxm_fsr2_shaderblobs.cpp \
            backends/vk/ffxm_vk.cpp backends/vk/ffxm_hash.cpp)
ASR_INCS := -I$(ASR_DIR) -I$(ASR_DIR)/include -I$(ASR_DIR)/include/host -I$(ASR_DIR)/include/host/backends/vk -I$(ASR_DIR)/include/gpu \
            -I$(ASR_DIR)/src/components -I$(ASR_DIR)/src/components/fsr2 -I$(ASR_DIR)/src/shared -I$(ASR_DIR)/src/backends/shared \
            -I$(ASR_DIR)/src/backends/shared/blob_accessors -I$(ASR_DIR)/src/backends/shared/blob_accessors/prebuilt_shaders \
            -I$(ASR_DIR)/src/backends/vk
ASR_OBJ  := $(call obj,$(ASR_SRC))
CORE_OBJ += $(ASR_OBJ)
$(ASR_OBJ): CXXFLAGS := -O2 -g -std=c++20 $(LIBFLAGS) $(DEPINC) $(ASR_INCS) -DFFXM_FSR -D_UNICODE -DUNICODE -include wchar.h -w \
                        -ffile-prefix-map=$(CURDIR)=.
# FSR 3.1.4 upscaler (third_party/fidelityfx-fsr3: AMD FidelityFX SDK v1.1.4, MIT, unmodified: PROVENANCE): the SDK's
# upscaler component, its shared code and its Vulkan backend, C++20, hidden like the rest; gfxhost/ffx_gfxhost_shims.h
# (force-included) has the C runtime calls the SDK uses outside its _WIN32 blocks. Its shaders are the permutation headers
# tools/ffxperm generated offline (gfxhost/permutations, committed; make ffxperm-check): no shader compiler and no
# Python here. Only src/nvn/vulkan/upscaler_fsr3.cpp includes its headers (upscaler.h is the C side).
FSR3_DIR  := third_party/fidelityfx-fsr3
FSR3_SRC  := $(addprefix $(FSR3_DIR)/sdk/src/,components/fsr3upscaler/ffx_fsr3upscaler.cpp shared/ffx_assert.cpp shared/ffx_message.cpp \
             shared/ffx_object_management.cpp shared/ffx_breadcrumbs_list.cpp backends/shared/ffx_shader_blobs.cpp \
             backends/shared/blob_accessors/ffx_fsr3upscaler_shaderblobs.cpp backends/vk/ffx_vk.cpp)
FSR3_INCS := -I$(FSR3_DIR)/sdk/include -I$(FSR3_DIR)/sdk/src/components -I$(FSR3_DIR)/sdk/src/components/fsr3upscaler -I$(FSR3_DIR)/sdk/src/shared \
             -I$(FSR3_DIR)/sdk/src/backends/shared -I$(FSR3_DIR)/sdk/src/backends/shared/blob_accessors -I$(FSR3_DIR)/gfxhost/permutations
FSR3_OBJ  := $(call obj,$(FSR3_SRC))
CORE_OBJ += $(FSR3_OBJ)
$(FSR3_OBJ): CXXFLAGS := -O2 -g -std=c++20 $(LIBFLAGS) $(DEPINC) $(FSR3_INCS) -DFFX_FSR3UPSCALER -include $(FSR3_DIR)/gfxhost/ffx_gfxhost_shims.h -w \
                         -ffile-prefix-map=$(CURDIR)=.
# The UI fonts (src/nvn/ui_font.c; SIL OFL 1.1, the texts in LICENSES/): embedded as C arrays by tools/bin2c (font census
# Q3). HOSTCC builds bin2c, which runs during the build (CC may be a cross compiler).
HOSTCC   ?= cc
UI_FONT_C   := $(B)/gen/ui_font_tiny5.c $(B)/gen/ui_font_inconsolata.c $(B)/gen/ui_font_barlow.c $(B)/gen/ui_font_m5x7.c $(B)/gen/ui_font_pixop16.c $(B)/gen/ui_font_barlow_med.c
UI_FONT_OBJ := $(patsubst $(B)/gen/%.c,$(B)/obj/gen/%.o,$(UI_FONT_C))
CORE_OBJ += $(UI_FONT_OBJ)
ENTRY_OBJ := $(call obj,$(ENTRY_SRC))
# the B2 library (below) and the port-side helpers LAS Recomp's host adapter also links
# the translator is built into the B2 library a second time, its globals renamed by
# src/api/xlat_shim.h; spv_post.c and spirv_varyings.c are shared like driver_env.c (one object, not the
# core's copy, in the testing archive)
B2LIB_SHARED := src/nvn/vulkan/driver_env.c src/nvn/vulkan/spv_post.c src/nvn/vulkan/spirv_varyings.c
B2LIB_SRC  := $(wildcard src/api/*.c src/device/*.c src/device/vulkan/*.c) $(B2LIB_SHARED) src/nvn/maxwell/translate.c
UTIL_SRC   := $(wildcard util/*.c)
B2LIB_HDRS := src/glibc_floor.h $(wildcard include/*.h src/api/*.h src/device/*.h src/nvn/maxwell/*.h src/nvn/vulkan/spv_post.h src/nvn/vulkan/spirv_varyings.h src/nvn/host.h util/*.h third_party/cwalk/*.h third_party/xxhash/*.h)
B2LIB_CFLAGS := $(CSTD) -O2 -g $(LIBFLAGS) -Wall -Wextra -Wno-missing-field-initializers -D_GNU_SOURCE -Iinclude -I$(SETDESC_INC) -Ithird_party/cwalk -Ithird_party/xxhash \
                $(DEPINC) -ffile-prefix-map=$(CURDIR)=.
b2obj       = $(patsubst %,$(B)/b2/$(1)/%.o,$(basename $(2)))
B2LIB_TOBJ := $(call b2obj,t,$(B2LIB_SRC) $(UTIL_SRC))
B2LIB_ROBJ := $(call b2obj,r,$(B2LIB_SRC) $(UTIL_SRC))
UTIL_OBJ   := $(call b2obj,r,$(UTIL_SRC))

# The build's version string (tools/build_id.sh): a stamp file that changes only when the string does, so a new
# commit rebuilds the two objects that print it and nothing else.
GFXHOST_BUILD_ID := $(shell sh tools/build_id.sh)
$(B)/build-id.stamp: FORCE
	@mkdir -p $(B); echo '$(GFXHOST_BUILD_ID)' | cmp -s - $@ || echo '$(GFXHOST_BUILD_ID)' > $@
$(foreach v,t r,$(B)/b2/$(v)/src/api/version.o): $(B)/build-id.stamp
$(foreach v,t r,$(B)/b2/$(v)/src/api/version.o): B2LIB_CFLAGS += -DGFXHOST__BUILD_ID='"$(GFXHOST_BUILD_ID)"'
$(B)/obj/src/capture/capture.o: $(B)/build-id.stamp
$(B)/bin2c: tools/bin2c.c
	@mkdir -p $(@D)
	$(HOSTCC) -O1 $< -o $@
$(B)/gen/ui_font_tiny5.c: third_party/fonts/Tiny5-Regular.ttf $(B)/bin2c
	@mkdir -p $(@D); $(B)/bin2c $< gfxhost__ui_font_tiny5 > $@
$(B)/gen/ui_font_inconsolata.c: third_party/fonts/Inconsolata-Medium.ttf $(B)/bin2c
	@mkdir -p $(@D); $(B)/bin2c $< gfxhost__ui_font_inconsolata > $@
$(B)/gen/ui_font_barlow.c: third_party/fonts/Barlow-Bold.ttf $(B)/bin2c
	@mkdir -p $(@D); $(B)/bin2c $< gfxhost__ui_font_barlow > $@
$(B)/gen/ui_font_barlow_med.c: third_party/fonts/Barlow-Medium.ttf $(B)/bin2c
	@mkdir -p $(@D); $(B)/bin2c $< gfxhost__ui_font_barlow_med > $@
$(B)/gen/ui_font_m5x7.c: third_party/fonts/m5x7.ttf $(B)/bin2c
	@mkdir -p $(@D); $(B)/bin2c $< gfxhost__ui_font_m5x7 > $@
$(B)/gen/ui_font_pixop16.c: third_party/fonts/PixelOperator.ttf $(B)/bin2c
	@mkdir -p $(@D); $(B)/bin2c $< gfxhost__ui_font_pixop16 > $@
# The UI string tables (UI i18n M1 step 5, src/nvn/i18n.c): tools/i18n_gen (HOSTCC, like bin2c) turns strings/*.tsv into
# $(B)/gen/i18n_tables.c at build time; no generated file is kept in git. The same tool is the tables' lint (i18n-check).
# sys-host's rows reach the player through this menu (its settings list), so its tables are merged in (one language = one table)
I18N_TSV := $(filter-out %/scan-ignore.tsv,$(wildcard strings/*.tsv ../sys-host/strings/*.tsv))
I18N_C   := $(B)/gen/i18n_tables.c
CORE_OBJ += $(B)/obj/gen/i18n_tables.o
$(B)/i18n_gen: tools/i18n_gen.c
	@mkdir -p $(@D)
	$(HOSTCC) -O1 $< -o $@
$(I18N_C): $(I18N_TSV) $(B)/i18n_gen
	@mkdir -p $(@D); $(B)/i18n_gen -o $@ $(I18N_TSV)
$(B)/obj/gen/i18n_tables.o: $(I18N_C) src/nvn/i18n.h
	@mkdir -p $(@D)
	$(CC) -O1 $(LIBFLAGS) -Isrc/nvn -c $< -o $@

$(B)/obj/gen/ui_font_%.o: $(B)/gen/ui_font_%.c
	@mkdir -p $(@D)
	$(CC) -O1 $(LIBFLAGS) -c $< -o $@
# make release-check TAG=vX.Y.Z: the tag matches include/gfxhost_next.h, HEAD is that tag, the tree is clean, and
# glibc-check passes (so build a release in the floor environment, tools/floor-env)
release-check: glibc-check
	@sh tools/build_id.sh --check-tag $(TAG)
version:
	@echo $(GFXHOST_BUILD_ID)
.PHONY: release-check version FORCE
FORCE:

TRANSLATOR_ID := $(shell cat src/nvn/maxwell/translate.c src/nvn/maxwell/shader.h | sha256sum | cut -c1-12)

all: $(B)/libgfxhost.a

# entry-point and reset tables from the core objects (gfxhost__p_*, gfxhost__reset_*)
$(B)/gen/tables.c: $(CORE_OBJ) tools/gen_tables.sh
	@mkdir -p $(dir $@)
	sh tools/gen_tables.sh core $(B)/gen $(CORE_OBJ)
$(B)/gen/procs.txt: $(B)/gen/tables.c
# NCE build-time artifact (aarch64 builds, next to procs.txt): the entry points whose code may run on a guest stack
# (tools/nvn_leaf_procs.sh, from the built archive). A port with NCE fast entries feeds it with procs.txt and
# tests/data/nvn_signatures.tsv to tools/gen_nce_adapters.sh. Nothing in the library reads it: no ABI.
OBJDUMP ?= llvm-objdump
$(B)/gen/procs-leaf.txt: $(B)/libgfxhost.a tools/nvn_leaf_procs.sh
	@mkdir -p $(dir $@)
	OBJDUMP=$(OBJDUMP) sh tools/nvn_leaf_procs.sh $< > $@.tmp && mv $@.tmp $@
ifeq ($(ARCH),aarch64)
all: $(B)/gen/procs-leaf.txt
endif
$(B)/obj/gen/tables.o: $(B)/gen/tables.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
$(B)/libgfxhost.a: $(CORE_OBJ) $(ENTRY_OBJ) $(B)/obj/gen/tables.o $(B)/b2/r/src/api/version.o | $(B)/settings.ok
	rm -f $@; $(AR) rcs $@ $^
# Optional: libgfxhost.so.0 from the same objects, exporting only the public gfxhost_ names (tools/libgfxhost.map);
# symcheck --dynamic holds its export list to the stage-A names and gfxhost_version_string, as libgfxhost.a has them.
# The port symbols the core still calls stay undefined: the executable exports them (-rdynamic).
SO_LDLIBS ?= $(if $(DEPS),-L$(DEPS)/lib) -lSDL3 -lvulkan -lshaderc_shared -lstdc++ -lpthread -lm
$(B)/libgfxhost.so.0: $(CORE_OBJ) $(ENTRY_OBJ) $(B)/obj/gen/tables.o $(B)/b2/r/src/api/version.o tools/libgfxhost.map \
                      $(B)/libgfxhost.a | $(B)/settings.ok
	$(CC) -shared -Wl,-soname,libgfxhost.so.0 -Wl,--version-script=tools/libgfxhost.map -Wl,--as-needed \
	  -o $@ $(filter %.o,$^) $(SO_LDLIBS)
	@sh tools/symcheck.sh $@ --dynamic --strict --like $(B)/libgfxhost.a --api include/gfxhost_next.h \
	  --decl include/gfxhost.h include/gfxhost_entry.h include/gfxhost_menu.h include/gfxhost_settings.h include/gfxhost_setup.h include/gfxhost_toast.h include/gfxhost_hud.h include/gfxhost_text.h include/gfxhost_picker.h include/gfxhost_drs.h include/gfxhost_passes.h include/gfxhost_screen.h \
	  include/gfxhost_vk_external.h include/gfxhost_rt.h include/gfxhost_sense.h > /dev/null
shared: $(B)/libgfxhost.so.0
.PHONY: shared
# A port on the core entry (include/gfxhost.h, gfxhost_entry.h) links libgfxhost.a and this: the port-side helpers
# (gfxhost_util, gfxhost_font) and the error text they set (gfxhost_last_error). libgfxhost_util.a (below) is the same
# helpers without the error text, for a build that also links libgfxhost_b2.a, which has it.
$(B)/libgfxhost_port.a: $(UTIL_OBJ) $(B)/b2/r/src/api/errors.o | $(B)/settings.ok
	rm -f $@; $(AR) rcs $@ $^

$(B)/obj/%.o: %.c $(HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
# bcdec (third_party/bcdec, unmodified) sign-extends signed BC4 / BC5 endpoints through plain char casts: plain char is
# unsigned on aarch64, which turned signed normal maps into noise there (Dragon Q6A, NXGLUE_BC_DECODE=force). Its object
# is built with signed char everywhere; t_core_texdec builds its harness with unsigned char to keep that tested on x86.
TEXDEC_CFLAGS := -fsigned-char
$(B)/obj/src/nvn/texdec.o: CFLAGS += $(TEXDEC_CFLAGS)
# the shader index's zstd decoder (src/nvn/zstd_dec.c): the vendored libzstd 1.5.7 decompress side (shared/third_party/zstd, one copy in
# the tree, BSD-3-Clause, unmodified), upstream C with its own warnings, every external name renamed to gfxhost__z_*
# (src/nvn/zstd_names.h) so it links next to sys-host's copy. After a libzstd update: make zstd-names
ZSTD_DIR ?= ../../shared/third_party/zstd
ZSTD_CFLAGS = -std=c11 -O2 -g -w $(LIBFLAGS) -I$(ZSTD_DIR) -I$(ZSTD_DIR)/common -Isrc/nvn -ffile-prefix-map=$(CURDIR)=.
$(B)/obj/src/nvn/zstd_dec.o: CFLAGS = $(ZSTD_CFLAGS)
$(B)/obj/src/nvn/zstd_dec.o: $(wildcard $(ZSTD_DIR)/*.h $(ZSTD_DIR)/*/*.h $(ZSTD_DIR)/*/*.c)
NM ?= nm
zstd-names:
	@mkdir -p $(B)/zn
	$(CC) $(ZSTD_CFLAGS) -DGFXHOST_ZSTD_NO_RENAME -c src/nvn/zstd_dec.c -o $(B)/zn/zstd_dec0.o
	NM=$(NM) sh tools/zstd_names.sh $(B)/zn/zstd_dec0.o > src/nvn/zstd_names.h
.PHONY: zstd-names
# (t_core_zstdindex) no decoder name is left unrenamed: gfx-host's copy and sys-host's link into one program
$(B)/zstd-names.ok: $(B)/obj/src/nvn/zstd_dec.o
	@left=$$($(NM) -g --defined-only $< | awk '{print $$NF}' | grep -v '^gfxhost__'); \
	  if [ -n "$$left" ]; then echo "zstd_dec.o: names not renamed (make zstd-names): $$left"; exit 1; fi; touch $@
# the temporal upscaler's Arm ASR backend (CONTRACTS 1.38): the one file that sees ASR's headers, built as they are
$(B)/obj/src/nvn/vulkan/upscaler_asr.o: CXXFLAGS := -O2 -g -std=c++20 $(LIBFLAGS) $(INCS) $(ASR_INCS) -DFFXM_FSR -include wchar.h \
                                                    -ffile-prefix-map=$(CURDIR)=. -Wno-format
# the temporal upscaler's FSR 3.1 backend (CONTRACTS 1.38): the one file that sees the FidelityFX SDK's headers
$(B)/obj/src/nvn/vulkan/upscaler_fsr3.o: CXXFLAGS := -O2 -g -std=c++20 $(LIBFLAGS) $(INCS) $(FSR3_INCS) -include $(FSR3_DIR)/gfxhost/ffx_gfxhost_shims.h \
                                                     -ffile-prefix-map=$(CURDIR)=. -Wno-format
$(B)/obj/%.o: %.cpp $(HDRS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

# generated includes (as LAS Recomp's Makefile makes them)
$(B)/inc/smaa_hlsl.inc: third_party/smaa/SMAA.hlsl
	@mkdir -p $(dir $@)
	LC_ALL=C tr -d '\r' < $< | LC_ALL=C tr '\200-\377' '?' | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/\\n"/' > $@
# the optional variant seed: the port's list (SHADER_SEED), else empty
SEED     := $(wildcard $(SHADER_SEED))
$(B)/inc/shader_variants.inc: $(SEED)
	@mkdir -p $(dir $@)
	$(if $(SEED),(LC_ALL=C tr -d '\r' < $< | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/\\n"/'; echo '""') > $@,echo '""' > $@)
$(B)/obj/src/nvn/smaa_data.o: $(B)/inc/smaa_hlsl.inc
# SGSR2 (third_party/sgsr2, BSD-3-Clause; the patched shaders of gfxhost/): GLSL text for upscaler_sgsr2.c, compiled at
# run time by the library's GLSL compiler (shaders.c), as the FSR 1 passes. No shader compiler or Python at build time.
$(B)/inc/sgsr2_%_frag.inc: third_party/sgsr2/gfxhost/sgsr2_%.frag
	@mkdir -p $(dir $@)
	LC_ALL=C tr -d '\r' < $< | LC_ALL=C tr '\200-\377' '?' | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/\\n"/' > $@
$(B)/obj/src/nvn/vulkan/upscaler_sgsr2.o: $(B)/inc/sgsr2_convert_frag.inc $(B)/inc/sgsr2_upscale_frag.inc
# XeGTAO (third_party/xegtao, MIT; our fragment-pass port in gfxhost/): GLSL text for exec_ao.c, compiled at run time as above.
$(B)/inc/xegtao_ao_frag.inc: third_party/xegtao/gfxhost/xegtao_ao.frag
	@mkdir -p $(dir $@)
	LC_ALL=C tr -d '\r' < $< | LC_ALL=C tr '\200-\377' '?' | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/\\n"/' > $@
$(B)/obj/src/nvn/vulkan/exec_ao.o: $(B)/inc/xegtao_ao_frag.inc
# GSR 1 (third_party/gsr1, BSD-3-Clause) and the deband pass (third_party/deband, MIT): the patched shaders of gfxhost/
# as GLSL text for shaders.c (post passes "gsr1.frag", "deband.frag"), compiled at run time like the FSR 1 passes
$(B)/inc/gsr1_frag.inc: third_party/gsr1/gfxhost/gsr1.frag
	@mkdir -p $(dir $@)
	LC_ALL=C tr -d '\r' < $< | LC_ALL=C tr '\200-\377' '?' | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/\\n"/' > $@
$(B)/inc/deband_frag.inc: third_party/deband/gfxhost/deband.frag
	@mkdir -p $(dir $@)
	LC_ALL=C tr -d '\r' < $< | LC_ALL=C tr '\200-\377' '?' | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/\\n"/' > $@
$(B)/obj/src/nvn/vulkan/shaders.o: $(B)/inc/gsr1_frag.inc $(B)/inc/deband_frag.inc
$(B)/obj/src/nvn/shader_prep.o: $(B)/inc/shader_variants.inc
$(B)/obj/src/nvn/shader_prep.o: CFLAGS += -DSHADER_TRANSLATOR_ID='"$(TRANSLATOR_ID)"'

# glibc-check: the release floor. The archives may not name a glibc >2.35 call (__isoc23_*, strlcpy, arc4random, ...);
# libgfxhost.so.0, the capture tools and the test binaries already built (and GLIBC_CHECK_ELF) may not need a GLIBC_,
# GLIBCXX_ or CXXABI_ version above FLOOR_*. A newer glibc can version an old call anew (fmod@GLIBC_2.38), so link
# releases in the floor environment (tools/floor-env).
GLIBC_CHECK_A   := $(B)/libgfxhost.a $(B)/libgfxhost_b2.a $(B)/libgfxhost_util.a
GLIBC_CHECK_ELF ?=
glibc-check: $(GLIBC_CHECK_A) $(B)/libgfxhost.so.0
	@sh tools/glibc_check.sh --glibc $(FLOOR_GLIBC) --glibcxx $(FLOOR_GLIBCXX) --cxxabi $(FLOOR_CXXABI) \
	  --objects $(GLIBC_CHECK_A) --elf $(B)/libgfxhost.so.0 \
	  $(wildcard $(B)/capture $(B)/test-core build/test-b2 build/test-b2-lib) $(GLIBC_CHECK_ELF)
.PHONY: glibc-check

# What the libraries still need from the port: undefined symbols that neither library defines (the M1 work list).
symcheck: $(B)/libgfxhost.a
	tools/symcheck.sh $(B)/libgfxhost.a $(SYMCHECK_FLAGS) > $(B)/symcheck.txt

.PHONY: hash-vectors nvn-signatures symcheck

# The core alone: what libgfxhost.a needs that it doesn't define, minus libc / Vulkan / C++ runtime / shaderc (and the
# SPIRV-Tools optimizer API libshaderc_shared exports)
# (goal: nothing else)
coupling-core: $(B)/libgfxhost.a
	@nm $< 2>/dev/null | awk '$$1=="U"{u[$$2]=1} NF==3 && $$2~/[TDBRtdbrVWC]/{d[$$3]=1} END{for(s in u) if(!(s in d)) print s}' | \
	  grep -vE '^(vk|Vk|vma|_Z|__|_Unwind|_GLOBAL_|_Exit|_exit|shaderc_|spvOptimizer|spvBinaryDestroy|pthread_|str|mem|f?printf|s?n?printf|v?f?printf|vsnprintf|malloc|calloc|realloc|free|aligned_alloc|abort|atexit|exit|getenv|qsort|sqrt|lround|lroundf|round|floor|ceil|clock_gettime|clock_nanosleep|nanosleep|usleep|sleep|sysconf|stat|access|open|close|opendir|readdir|closedir|mkdir|unlink|remove|rename|fopen|fclose|fread|fwrite|fseek|ftell|fflush|fgets|fputs|fputc|stderr|stdout|mmap|munmap|madvise|bcmp|getpid|link|write|read|open_memstream|environ|gmtime|time|setvbuf|process_vm_readv)' | sort > $(B)/coupling-core.txt
	@wc -l < $(B)/coupling-core.txt | xargs echo "core symbols still needed from the port:"; echo "(list: $(B)/coupling-core.txt)"

# The draft target API (include/gfxhost_next.h + gfxhost_vulkan.h): tools/abi_check.sh compiles tests/abi as C11
# and C++17 with each compiler found (clang from PATH or /usr/lib/llvm-18/bin; absent ones are skipped), for LP64
# and, with arm-linux-gnueabihf-gcc, ILP32, against the generated layout asserts; lane_mismatch.c must fail with
# the lane diagnostic. With clang it also syntax-checks the headers for Windows (MSVC ABI), Apple arm64 and Android
# (freestanding, no SDK). abi-layout regenerates the layout asserts (an intended ABI change only).
abi-check:
	@DEPINC="$(DEPINC)" tools/abi_check.sh

abi-layout:
	tools/abi_layout.sh
# test data generated from our own code and synthetic inputs (CONTRACTS §5.2, §8); abi-check compares both
hash-vectors:
	mkdir -p $(B) && $(CC) $(CSTD) -O1 -Ithird_party/xxhash tools/hashvec.c -o $(B)/hashvec && $(B)/hashvec > tests/data/hash_vectors.tsv
nvn-signatures:
	python3 tools/gen_nvn_signatures.py src > tests/data/nvn_signatures.tsv
	python3 tools/gen_a32_thunks.py tests/data/nvn_signatures.tsv > include/gfxhost_a32_sigs.h

clean:
	rm -rf build

.PHONY: all clean coupling-core abi-check abi-layout

# CI device profiles (CONTRACTS §4): the Profiles layer reports a profile's capabilities even where lavapipe lacks
# them, so CI loads each tests/profiles device profile intersected with lavapipe's own (lavapipe-host.json).
# profiles-ci writes build/profiles-ci/<name>.json; profiles-check runs tools/profile_probe under the layer with
# each one and checks extensions, BC / ETC2 / ASTC and two limits against both sources.
PROFILES_HOST  ?= tests/profiles/lavapipe-host.json
PROFILES_OUT   ?= build/profiles-ci
PROFILES_LAYER ?= $(HOME)/vkprofiles/share/vulkan/explicit_layer.d
PROFILES_ICD   ?= /usr/share/vulkan/icd.d/lvp_icd.json
VK_XML         ?=
PROFILES_CC    ?= $(CC)
PROFILES_SRC   := $(filter-out $(PROFILES_HOST),$(wildcard tests/profiles/*.json))
PROFILES_CI    := $(patsubst tests/profiles/%.json,$(PROFILES_OUT)/%.json,$(PROFILES_SRC))

$(PROFILES_OUT)/%.json: tests/profiles/%.json $(PROFILES_HOST) tools/profile_intersect.py
	python3 tools/profile_intersect.py $< $(PROFILES_HOST) -o $@ $(if $(VK_XML),--vkxml $(VK_XML))

profiles-ci: $(PROFILES_CI)

$(PROFILES_OUT)/profile_probe: tools/profile_probe.c
	@mkdir -p $(@D)
	$(PROFILES_CC) $(CSTD) -O1 -Wall -Wextra -Werror $(DEPINC) $< -o $@ $(if $(DEPS),-L$(DEPS)/lib -Wl$(BRIDGE_COMMA)-rpath$(BRIDGE_COMMA)$(DEPS)/lib) -lvulkan

profiles-check: $(PROFILES_CI) $(PROFILES_OUT)/profile_probe
	python3 tools/profiles_check.py $(PROFILES_OUT)/profile_probe tests/profiles $(PROFILES_HOST) $(PROFILES_OUT) \
	  $(PROFILES_LAYER) $(PROFILES_ICD)

.PHONY: profiles-ci profiles-check

# ---- B2 (CONTRACTS §1.12): the gfxhost_next.h library, built from src/api/ + src/device/ + the driver-env key. It
# doesn't link the stage-A core (src/nvn/), so it is its own archive and libgfxhost.a is unchanged. libgfxhost_util.a is the port-side helper library (gfxhost_util.h).
#   make b2-lib        build/<arch>/libgfxhost_b2.a, libgfxhost_b2_testing.a (GFXHOST_TESTING), libgfxhost_util.a
#   make test-b2-lib   the B2 contract tests against the library (make test-b2 still runs them on the stub)
$(B)/b2/t/%.o: %.c $(B2LIB_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(B2LIB_CFLAGS) -DGFXHOST_TESTING=1 -c $< -o $@
# the translator's copy and its host services: the shim in front; the translator's own warnings as in the core
$(foreach v,t r,$(B)/b2/$(v)/src/nvn/maxwell/translate.o $(B)/b2/$(v)/src/api/xlat_host.o): B2LIB_CFLAGS += -include src/api/xlat_shim.h -w
$(foreach v,t r,$(B)/b2/$(v)/src/api/xlat.o): B2LIB_CFLAGS += -DSHADER_TRANSLATOR_ID='"$(TRANSLATOR_ID)"'
$(B)/b2/r/%.o: %.c $(B2LIB_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(B2LIB_CFLAGS) -c $< -o $@
# The C0 core bridge (removed by M1b): the testing library also holds the stage-A core's
# objects (without the shared src/device/ setup and the driver-env key, which the B2 objects already have, and
# without the stage-A names, src/nvn/stage_a/), its entry-point table, the bridge's core half and the null port
# (its window). So linking it needs DEPS (vk_mem_alloc.h, SDL3)
# and BRIDGE_LDLIBS. The release libgfxhost_b2.a has none of it (make nm-check).
BRIDGE_OBJ := $(filter-out $(call obj,$(wildcard src/device/*.c src/device/vulkan/*.c) $(B2LIB_SHARED)),$(CORE_OBJ)) \
              $(B)/obj/gen/tables.o $(B)/obj/src/bridge/core.o $(B)/capture/null_port.o
BRIDGE_COMMA := ,
BRIDGE_LDLIBS ?= $(if $(DEPS),-L$(DEPS)/lib -Wl$(BRIDGE_COMMA)-rpath$(BRIDGE_COMMA)$(DEPS)/lib) -lSDL3 -lvulkan -lshaderc_shared -lstdc++ -lpthread -lm
$(B)/obj/src/bridge/core.o: src/bridge/core.c src/bridge/bridge.h $(HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
$(B)/b2/t/src/api/bridge.o: src/bridge/bridge.h
# the B2 objects alone, for symcheck --strict (the core's objects have unprefixed globals until M1b)
$(B)/b2/libgfxhost_b2_testing_api.a: $(B2LIB_TOBJ)
	rm -f $@; $(AR) rcs $@ $^
$(B)/libgfxhost_b2_testing.a: $(B2LIB_TOBJ) $(BRIDGE_OBJ)
	rm -f $@; $(AR) rcs $@ $^
$(B)/libgfxhost_b2.a: $(B2LIB_ROBJ) | $(B)/settings.ok
	rm -f $@; $(AR) rcs $@ $^
$(B)/libgfxhost_util.a: $(UTIL_OBJ) | $(B)/settings.ok
	rm -f $@; $(AR) rcs $@ $^
# symcheck: no unprefixed global, and the public (gfxhost_*) symbols are exactly the headers' GFXHOST_API functions
b2-lib: $(B)/libgfxhost_b2.a $(B)/libgfxhost_b2_testing.a $(B)/b2/libgfxhost_b2_testing_api.a $(B)/libgfxhost_util.a
	@sh tools/symcheck.sh $(B)/libgfxhost_b2.a --strict --api include/gfxhost_next.h include/gfxhost_vulkan.h include/gfxhost_util.h include/gfxhost_font.h \
	  --complete > /dev/null
	@sh tools/symcheck.sh $(B)/b2/libgfxhost_b2_testing_api.a --strict --api include/gfxhost_next.h include/gfxhost_vulkan.h include/gfxhost_util.h include/gfxhost_font.h \
	  include/gfxhost_testing.h --complete > /dev/null
	@sh tools/symcheck.sh $(B)/libgfxhost_b2_testing.a --api include/gfxhost_next.h include/gfxhost_vulkan.h include/gfxhost_util.h include/gfxhost_font.h \
	  include/gfxhost_testing.h --complete --decl include/gfxhost_menu.h include/gfxhost_settings.h include/gfxhost_setup.h include/gfxhost_toast.h include/gfxhost_hud.h include/gfxhost_text.h include/gfxhost_picker.h include/gfxhost_drs.h include/gfxhost_passes.h include/gfxhost_screen.h \
	  include/gfxhost_vk_external.h include/gfxhost_rt.h include/gfxhost_sense.h include/gfxhost_pica.h include/private/gfxhost_entry_private.h > /dev/null 2>$(B)/b2/symcheck-testing.txt || { cat $(B)/b2/symcheck-testing.txt; exit 1; }
	@sh tools/symcheck.sh $(B)/libgfxhost_util.a --strict --api include/gfxhost_util.h include/gfxhost_font.h --complete > /dev/null
	@sh tools/nmcheck.sh $(B)/libgfxhost_b2.a $(B)/libgfxhost_util.a > /dev/null || sh tools/nmcheck.sh $(B)/libgfxhost_b2.a $(B)/libgfxhost_util.a
# nm-check (F5.10, N7.4): the release archives import no exit, abort, atexit or signal call (also part of b2-lib)
nm-check: $(B)/libgfxhost_b2.a $(B)/libgfxhost_util.a
	@sh tools/nmcheck.sh $^

B2_LIB_OUT ?= build/test-b2-lib
# the library's white-box tests (tests/b2lib), run with the contract tests
B2_LIB_INAMES := $(basename $(notdir $(wildcard tests/b2lib/t_*.c)))
test-b2-lib: b2-lib
	rm -f $(foreach c,$(B2_COMPILERS),$(addprefix $(B2_LIB_OUT)/$(c)/,$(B2_NAMES) $(B2_LIB_INAMES)))
	B2_OUT=$(B2_LIB_OUT) $(MAKE) --no-print-directory test-b2 B2_OUT=$(B2_LIB_OUT) B2_INTERNAL=1 \
	  B2_LIB=$(CURDIR)/$(B)/libgfxhost_b2_testing.a B2_LIB_RELEASE=$(CURDIR)/$(B)/libgfxhost_b2.a B2_LDLIBS="$(BRIDGE_LDLIBS)"

.PHONY: b2-lib test-b2-lib nm-check

# make test-core: white-box tests of the core that need no GPU and no port (tests/core): the translator and the
# core's default host
CORE_TESTS := t_core_assetline t_core_scalebytes t_core_variantlist t_core_shaderguard t_core_zstdindex t_core_gzindex t_core_codestore t_core_keytab t_core_xlat t_core_devinfo t_core_hud t_core_menu t_core_text t_core_menu_textedit t_core_picker t_core_resline t_core_texdec t_core_gpusel t_core_texlinear t_core_texlayout \
              t_core_settings t_core_settinginfo t_core_menu_settings t_core_sph t_core_f16rtz t_core_s2r t_core_i2f t_core_shfl t_core_setup t_core_drvconst t_core_joblane t_core_poolquit t_core_pcachetag t_core_fpstarget t_core_adaptive \
              t_core_dmaheap t_core_vrr t_core_toast t_core_chg t_core_regions t_core_quit t_core_apiver t_core_handlearms t_core_passrules t_core_screen t_core_devmem t_core_texdecpool t_core_resmodel \
              t_core_entry t_core_catchup t_core_xfb t_core_hudlayers t_core_display t_core_vkcaps t_core_perfhold t_core_fg t_core_envbool t_core_drawhist t_core_velocity t_core_utf8 t_core_fontcov t_core_i18n t_core_valuefit t_core_hdr t_core_hdrcal t_core_upscaler t_core_split t_core_fsr3perm t_core_quirks t_core_rt t_core_ao t_core_flowstack t_core_stereo t_core_settings_nostereo t_core_scaledstore t_core_scaledcoords t_core_sense t_core_aspect t_core_screens t_core_drswatch t_core_frameaudit t_core_pica t_core_bluenoise
# LASRecomp's three core tests, moved here (M1b row T): blocks of src/nvn extracted by their markers, built with stubs
CORE_PY_TESTS := test_quality_knobs test_vulkan_validation test_vulkan_sync_errors test_vulkan_overlap test_vulkan_feedback test_sampler_copies test_vulkan_copy_sync test_vulkan_overlap_safety test_vulkan_inplace_guard test_vulkan_verify_dmaheap
CORE_TEST_SRC := src/nvn/maxwell/translate.c src/nvn/host.c tools/tables_none.c src/nvn/hud_text.c src/nvn/menu.c src/nvn/menu_layout.c src/nvn/output_scale.c src/nvn/drs_watch.c \
                 src/nvn/settings_video.c src/nvn/fps_target.c src/nvn/adaptive.c src/nvn/vrr.c src/nvn/toast.c src/nvn/res_model.c src/nvn/game_size.c \
                 src/nvn/hud_layers.c src/nvn/hud_lines.c src/nvn/text.c src/nvn/picker.c src/nvn/display_line.c src/nvn/ui_font.c src/nvn/fg.c src/nvn/i18n.c $(UI_FONT_C) $(I18N_C) \
                 src/nvn/hdr_cal.c src/device/hdr_out.c src/device/hdr_store.c src/nvn/temporal.c src/nvn/rt.c src/nvn/sense.c src/nvn/aspect_layout.c src/nvn/ext_screens.c src/nvn/screen_layout.c
test-core: vk-include-check test-port-tools $(addprefix $(B)/test-core/,$(CORE_TESTS)) test-nce-tools test-pica-sh-gpu test-pica-vk-gpu test-pica-replay
	@for t in $(CORE_TESTS); do $(B)/test-core/$$t || exit 1; done
	@for t in $(CORE_PY_TESTS); do CC="$(CC) $(DEPINC)" python3 tests/core/$$t.py > $(B)/test-core/$$t.log 2>&1 || { tail -20 $(B)/test-core/$$t.log; exit 1; }; grep ^PASS $(B)/test-core/$$t.log; done
$(B)/test-core/%: tests/core/%.c $(CORE_TEST_SRC) src/nvn/fg.h src/nvn/maxwell/shader.h include/gfxhost_next.h include/gfxhost_entry.h \
                  src/nvn/settings_items.inc src/nvn/presets.inc $(SETDESC_INC)/settings_desc.h include/gfxhost_settings.h
	@mkdir -p $(dir $@)
	$(CC) -O1 -g -Wall -Wno-unused-function -Iinclude -I$(SETDESC_INC) -Isrc/nvn -Isrc/nvn/maxwell $(DEPINC) $< $(CORE_TEST_SRC) -o $@ -lpthread -lm
# t_core_fsr3perm (FSR 3.1 S1): the permutation keys gfx-host's contexts make find generated blobs (tests/core, C++, no GPU)
$(B)/test-core/t_core_fsr3perm: tests/core/t_core_fsr3perm.cpp $(FSR3_DIR)/sdk/src/backends/shared/ffx_shader_blobs.cpp \
                                $(FSR3_DIR)/sdk/src/backends/shared/blob_accessors/ffx_fsr3upscaler_shaderblobs.cpp $(FSR3_DIR)/sdk/src/shared/ffx_assert.cpp $(FSR3_DIR)/sdk/src/shared/ffx_message.cpp $(wildcard $(FSR3_DIR)/gfxhost/permutations/*.h)
	@mkdir -p $(dir $@)
	$(CXX) -O1 -g -std=c++20 $(DEPINC) $(FSR3_INCS) -DFFX_FSR3UPSCALER -include $(FSR3_DIR)/gfxhost/ffx_gfxhost_shims.h -w $(filter %.cpp,$^) -o $@
# t_core_i18n: the run-time lookup and formatter, on the tests' own tables (tests/i18n: en + the pseudo-language xx)
$(B)/test-core/i18n_test_tables.c: tests/i18n/en.tsv tests/i18n/xx.tsv $(B)/i18n_gen
	@mkdir -p $(@D); $(B)/i18n_gen -o $@ tests/i18n/en.tsv tests/i18n/xx.tsv
$(B)/test-core/t_core_i18n: tests/core/t_core_i18n.c src/nvn/i18n.c src/nvn/i18n.h $(B)/test-core/i18n_test_tables.c
	@mkdir -p $(dir $@)
	$(CC) -O1 -g -Wall -Isrc/nvn $< src/nvn/i18n.c $(B)/test-core/i18n_test_tables.c -o $@

# tools/fsdepth_census: the depth-writing fragment shaders of a shader dump (<dir>/*.fs.nvsh) and the translator's
# depth class for each (no GPU): make fsdepth-census, then $(B)/fsdepth_census [-a] [-g <fs hash>] <dir>
fsdepth-census: $(B)/fsdepth_census
$(B)/fsdepth_census: tools/fsdepth_census.c $(CORE_TEST_SRC) src/nvn/maxwell/shader.h
	@mkdir -p $(dir $@)
	$(CC) -O1 -g -Wall -Wno-unused-function -Iinclude -I$(SETDESC_INC) -Isrc/nvn -Isrc/nvn/maxwell $(DEPINC) $< $(CORE_TEST_SRC) -o $@ -lpthread -lm
.PHONY: fsdepth-census
# tools/sust_census: the compute shaders of a shader dump that store to storage images, and the shape of their store
# coordinates (research/scaled-coords-20261202.md; no GPU): make sust-census, then $(B)/sust_census [-a] [-g <cs hash>] <dir>
sust-census: $(B)/sust_census
$(B)/sust_census: tools/sust_census.c $(CORE_TEST_SRC) src/nvn/maxwell/shader.h
	@mkdir -p $(dir $@)
	$(CC) -O1 -g -Wall -Wno-unused-function -Iinclude -I$(SETDESC_INC) -Isrc/nvn -Isrc/nvn/maxwell $(DEPINC) $< $(CORE_TEST_SRC) -o $@ -lpthread -lm
.PHONY: sust-census
# tools/vspos_census: which vertex shaders of a shader dump have a position slice computable from constant buffers and
# vertex inputs (research/mv-hook-design-20261121.md 3.1; no GPU): make vspos-census, then $(B)/vspos_census [-v] [-g <hash>] <dir>
vspos-census: $(B)/vspos_census
$(B)/vspos_census: tools/vspos_census.c $(CORE_TEST_SRC) src/nvn/maxwell/shader.h
	@mkdir -p $(dir $@)
	$(CC) -O2 -g -Wall -Wno-unused-function -Iinclude -I$(SETDESC_INC) -Isrc/nvn -Isrc/nvn/maxwell $(DEPINC) $< $(CORE_TEST_SRC) -o $@ -lpthread -lm
.PHONY: vspos-census
# tools/vrr_probe: what VRR detection reads on this machine (src/nvn/vrr.c alone; read-only DRM ioctls)
vrr-probe: $(B)/vrr_probe
$(B)/vrr_probe: tools/vrr_probe.c src/nvn/vrr.c src/nvn/vrr.h
	@mkdir -p $(dir $@)
	$(CC) -O2 -Wall -Wextra -Isrc/nvn tools/vrr_probe.c src/nvn/vrr.c -o $@ -lm
.PHONY: vrr-probe
$(B)/test-core/t_core_keytab: src/nvn/vulkan/keytab.h  # (the object caches: header-only)
$(B)/test-core/t_core_joblane: src/nvn/vulkan/joblane.h  # (the worker pool lanes: header-only)
$(B)/test-core/t_core_poolquit: src/nvn/vulkan/poolquit.h src/nvn/vulkan/joblane.h  # (quitting with builds in flight: header-only, real threads)
$(B)/test-core/t_core_pcachetag: src/nvn/vulkan/pcache_tag.h  # (the pipeline cache tag and cap: header-only)
$(B)/test-core/t_core_codestore: src/nvn/shader_code.h  # (the player's shader code store, its file format: header-only)
$(B)/test-core/t_core_dmaheap: src/nvn/dmah.h src/nvn/dmah.c  # (the dma-heap pool backing, CPU side: skips without /dev/dma_heap/system)
$(B)/test-core/t_core_dmaheap: CORE_TEST_SRC += src/nvn/dmah.c
$(B)/test-core/t_core_regions: src/nvn/regions.h src/nvn/regions.c  # (the pool region table: nested pools)
$(B)/test-core/t_core_regions: CORE_TEST_SRC += src/nvn/regions.c
$(B)/test-core/t_core_drawhist: CORE_TEST_SRC += src/nvn/drawhist.c
$(B)/test-core/t_core_drswatch: src/nvn/drs_watch.h src/nvn/drs_watch.c include/gfxhost_drs.h  # (the scene size watch and the lever registry: no GPU)
$(B)/test-core/t_core_drawhist: src/nvn/drawhist.h
$(B)/test-core/t_core_passrules: src/nvn/pass_rules.h src/nvn/pass_rules.c src/nvn/pass_classes.c src/nvn/agl_archive.h src/nvn/agl_archive.c include/gfxhost_passes.h  # (named pass rules: synthetic archives, no game data)
$(B)/test-core/t_core_passrules: CORE_TEST_SRC += src/nvn/pass_rules.c src/nvn/pass_classes.c src/nvn/agl_archive.c
$(B)/test-core/t_core_split: src/nvn/split_rule.h src/nvn/split_rule.c  # (the scene / UI split's rule: made-up pass lists)
$(B)/test-core/t_core_split: CORE_TEST_SRC += src/nvn/split_rule.c
$(B)/test-core/t_core_stereo: src/nvn/stereo_pack.h src/nvn/stereo_pack.c  # (3D display output's packing math, VR V1 S1: no GPU)
$(B)/test-core/t_core_stereo: CORE_TEST_SRC += src/nvn/stereo_pack.c
# the PICA200 front end core (gfx-host PICA, CONTRACTS §1.48 G1): synthetic command lists, formats, vertex input, GX engines; no GPU, no game
$(B)/test-core/t_core_pica: src/pica/pica.h include/gfxhost_pica.h $(wildcard src/pica/*.c)
$(B)/test-core/t_core_pica: CORE_TEST_SRC += $(wildcard src/pica/*.c)
$(B)/test-core/t_core_pica: src/pica/sh.h tests/core/pica_sh_asm.h
# the PICA shader translation (G2) on a Vulkan device against the reference interpreter (tests/core/pica_sh_gpu.c):
# seeded random programs in the GLSL compute form through shaderc, every output component compared, and RCP / RSQ /
# EX2 / LG2 within their documented tolerance. In test-core on PICA_SH_ICD (default lavapipe); no device = a SKIP line.
# make test-pica-sh-gpu PICA_SH_COUNT=<programs> PICA_SH_SEED=<seed> PICA_SH_ICD=<icd json>
PICA_SH_ICD   ?= /usr/share/vulkan/icd.d/lvp_icd.json
PICA_SH_COUNT ?= 200
PICA_SH_SEED  ?= 0x9A1C
PICA_SH_COMMA := ,
$(B)/test-core/pica_sh_gpu: tests/core/pica_sh_gpu.c tests/core/pica_sh_asm.h src/pica/sh.h src/pica/pica.h include/gfxhost_pica.h $(wildcard src/pica/*.c) \
                           src/nvn/vulkan/spv_post.c src/nvn/vulkan/spv_post.h
	@mkdir -p $(dir $@)
	$(CC) -O1 -g -Wall -Wno-unused-function -Iinclude -I$(SETDESC_INC) $(DEPINC) $< $(wildcard src/pica/*.c) src/nvn/vulkan/spv_post.c -o $@ \
	  $(if $(DEPS),-L$(DEPS)/lib -Wl$(PICA_SH_COMMA)-rpath$(PICA_SH_COMMA)$(DEPS)/lib) -lvulkan -lshaderc_shared -lstdc++ -lpthread -lm
test-pica-sh-gpu: $(B)/test-core/pica_sh_gpu
	VK_ICD_FILENAMES=$(PICA_SH_ICD) VK_DRIVER_FILES=$(PICA_SH_ICD) $(B)/test-core/pica_sh_gpu $(PICA_SH_COUNT) $(PICA_SH_SEED)
.PHONY: test-pica-sh-gpu
# the PICA200 Vulkan raster (G3, pica-vk) on a Vulkan 1.3 device (tests/core/pica_vk_gpu.c): synthetic fixtures (fill,
# TEV, textures, render to texture, alpha test, blend, logic op, depth / stencil, D24S8 and the D32F_S8 fallback, fog,
# lighting, strip / fan, the CPU vertex path, scale 2x) drawn into guest memory and checked against a C model.
# In test-core on PICA_SH_ICD (default lavapipe); no device = a SKIP line.
$(B)/test-core/pica_vk_gpu: tests/core/pica_vk_gpu.c tests/core/pica_vk_dev.h tests/core/pica_sh_asm.h src/pica/sh.h src/pica/pica.h src/pica/fs.h \
                           include/gfxhost_pica.h $(wildcard src/pica/*.c src/pica/vulkan/*.c src/pica/vulkan/*.h) \
                           src/pica/shaders/raster_frag.h src/nvn/vulkan/spv_post.c src/nvn/vulkan/spv_post.h
	@mkdir -p $(dir $@)
	$(CC) -O1 -g -Wall -Wno-unused-function -Iinclude -I$(SETDESC_INC) $(DEPINC) $< $(wildcard src/pica/*.c src/pica/vulkan/*.c) src/nvn/vulkan/spv_post.c -o $@ \
	  $(if $(DEPS),-L$(DEPS)/lib -Wl$(PICA_SH_COMMA)-rpath$(PICA_SH_COMMA)$(DEPS)/lib) -lvulkan -lshaderc_shared -lstdc++ -lpthread -lm
test-pica-vk-gpu: $(B)/test-core/pica_vk_gpu
	VK_ICD_FILENAMES=$(PICA_SH_ICD) VK_DRIVER_FILES=$(PICA_SH_ICD) $(B)/test-core/pica_vk_gpu
.PHONY: test-pica-vk-gpu
# the PICA replay (tests/core/pica_replay.c, dev-only): a recording's GX jobs (command lists, fills, transfers, copies,
# DMA, LCD state, the memory they read) through the front end and the Vulkan raster at scale 1; both screens of every
# recorded frame against the recorded picture hashes. In test-core on PICA_SH_ICD: the committed hand-built fixture
# (tests/data/pica_replay/tiny.picarec, `pica_replay --write-fixture`: two exact frames, the third's hash off by one;
# an exact TARGET tile in frame 1, a TARGETPX tile one pixel off in frame 3).
# Game recordings stay local: $(B)/test-core/pica_replay <file> [--ref-shots DIR] [--dump DIR] [--frames N].
$(B)/test-core/pica_replay: tests/core/pica_replay.c tests/core/pica_vk_dev.h src/pica/pica.h include/gfxhost_pica.h \
                            $(wildcard src/pica/*.c src/pica/vulkan/*.c src/pica/vulkan/*.h) src/pica/shaders/raster_frag.h \
                            src/nvn/vulkan/spv_post.c src/nvn/vulkan/spv_post.h
	@mkdir -p $(dir $@)
	$(CC) -O1 -g -Wall -Wno-unused-function -Iinclude -I$(SETDESC_INC) $(DEPINC) $< $(wildcard src/pica/*.c src/pica/vulkan/*.c) src/nvn/vulkan/spv_post.c -o $@ \
	  $(if $(DEPS),-L$(DEPS)/lib -Wl$(PICA_SH_COMMA)-rpath$(PICA_SH_COMMA)$(DEPS)/lib) -lvulkan -lshaderc_shared -lstdc++ -lpthread -lm
test-pica-replay: $(B)/test-core/pica_replay
	@rc=0; VK_ICD_FILENAMES=$(PICA_SH_ICD) VK_DRIVER_FILES=$(PICA_SH_ICD) $(B)/test-core/pica_replay \
	  tests/data/pica_replay/tiny.picarec --expect-first-diff 3 --expect-target-diff 3 || rc=$$?; [ $$rc = 0 ] || [ $$rc = 77 ]
.PHONY: test-pica-replay
# t_core_settings built as a build without 3D output (GFXHOST_STEREO_BUILD 0, the Arm builds; owner 12-05 x86-only): rows hidden, mode held off
$(B)/test-core/t_core_settings_nostereo: tests/core/t_core_settings.c $(CORE_TEST_SRC) src/nvn/stereo_pack.h src/nvn/settings_items.inc src/nvn/presets.inc \
                                        $(SETDESC_INC)/settings_desc.h include/gfxhost_settings.h
	@mkdir -p $(dir $@)
	$(CC) -O1 -g -Wall -Wno-unused-function -DGFXHOST_STEREO_BUILD=0 -Iinclude -I$(SETDESC_INC) -Isrc/nvn -Isrc/nvn/maxwell $(DEPINC) $< $(CORE_TEST_SRC) -o $@ -lpthread -lm
$(B)/test-core/t_core_frameaudit: src/nvn/frame_audit.h src/nvn/frame_audit.c  # (the frame audit's classifier: made-up frames)
$(B)/test-core/t_core_frameaudit: CORE_TEST_SRC += src/nvn/frame_audit.c
$(B)/test-core/t_core_devmem: src/nvn/devmem.c
$(B)/test-core/t_core_devmem: CORE_TEST_SRC += src/nvn/devmem.c
# tools/agl_names: what the AGL shader archives of a player's romfs give (prints only; its output stays local)
agl-names: $(B)/agl_names
$(B)/agl_names: tools/agl_names.c src/nvn/agl_archive.c src/nvn/agl_archive.h
	@mkdir -p $(dir $@)
	$(CC) -O2 -Wall -Wextra -Isrc/nvn tools/agl_names.c src/nvn/agl_archive.c -o $@
.PHONY: agl-names
$(B)/test-core/t_core_quit: src/nvn/quit.c  # (gfxhost_quit over a stub backend_quit: no GPU)
$(B)/test-core/t_core_quit: CORE_TEST_SRC += src/nvn/quit.c
$(B)/test-core/t_core_perfhold: src/nvn/perf_hold.h src/nvn/perf_hold.c  # (which systems count as desktop Linux: fake roots, no D-Bus)
$(B)/test-core/t_core_perfhold: CORE_TEST_SRC += src/nvn/perf_hold.c
$(B)/test-core/t_core_chg: src/nvn/vulkan/chg.h  # (the upload change oracle's page table: header-only)
$(B)/test-core/t_core_apiver: src/nvn/apiver.c  # (the API version resolution: no GPU)
$(B)/test-core/t_core_apiver: CORE_TEST_SRC += src/nvn/apiver.c
$(B)/test-core/t_core_hdr: src/device/hdr_out.h src/device/hdr_out.c src/device/hdr_store.c src/nvn/vulkan/hdr_vk.h src/nvn/vulkan/hdr_vk.c  # (HDR output stage 1: pick, encode maths, values, displays.ini; no GPU)
$(B)/test-core/t_core_hdr: CORE_TEST_SRC += src/nvn/vulkan/hdr_vk.c   # (hdr_out.c, hdr_store.c: in CORE_TEST_SRC, for menu.c's calibration row)
$(B)/test-core/t_core_bluenoise: src/nvn/vulkan/bluenoise64.inc  # (NXGLUE_DITHER: the noise table intact; no GPU)
$(B)/test-core/t_core_hdrcal: src/nvn/hdr_cal.h src/nvn/hdr_cal.c src/device/hdr_out.h src/device/hdr_store.c src/nvn/menu.h  # (HDR stage 2: the calibration screen's steps, input, displays.ini, the menu row; no GPU)
$(B)/test-core/t_core_quirks: src/device/vulkan/quirks.c src/device/quirks.h $(QUIRKS_GEN)  # (the driver quirk rows and matcher: no GPU)
$(B)/test-core/t_core_quirks: CORE_TEST_SRC += src/device/vulkan/quirks.c
$(B)/test-core/t_core_gpusel: src/device/gpu_select.h
$(B)/test-core/t_core_gpusel: CORE_TEST_SRC += src/device/gpu_select.c
$(B)/test-core/t_core_vkcaps: src/device/vk_setup.c src/device/device.h  # (the start-up failure text over a faked Vulkan device: no GPU)
$(B)/test-core/t_core_vkcaps: CORE_TEST_SRC += src/device/vk_setup.c src/device/gpu_select.c
$(B)/test-core/t_core_scaledstore: src/nvn/vulkan/storage_side.h  # (scaled storage views: path + rectangles, no GPU)
$(B)/test-core/t_core_texlinear: src/nvn/tegra.h src/nvn/nvn.h  # (pitch vs block-linear storage: tegra.c + formats.c, no GPU)
$(B)/test-core/t_core_texlinear: CORE_TEST_SRC += src/nvn/tegra.c src/nvn/formats.c
$(B)/test-core/t_core_texlayout: src/nvn/tegra.h src/nvn/nvn.h  # (storage size, alignment, block shape per flag bit: tegra.c + formats.c, no GPU)
$(B)/test-core/t_core_texlayout: CORE_TEST_SRC += src/nvn/tegra.c src/nvn/formats.c
$(B)/test-core/t_core_xfb: src/nvn/xfb.h  # (the control-section decode + the translator's capture outputs: no GPU)
$(B)/test-core/t_core_xfb: CORE_TEST_SRC += src/nvn/xfb.c
$(B)/test-core/t_core_ao: src/nvn/ao_par.h src/nvn/ao_par.c  # (the AO profile value's keys, rt / rays included: no GPU)
$(B)/test-core/t_core_ao: CORE_TEST_SRC += src/nvn/ao_par.c
$(B)/test-core/t_core_rt: src/nvn/rt.h src/nvn/rt.c include/gfxhost_rt.h  # (ray-tracing hooks P1: the capture variant, probe / scene lines, calls; no GPU)
$(B)/test-core/t_core_velocity: src/nvn/temporal_math.h  # (the velocity variant of the translator + the jitter / vector maths: no GPU)
$(B)/test-core/t_core_hud: src/nvn/hud_text.h src/nvn/ui_font.h  # (the HUD's text and window, the UI fonts' metrics and atlases: no GPU)
$(B)/test-core/t_core_fontcov: src/nvn/ui_font.h src/nvn/utf8.h $(wildcard strings/*.tsv)  # (the UI fonts cover the M1 languages and the string tables: no GPU)
$(B)/test-core/t_core_catchup: include/gfxhost_catchup.h  # (the catch-up clock helper: header only, no GPU)
$(B)/test-core/t_core_menu: src/nvn/menu.h include/gfxhost_menu.h  # (the menu's combos, rows and text: no GPU)
$(B)/test-core/t_core_valuefit: src/nvn/menu.h src/nvn/ui_font.h  # (the menu value overflow ladder, UI i18n M1 step 8: no GPU)
$(B)/test-core/t_core_picker: src/nvn/picker.h src/nvn/picker.c include/gfxhost_picker.h include/gfxhost_menu.h  # (the quick picker: hotkey, ring, list, favourites; no GPU)
$(B)/test-core/t_core_text: src/nvn/text.h src/nvn/text.c include/gfxhost_text.h include/gfxhost_menu.h  # (the on-screen keyboard: pad, typed text, run; no GPU)
$(B)/test-core/t_core_toast: src/nvn/toast.h include/gfxhost_toast.h include/host_notice.h  # (the notices' queue and rules: no GPU)
$(B)/test-core/t_core_hudlayers: src/nvn/hud_layers.h include/gfxhost_hud.h src/nvn/sense.h include/gfxhost_sense.h src/nvn/ui_font.h  # (HUD layers: the calls, fades, placement, text lines; no GPU)
$(B)/test-core/t_core_sense: src/nvn/sense.h src/nvn/hud_layers.h include/gfxhost_sense.h include/gfxhost_hud.h  # (sense aid: levels, bands, projection, cue, sprites; no GPU)
$(B)/test-core/t_core_screen: src/nvn/screen_core.c src/nvn/screen.c src/nvn/screen_core.h include/gfxhost_screen.h  # (the screen view's navigation, placement and layout: no GPU)
$(B)/test-core/t_core_screen: CORE_TEST_SRC += src/nvn/screen_core.c src/nvn/screen.c
$(B)/test-core/t_core_setup: src/nvn/setup_core.h include/gfxhost_setup.h  # (the setup screen's states, input, text, script: no GPU)
$(B)/test-core/t_core_setup: CORE_TEST_SRC += src/nvn/setup_core.c src/nvn/setup.c
$(B)/test-core/t_core_settings: $(SETDESC_INC)/setdesc_conformance.h  # (the [video] list against the conformance header)
$(B)/test-core/t_core_settinginfo: util/settings_table.c include/gfxhost_util.h
$(B)/test-core/t_core_settinginfo: CORE_TEST_SRC += util/settings_table.c
# (shader_prep.c is included by the test, with its own backend stubs)
$(B)/test-core/t_core_assetline: $(B)/inc/shader_variants.inc src/nvn/shader_prep.c src/nvn/shader_prep.h
$(B)/test-core/t_core_assetline: $(B)/obj/src/nvn/zstd_dec.o
$(B)/test-core/t_core_assetline: CORE_TEST_SRC += src/nvn/shader_guard.c src/nvn/agl_archive.c $(B)/obj/src/nvn/zstd_dec.o  # (the index's Yaz0, zstd)
$(B)/test-core/t_core_assetline: DEPINC += -I$(B)/inc
$(B)/test-core/t_core_variantlist: $(B)/inc/shader_variants.inc src/nvn/shader_prep.c src/nvn/shader_prep.h  # (the shipped list check; shader_prep.c included, backend stubs)
$(B)/test-core/t_core_variantlist: $(B)/obj/src/nvn/zstd_dec.o
$(B)/test-core/t_core_variantlist: CORE_TEST_SRC += src/nvn/shader_guard.c src/nvn/agl_archive.c $(B)/obj/src/nvn/zstd_dec.o
$(B)/test-core/t_core_variantlist: DEPINC += -I$(B)/inc
# (the shader preparation guards: shader_prep.c and shader_guard.c included, backend stubs)
$(B)/test-core/t_core_shaderguard: $(B)/inc/shader_variants.inc src/nvn/shader_prep.c src/nvn/shader_prep.h src/nvn/shader_guard.c src/nvn/shader_guard.h
$(B)/test-core/t_core_shaderguard: $(B)/obj/src/nvn/zstd_dec.o
$(B)/test-core/t_core_shaderguard: CORE_TEST_SRC += src/nvn/agl_archive.c $(B)/obj/src/nvn/zstd_dec.o
$(B)/test-core/t_core_shaderguard: DEPINC += -I$(B)/inc
# (the index over compressed game files: zstd frames written by hand, synthetic BNSH; the decoder's names renamed)
$(B)/test-core/t_core_zstdindex: $(B)/inc/shader_variants.inc src/nvn/shader_prep.c src/nvn/shader_prep.h $(B)/obj/src/nvn/zstd_dec.o $(B)/zstd-names.ok
$(B)/test-core/t_core_zstdindex: CORE_TEST_SRC += src/nvn/shader_guard.c src/nvn/agl_archive.c $(B)/obj/src/nvn/zstd_dec.o
$(B)/test-core/t_core_zstdindex: DEPINC += -I$(B)/inc
$(B)/test-core/t_core_gzindex: $(B)/inc/shader_variants.inc src/nvn/shader_prep.c src/nvn/shader_prep.h $(B)/obj/src/nvn/zstd_dec.o $(B)/zstd-names.ok
$(B)/test-core/t_core_gzindex: CORE_TEST_SRC += src/nvn/shader_guard.c src/nvn/agl_archive.c $(B)/obj/src/nvn/zstd_dec.o
$(B)/test-core/t_core_gzindex: DEPINC += -I$(B)/inc
$(B)/test-core/t_core_menu_settings: src/nvn/menu.h include/gfxhost_menu.h $(wildcard tests/core/golden/menu_*.txt)  # (menu text goldens)
$(B)/test-core/t_core_menu_settings: src/nvn/pass_rules.h src/nvn/pass_rules.c src/nvn/pass_classes.c include/gfxhost_passes.h  # (r88: the Effects page goldens)
$(B)/test-core/t_core_menu_settings: CORE_TEST_SRC += src/nvn/pass_rules.c src/nvn/pass_classes.c src/nvn/agl_archive.c
$(B)/test-core/t_core_devinfo: src/nvn/devinfo.h tests/data/nvn_queries.tsv  # (the device-info table: header-only)
# (the CPU block decode vs a GPU reference: texdec.c + bcdec + astc.c only, no GPU; plain char unsigned as on aarch64)
$(B)/test-core/t_core_texdec: tests/core/t_core_texdec.c tests/core/bc_blocks.h src/nvn/texdec.c src/nvn/texdec.h src/nvn/astc.c third_party/bcdec/bcdec.h tests/data/bc_ref.bin
	@mkdir -p $(dir $@)
	$(CC) -O2 -g -Wall -Wno-unused-function -funsigned-char $(TEXDEC_CFLAGS) -Isrc/nvn -c src/nvn/texdec.c -o $@.texdec.o
	$(CC) -O2 -g -Wall -Wno-unused-function -funsigned-char -Isrc/nvn -Itests/core $< $@.texdec.o src/nvn/astc.c -o $@ -lm
# (the decode pool, NXGLUE_DEBUG_TUNE=texdec_async: strips on worker threads vs one inline decode, bit-identical; no GPU)
$(B)/test-core/t_core_texdecpool: tests/core/t_core_texdecpool.c src/nvn/texdec_pool.c src/nvn/texdec_pool.h src/nvn/texdec.c src/nvn/texdec.h src/nvn/astc.c third_party/bcdec/bcdec.h
	@mkdir -p $(dir $@)
	$(CC) -O2 -g -Wall -Wno-unused-function $(TEXDEC_CFLAGS) -Isrc/nvn -c src/nvn/texdec.c -o $@.texdec.o
	$(CC) -O2 -g -Wall -Wno-unused-function -Isrc/nvn $< src/nvn/texdec_pool.c $@.texdec.o src/nvn/astc.c -o $@ -lm -lpthread
# make bc-ref: regenerate tests/data/bc_ref.bin on a BC-capable GPU (VK_ICD_FILENAMES picks the driver; RADV made it)
bc-ref:
	@mkdir -p $(B)
	$(CC) -O1 -Wall $(DEPINC) tools/bc_ref_gen.c -o $(B)/bc_ref_gen -lvulkan -lm && $(B)/bc_ref_gen tests/data/bc_ref.bin
.PHONY: bc-ref
$(B)/test-core/t_core_shfl: tests/core/shfl_ref.h tests/util/mx.h
# make test-shfl-gpu: the translator's SHFL on the Vulkan devices against the Maxwell model (tests/core/shfl_gpu.c; needs
# a device and glslangValidator, so not part of test-core). SHFL_GPU_DEVICE=<name substring>; VK_ICD_FILENAMES picks the driver.
$(B)/test-core/shfl_gpu: tests/core/shfl_gpu.c tests/core/shfl_ref.h tests/util/mx.h $(CORE_TEST_SRC) src/nvn/maxwell/shader.h
	@mkdir -p $(dir $@)
	$(CC) -O1 -g -Wall -Wno-unused-function -Iinclude -I$(SETDESC_INC) -Isrc/nvn -Isrc/nvn/maxwell $(DEPINC) $< $(CORE_TEST_SRC) -o $@ -lvulkan -lpthread -lm
test-shfl-gpu: $(B)/test-core/shfl_gpu
	$(B)/test-core/shfl_gpu $(SHFL_GPU_DEVICE)
# the NCE build-time tools (tools/nvn_leaf_procs.sh on a known leaf / non-leaf set, tools/gen_nce_adapters.sh on this
# table): needs clang with the aarch64 target and llvm-objdump, as the aarch64 build does
test-nce-tools:
	@CC="$(NXGLUE_CC_ANY)" AR="$(AR)" OBJDUMP=$(OBJDUMP) sh tests/nce/t_nce_tools.sh $(B)/test-nce
.PHONY: test-core test-shfl-gpu test-nce-tools

# tools/port-tests: the translator / ASTC / pipeline test tools the ports used to copy (moved here, one copy).
#   make test-port-tools   headless part (in test-core): fuzz the translator (MSL mode) against the translate.c of
#                          PT_REF_FILE (default: the tree's own src/nvn/maxwell/translate.c = self-compare: crash /
#                          determinism smoke; needs no git, so it runs in a git-archive copy). Differential by hand:
#                          PT_REF_FILE=<a translate.c>, or PT_REF=<commit> (git show, needs .git). Also compile-checks test_astc.c and test_shaders.c
#   not headless (run by hand): tools/port-tests/test_astc.sh (clones ARM astcenc), test_translate.sh (GLSL mode:
#   shaderc + SPIRV-Tools), test_vk_pipelines.sh (a Vulkan device + vk_mem_alloc.h), test_shaders.m (macOS Metal)
PT_REF   ?=
PT_REF_FILE ?= src/nvn/maxwell/translate.c
PT_COUNT ?= 3000
PT_MODE  ?= msl
PT_SEED  ?= 1
PT_DEFS  ?=
PT_LDLIBS ?=
PT_FLAGS := -O1 -g -w $(PT_DEFS) -Iinclude -I$(SETDESC_INC) -Isrc/nvn -Isrc/nvn/maxwell $(DEPINC)
test-port-tools: $(B)/port-tests/test_translate
	$(B)/port-tests/test_translate src/nvn/maxwell/translate.c $(PT_COUNT) $(PT_SEED) $(PT_MODE)
	$(CC) $(CSTD) -fsyntax-only -Wall -Isrc/nvn tools/port-tests/test_astc.c
	$(CC) -fsyntax-only -Wall -Isrc/nvn tools/port-tests/test_shaders.c
# the reference translator: $(PT_REF_FILE) (or translate.c of commit $(PT_REF)), every symbol it defines renamed old_*
$(B)/port-tests/old.o: src/nvn/maxwell/translate.c $(PT_REF_FILE) FORCE
	@mkdir -p $(dir $@)
	@if [ -n "$(PT_REF)" ]; then echo "port-tests: reference = $(PT_REF):translate.c"; git show $(PT_REF):$$(git rev-parse --show-prefix)src/nvn/maxwell/translate.c > $(B)/port-tests/old.c; \
	else echo "port-tests: reference = $(PT_REF_FILE)"; cp $(PT_REF_FILE) $(B)/port-tests/old.c; fi
	$(CC) $(PT_FLAGS) -c $(B)/port-tests/old.c -o $(B)/port-tests/old0.o
	nm -g --defined-only $(B)/port-tests/old0.o | awk '{print $$3" old_"$$3}' > $(B)/port-tests/old.map
	objcopy --redefine-syms=$(B)/port-tests/old.map $(B)/port-tests/old0.o $@
$(B)/port-tests/test_translate: tools/port-tests/test_translate.c $(B)/port-tests/old.o $(CORE_TEST_SRC) src/nvn/maxwell/shader.h
	@mkdir -p $(dir $@)
	$(CC) $(PT_FLAGS) tools/port-tests/test_translate.c $(B)/port-tests/old.o $(CORE_TEST_SRC) -o $@ -lpthread -lm $(PT_LDLIBS)
.PHONY: test-port-tools
# GPU test of the Vulkan shader path (needs a Vulkan device, shaderc, vk_mem_alloc.h): make port-test-vk PT_COUNT=2000
$(B)/port-tests/test_vk_pipelines: tools/port-tests/test_vk_pipelines.c tools/port-tests/test_translate.c $(CORE_TEST_SRC) src/nvn/vulkan/shaders.c
	@mkdir -p $(dir $@)
	$(CC) $(PT_FLAGS) -D_FILE_OFFSET_BITS=64 -Isrc $< $(CORE_TEST_SRC) src/nvn/vulkan/shaders.c -o $@ -lpthread -lm -lvulkan -lshaderc_shared
port-test-vk: $(B)/port-tests/test_vk_pipelines
	$(B)/port-tests/test_vk_pipelines src/nvn/maxwell/translate.c $(PT_COUNT) $(PT_SEED)
.PHONY: port-test-vk

# Settings descriptors (CONTRACTS 1.20; settings_desc.h + setdesc_conformance.h in SETDESC_INC, the one copy of the
# format in shared/settings that every module and the SDK bundle read; framework CONTRACTS.md 5):
#   make test-setdesc        the conformance header on a fake list (tests/setdesc/t_setdesc.c), again under TSan, the
#                            header compile + layout check and vendor-check
#   make test-setdesc-a64    the same unit test cross-built for aarch64 and run under qemu-aarch64 (when installed)
#   make setdesc-hdr-check   C11 / C++17 -Wall -Wextra -Werror per installed target (x86_64, aarch64, ILP32, LLP64)
#   make vendor-check        vendored files match tools/vendored.sha256 (tools/vendor_check.sh --record after an
#                            intended change made in every repo)
SETDESC_DEPS := tests/setdesc/t_setdesc.c $(SETDESC_INC)/settings_desc.h $(SETDESC_INC)/setdesc_conformance.h tests/util/th.h
SETDESC_CFLAGS := $(CSTD) -g -Wall -Wextra -Werror -Wno-unused-function -Iinclude -I$(SETDESC_INC) -Itests/util
$(B)/test-setdesc/t_setdesc: $(SETDESC_DEPS)
	@mkdir -p $(dir $@)
	$(CC) -O1 $(SETDESC_CFLAGS) $< -o $@ -lpthread
$(B)/test-setdesc/t_setdesc_tsan: $(SETDESC_DEPS)
	@mkdir -p $(dir $@)
	$(CC) -O1 -fsanitize=thread $(SETDESC_CFLAGS) $< -o $@ -lpthread
# the library's own [video] list (tests/core/t_core_settings.c) under TSan: the threads case of the conformance header
$(B)/test-setdesc/t_core_settings_tsan: tests/core/t_core_settings.c $(CORE_TEST_SRC) src/nvn/settings_items.inc $(SETDESC_INC)/setdesc_conformance.h
	@mkdir -p $(dir $@)
	$(CC) -O1 -g -fsanitize=thread -Wall -Wno-unused-function -Iinclude -I$(SETDESC_INC) -Isrc/nvn -Isrc/nvn/maxwell $(DEPINC) $< $(CORE_TEST_SRC) -o $@ -lpthread -lm
test-setdesc: $(B)/test-setdesc/t_setdesc $(B)/test-setdesc/t_setdesc_tsan $(B)/test-setdesc/t_core_settings_tsan setdesc-hdr-check vendor-check
	$(B)/test-setdesc/t_setdesc
	TSAN_OPTIONS=halt_on_error=1 $(B)/test-setdesc/t_setdesc_tsan t_threads
	TSAN_OPTIONS=halt_on_error=1 $(B)/test-setdesc/t_core_settings_tsan t_video_threads
test-setdesc-a64: $(SETDESC_DEPS)
	@mkdir -p $(B)/test-setdesc
	aarch64-linux-gnu-gcc -O1 $(SETDESC_CFLAGS) $< -o $(B)/test-setdesc/t_setdesc_a64 -lpthread
	qemu-aarch64 -L /usr/aarch64-linux-gnu $(B)/test-setdesc/t_setdesc_a64
setdesc-hdr-check:
	@B=$(B) SETDESC_INC=$(SETDESC_INC) sh tools/setdesc_hdr_check.sh
vendor-check:
	@sh tools/vendor_check.sh
.PHONY: test-setdesc test-setdesc-a64 setdesc-hdr-check vendor-check

# make test-hw: the hw_* tests (CONTRACTS §4: guest-memory backings) with TH_HW=1 on the device
# HW_ICD names (default lavapipe; e.g. HW_ICD=/usr/share/vulkan/icd.d/radeon_icd.json). A backing the device lacks
# skips with "hw:". The bench harness runs the same binary on the boards.
HW_ICD   ?= $(B2_ICD)
HW_TESTS := t_lib_gmem_gpu t_lib_gmem_sparse
test-hw: b2-lib
	B2_OUT=$(B2_LIB_OUT) $(MAKE) --no-print-directory $(addprefix $(B2_LIB_OUT)/gcc/,$(HW_TESTS)) -f Makefile B2_OUT=$(B2_LIB_OUT) \
	  B2_INTERNAL=1 B2_LIB=$(CURDIR)/$(B)/libgfxhost_b2_testing.a B2_LDLIBS="$(BRIDGE_LDLIBS)"
	@for t in $(HW_TESTS); do TH_HW=1 VK_ICD_FILENAMES=$(HW_ICD) VK_DRIVER_FILES=$(HW_ICD) $(B2_LIB_OUT)/gcc/$$t hw_ || exit 1; done
.PHONY: test-hw

# make test-varyings: the varying renumbering on its own, no library needed:
# tools/test_spirv_varyings.py (synthetic pairs, spirv-val, the one-to-one map, every refused case) and
# tools/test_spirv_varyings_render.py (VS -> FS, VS -> GS -> FS, VS -> TCS -> TES -> FS, VS -> TCS -> TES -> GS -> FS
# drawn with the renumbering off and on, the images compared word for word, the renumbered pairs through spirv-val)
# on the device VARYINGS_ICD names (default lavapipe)
VARYINGS_ICD ?= $(B2_ICD)
test-varyings:
	python3 tools/test_spirv_varyings.py
	VK_ICD_FILENAMES=$(VARYINGS_ICD) VK_DRIVER_FILES=$(VARYINGS_ICD) python3 tools/test_spirv_varyings_render.py
.PHONY: test-varyings


# tests/cache_stress: four processes saving into one cache root, one killed each round;
# white-box, against the testing archive, on lavapipe
CS_OUT ?= build/cache-stress
cache-stress: b2-lib
	@mkdir -p $(CS_OUT)
	$(CC) $(B2_CFLAGS) -Isrc/api tests/cache_stress/cache_stress.c $(CURDIR)/$(B)/libgfxhost_b2_testing.a \
	  -o $(CS_OUT)/cache_stress -pthread $(BRIDGE_LDLIBS)
	VK_ICD_FILENAMES=$(B2_ICD) VK_DRIVER_FILES=$(B2_ICD) $(CS_OUT)/cache_stress
.PHONY: cache-stress

# B2 contract tests (tests/b2/b2.mk): make test-b2
include tests/b2/b2.mk

# ---- the host command arenas' lifetimes under AddressSanitizer (tests/capture/cmdarena.c, GFXHOST_CMD_ARENA=1): a
# list that goes on over several chunks of command memory, reused chunks, a finalized buffer, a reset handle. Builds
# the core a second time with ASan in $(B)/asan (the test fails on any use after free), then runs it on lavapipe.
# With the system clang (CMDARENA_CC / CMDARENA_CXX): zig cc ships no ASan runtime (undefined __asan_* at the link).
#   make test-cmdarena
$(B)/capture/cmdarena: tests/capture/cmdarena.c $(B)/capture/null_port.o $(B)/libgfxhost.a
	$(CC) -std=gnu11 -O1 -g -Wall -Iinclude -I$(SETDESC_INC) $(DEPINC) $< $(B)/capture/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
CMDARENA_CC ?= clang
CMDARENA_CXX ?= clang++
test-cmdarena:
	$(MAKE) --no-print-directory NXGLUE_TOOLCHAIN=system B=$(B)/asan CC="$(CMDARENA_CC) -fsanitize=address -fno-omit-frame-pointer" \
	  CXX="$(CMDARENA_CXX) -fsanitize=address -fno-omit-frame-pointer" $(B)/asan/capture/cmdarena
	B=$(B)/asan sh tests/capture/cmdarena.sh
.PHONY: test-cmdarena

# ---- frame capture and replay (docs/CAPTURE.md). The capture itself is in the core (src/capture/, off unless
# GFXHOST_CAPTURE is set); these build the replayer and the synthetic test program against the core and the null port
# (tools/replay/null_port.c: a hidden window, no game plugin), and run the capture tests on lavapipe:
#   make capture-tools   build/<arch>/capture/gfxhost_replay, synth, keytest
#   make test-capture    tests/capture/run.sh (capture, replay, digest stability, golden, mutation flip)
#   make test-bindless   tests/capture/bindless.sh (bindless texture handles: inline update between draws, fail soft)
#   make test-handlearms tests/capture/handlearms.sh (a c[2] handle on two branch arms: the select, bindless_arms)
#   make test-deferbind tests/capture/deferbind.sh (textures bound through BindTexturesDeferred: array and returned-buffer forms)
#   make test-pooltex    tests/capture/pooltex.sh (Tier C handles through the pool set, and the switch off)
#   make test-bookkeep   tests/capture/bookkeep.sh (texture bookkeeping microbench + the allocation trap, report only; R0)
#   make test-msfetch    tests/capture/msfetch.sh (multisample texel fetches, TLDS info 6: the sample read, the multisample dummy)
#   make test-redatom    tests/capture/redatom.sh (RED / ATOM from a fragment shader: the heap words; with gmem copies, failed by name)
#   make test-sust       tests/capture/sust.sh (SUST.B from a compute shader: storage images with and without the IMAGE flag)
#   make test-vmnmx      tests/capture/vmnmx.sh (VMNMX against its C reference, desktop and Mali translations)
#   make test-indirect   tests/capture/indirect.sh (indirect draws / dispatches and ClearBuffer: GPU and CPU paths)
#   make test-syncchain    tests/capture/syncchain.sh (fences of a submitted list found through its sync chain)
#   make test-movcolour  tests/capture/movcolour.sh (movie colour words: matrix and range through the NV12 pass, render thread off / on)
#   make test-overlap    tests/capture/overlap.sh (the GPU overlap hazards: read once after a GPU write, CPU rewrite after an early wait, GPU-written index data)
#   make test-stencil    tests/capture/stencil.sh (stencil-mode textures and views: stencil reads, depth reads, the switch off)
#   make test-movie      tests/capture/movie.sh (decoded video as DMA-BUFs, renderer_upload_dmabuf: the NV12 upload's texels, the releases, the declined forms)
#   make test-texrefs    tests/capture/texrefs.sh (texture pool slots of a finalized texture emptied through its slot list)
CAP_B      := $(B)/capture
CAP_COMMA  := ,
CAP_LDLIBS ?= $(if $(DEPS),-L$(DEPS)/lib -Wl$(CAP_COMMA)-rpath$(CAP_COMMA)$(DEPS)/lib) -lSDL3 -lvulkan -lshaderc_shared -lstdc++ -lpthread -lm
GIT_COMMIT := $(GFXHOST_BUILD_ID)
$(B)/obj/src/capture/capture.o: CFLAGS += -DSHADER_TRANSLATOR_ID='"$(TRANSLATOR_ID)"' -DGFXHOST_GIT_COMMIT='"$(GIT_COMMIT)"'
$(CAP_B)/null_port.o: tools/replay/null_port.c $(HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
$(CAP_B)/synth: tests/capture/synth.c tests/util/mx.h $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Itests/util $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/gfxhost_replay: tools/replay/replay.c src/capture/capfmt.h $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Isrc $(DEPINC) -DGFXHOST_GIT_COMMIT='"$(GIT_COMMIT)"' $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/keytest: tests/capture/keytest.c tests/util/mx.h src/nvn/vulkan/vtx_kind.h src/nvn/maxwell/shader.h $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Isrc -Itests/util $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/bindless: tests/capture/bindless.c tests/util/mx.h $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Itests/util $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/handlearms: tests/capture/handlearms.c tests/util/mx.h $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Itests/util $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/deferbind: tests/capture/deferbind.c tests/util/mx.h $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Itests/util $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/pooltex: tests/capture/pooltex.c tests/util/mx.h $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Itests/util $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/bookkeep: tests/capture/bookkeep.c $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O2 -g -Wall -Iinclude -I$(SETDESC_INC) $(DEPINC) -rdynamic $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -ldl -o $@
$(CAP_B)/msfetch: tests/capture/msfetch.c tests/util/mx.h $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Itests/util $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/redatom: tests/capture/redatom.c tests/util/mx.h $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Itests/util $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/bctex: tests/capture/bctex.c tests/util/mx.h src/nvn/texdec.h $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Itests/util -Isrc/nvn $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/sust: tests/capture/sust.c tests/util/mx.h $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Itests/util $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/vmnmx: tests/capture/vmnmx.c tests/util/mx.h $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Itests/util $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/indirect: tests/capture/indirect.c tests/util/mx.h $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Itests/util $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/overlap: tests/capture/overlap.c tests/util/mx.h $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Itests/util $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/movcolour: tests/capture/movcolour.c $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/texrefs: tests/capture/texrefs.c $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Itests/util $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/syncchain: tests/capture/syncchain.c $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Itests/util $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/stencil: tests/capture/stencil.c tests/util/mx.h $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) -Itests/util $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
$(CAP_B)/movie: tests/capture/movie.c $(CAP_B)/null_port.o $(B)/libgfxhost.a
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) $(DEPINC) $< $(CAP_B)/null_port.o $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
# make screen-demo: build/<arch>/capture/screen_demo, the screen view's demo driver (tools/screen-demo): every page and
# state of the setup flow's design with a background from PNG files (SCREEN_DEMO_ART), scripted input and a PNG of each
$(CAP_B)/screen_demo: tools/screen-demo/screen_demo.c include/gfxhost_screen.h $(B)/libgfxhost.a
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) $(DEPINC) $< $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
screen-demo: $(CAP_B)/screen_demo
.PHONY: screen-demo
capture-tools: $(CAP_B)/gfxhost_replay $(CAP_B)/synth $(CAP_B)/keytest $(CAP_B)/bindless $(CAP_B)/handlearms $(CAP_B)/msfetch $(CAP_B)/redatom $(CAP_B)/sust $(CAP_B)/pooltex $(CAP_B)/bctex $(CAP_B)/deferbind $(CAP_B)/vmnmx $(CAP_B)/indirect $(CAP_B)/stencil $(CAP_B)/overlap $(CAP_B)/movie $(CAP_B)/bookkeep $(CAP_B)/texrefs $(CAP_B)/movcolour \
              $(CAP_B)/extpresent $(CAP_B)/syncchain $(CAP_B)/picascreens
test-capture: capture-tools
	B=$(B) sh tests/capture/run.sh
test-bindless: $(CAP_B)/bindless
	B=$(B) sh tests/capture/bindless.sh
test-handlearms: $(CAP_B)/handlearms
	B=$(B) sh tests/capture/handlearms.sh
test-deferbind: $(CAP_B)/deferbind
	B=$(B) sh tests/capture/deferbind.sh
test-pooltex: $(CAP_B)/pooltex
	B=$(B) sh tests/capture/pooltex.sh
test-msfetch: $(CAP_B)/msfetch
	B=$(B) sh tests/capture/msfetch.sh
test-redatom: $(CAP_B)/redatom
	B=$(B) sh tests/capture/redatom.sh
test-sust: $(CAP_B)/sust
	B=$(B) sh tests/capture/sust.sh
test-bctex: $(CAP_B)/bctex
	B=$(B) sh tests/capture/bctex.sh
test-vmnmx: $(CAP_B)/vmnmx
	B=$(B) sh tests/capture/vmnmx.sh
test-movcolour: $(CAP_B)/movcolour
	B=$(B) sh tests/capture/movcolour.sh
test-overlap: $(CAP_B)/overlap
	B=$(B) sh tests/capture/overlap.sh
test-indirect: $(CAP_B)/indirect
	B=$(B) sh tests/capture/indirect.sh
test-stencil: $(CAP_B)/stencil
	B=$(B) sh tests/capture/stencil.sh
test-movie: $(CAP_B)/movie
	B=$(B) sh tests/capture/movie.sh
test-bookkeep: $(CAP_B)/bookkeep
	B=$(B) sh tests/capture/bookkeep.sh
test-texrefs: $(CAP_B)/texrefs
	B=$(B) sh tests/capture/texrefs.sh
test-syncchain: $(CAP_B)/syncchain
	B=$(B) sh tests/capture/syncchain.sh
.PHONY: capture-tools test-capture test-bindless test-handlearms test-pooltex test-msfetch test-redatom test-sust test-bctex test-deferbind test-vmnmx test-indirect test-stencil test-overlap test-movie test-bookkeep test-texrefs test-syncchain test-movcolour

# ---- an outside renderer's frames through the present path (include/gfxhost_vk_external.h, CONTRACTS §1.40, HOST_ABI 33):
# tests/capture/extpresent.c draws generated images with its own Vulkan commands on the library's device and presents
# them; the window images are checked by pixel (orientation, aspect, colour), plus the calls' refusals, wait and forget.
#   make test-extpresent
$(CAP_B)/extpresent: tests/capture/extpresent.c include/gfxhost_vk_external.h $(B)/libgfxhost.a
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude -I$(SETDESC_INC) $(DEPINC) $< $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
test-extpresent: $(CAP_B)/extpresent
	B=$(B) sh tests/capture/extpresent.sh
.PHONY: test-extpresent

# the PICA200 renderer on the library's device and its two screens (include/gfxhost_pica.h G4, CONTRACTS §1.48 r95):
# tests/capture/picascreens.c presents CPU-written top / bottom buffers through gfxhost_pica_frame; the window images
# by pixel, the rects, the touch map, the render scale from the main screen's place, the pipeline cache's key.
#   make test-picascreens
$(CAP_B)/picascreens: tests/capture/picascreens.c include/gfxhost_pica.h include/gfxhost_vk_external.h $(B)/libgfxhost.a
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -O1 -g -Wall -Iinclude $(DEPINC) $< $(B)/libgfxhost.a $(CAP_LDLIBS) -o $@
test-picascreens: $(CAP_B)/picascreens
	B=$(B) sh tests/capture/picascreens.sh
.PHONY: test-picascreens

# vk-include-check (backend split stage 2, research/nvn-backend-design-20261127.md step M3): the files outside vulkan/
# folders that see the Vulkan headers are exactly tools/vk_include_allow.txt, a list that only shrinks (tools/vk_include_guard.sh,
# its self-test first). No build: well under a second. `make precheck` is what the gate's PRE step runs before it queues a build.
vk-include-check:
	@sh tools/vk_include_guard_selftest.sh > /dev/null 2>&1 || { sh tools/vk_include_guard_selftest.sh; exit 1; }
	@sh tools/vk_include_guard.sh
# ffxperm-check (FSR 3.1 S1): the FidelityFX permutation headers are current. tools/ffxperm/gen.sh (offline, never make)
# writes gfxhost/permutations/MANIFEST: the sha256 of every input (the tool, its spec, SPIRV-Reflect, each GLSL file it
# read) and every header. This checks them and that every header there is listed; no compiler. Fails in well under a second.
FFXPERM_DIR := $(FSR3_DIR)/gfxhost/permutations
ffxperm-check:
	@sha256sum --quiet --strict -c $(FFXPERM_DIR)/MANIFEST || { echo "ffxperm-check: the FSR 3.1 permutation headers are stale: DEPS=... tools/ffxperm/gen.sh, then commit" >&2; exit 1; }
	@for f in $(FFXPERM_DIR)/*.h; do grep -q "  $$f$$" $(FFXPERM_DIR)/MANIFEST || { echo "ffxperm-check: $$f is not in $(FFXPERM_DIR)/MANIFEST" >&2; exit 1; }; done
.PHONY: ffxperm-check
precheck: vk-include-check ffxperm-check variant-list-check
# variant-list-check: the shipped shader variant list checker (tools/variant_list_check.sh, run by the ports' commit
# hook on their shader_variants.txt) passes its self-test. No build.
variant-list-check:
	@sh tools/variant_list_check_selftest.sh
.PHONY: vk-include-check precheck variant-list-check

# The core settings table (src/settings/settings.tsv, CONTRACTS §1.14): `make settings` regenerates its C form
# (util/settings_table.c, behind gfxhost_util_setting_info) and docs/SETTINGS.md; settings-check fails when the core
# reads an GFXHOST_ name that isn't in the table, a row is read nowhere, or a generated file is stale. The libraries
# depend on it, so a build with an unlisted name fails.
SETTINGS_TSV := src/settings/settings.tsv
SETTINGS_SRC  = $(wildcard src/nvn/*.c src/nvn/*.h src/nvn/*/*.c src/nvn/*/*.h src/nvn/vulkan/*.cpp src/device/*.c src/device/vulkan/*.c src/device/*.h src/capture/*.c src/capture/*.h src/api/*.c src/api/*.h src/bridge/*.c src/bridge/*.h)
settings:
	sh tools/gen_settings.sh c $(SETTINGS_TSV) > util/settings_table.c
	sh tools/gen_settings.sh md $(SETTINGS_TSV) > docs/SETTINGS.md
	sh tools/gen_settings.sh items $(SETTINGS_TSV) > src/nvn/settings_items.inc
	sh tools/gen_settings.sh presets $(SETTINGS_TSV) > src/nvn/presets.inc
	sh tools/gen_quirks.sh fields $(QUIRKS_TSV) > src/device/quirks_fields.h
	sh tools/gen_quirks.sh c $(QUIRKS_TSV) > src/device/quirks_table.inc
	sh tools/gen_quirks.sh md $(QUIRKS_TSV) > docs/QUIRKS.md
	sh tools/gen_pica_frag.sh src/pica/shaders/raster.frag > src/pica/shaders/raster_frag.h
# make settings-lint: report-only lint of settings tables against docs/SETTINGS-STANDARD.md (its selftest, then the
# library tables next to this module when present); never fails on a WARN (tools/settings_lint.sh --strict does)
settings-lint:
	tools/settings_lint_selftest.sh
	tools/settings_lint.sh tsv src/settings/settings.tsv $(wildcard ../input-host/src/settings/settings.tsv ../sys-host/src/settings/settings.tsv ../audio-host/src/settings/settings.tsv)
.PHONY: settings-lint
settings-check: $(B)/settings.ok i18n-check
$(B)/settings.ok: $(SETTINGS_TSV) src/settings/presets.tsv tools/gen_settings.sh $(SETTINGS_SRC) util/settings_table.c docs/SETTINGS.md src/nvn/settings_items.inc src/nvn/presets.inc \
                 $(QUIRKS_TSV) tools/gen_quirks.sh $(QUIRKS_GEN) tools/gen_pica_frag.sh src/pica/shaders/raster.frag src/pica/shaders/raster_frag.h
	@mkdir -p $(dir $@)
	@sh tools/gen_settings.sh check $(SETTINGS_TSV) $(SETTINGS_SRC)
	@sh tools/gen_settings.sh c $(SETTINGS_TSV) | cmp -s - util/settings_table.c || { echo "util/settings_table.c is stale: make settings" >&2; exit 1; }
	@sh tools/gen_settings.sh md $(SETTINGS_TSV) | cmp -s - docs/SETTINGS.md || { echo "docs/SETTINGS.md is stale: make settings" >&2; exit 1; }
	@sh tools/gen_settings.sh items $(SETTINGS_TSV) | cmp -s - src/nvn/settings_items.inc || { echo "src/nvn/settings_items.inc is stale: make settings" >&2; exit 1; }
	@sh tools/gen_settings.sh presets $(SETTINGS_TSV) | cmp -s - src/nvn/presets.inc || { echo "src/nvn/presets.inc is stale: make settings" >&2; exit 1; }
	@sh tools/gen_quirks.sh check $(QUIRKS_TSV) $(SETTINGS_SRC)
	@sh tools/gen_quirks.sh fields $(QUIRKS_TSV) | cmp -s - src/device/quirks_fields.h || { echo "src/device/quirks_fields.h is stale: make settings" >&2; exit 1; }
	@sh tools/gen_quirks.sh c $(QUIRKS_TSV) | cmp -s - src/device/quirks_table.inc || { echo "src/device/quirks_table.inc is stale: make settings" >&2; exit 1; }
	@sh tools/gen_quirks.sh md $(QUIRKS_TSV) | cmp -s - docs/QUIRKS.md || { echo "docs/QUIRKS.md is stale: make settings" >&2; exit 1; }
	@sh tools/gen_pica_frag.sh src/pica/shaders/raster.frag | cmp -s - src/pica/shaders/raster_frag.h || { echo "src/pica/shaders/raster_frag.h is stale: make settings" >&2; exit 1; }
	@touch $@
.PHONY: settings settings-check
# make quirks-retest: each driver quirk row with its probe and last retest date (re-run those probes after a driver update)
quirks-retest:
	@printf 'id\tprobe\tretest\tmatch (driver vendor version)\n'; sh tools/gen_quirks.sh probes $(QUIRKS_TSV)
.PHONY: quirks-retest
# make i18n-check (UI i18n M1, proposals/gfx-host/20261122-ui-i18n.md): every menu, HUD, toast and setup-screen text of
# this module (and of ../sys-host when it is next to it) has its line in strings/en.tsv, and every line there still has
# its text (tools/i18n_scan.sh, after its selftest). Part of settings-check.
i18n-check:
	@sh tools/i18n_scan_selftest.sh
	@sh tools/i18n_scan.sh check .
	@for m in $(patsubst %/strings/SOURCES,%,$(wildcard ../sys-host/strings/SOURCES)); do sh tools/i18n_scan.sh check $$m || exit 1; done
	@$(MAKE) --no-print-directory $(B)/i18n_gen
	@sh tools/i18n_gen_selftest.sh $(B)/i18n_gen
	@$(B)/i18n_gen -c $(I18N_TSV)

.PHONY: i18n-check

# examples/minimal.c: the library used alone (docs/STANDALONE.md). Runs only for a native build.
example: $(B)/example/minimal
$(B)/example/minimal: examples/minimal.c include/gfxhost.h $(B)/libgfxhost.a
	@mkdir -p $(dir $@)
	$(CC) -O1 -g -Iinclude -I$(SETDESC_INC) $(DEPINC) $< $(B)/libgfxhost.a -o $@ $(BRIDGE_LDLIBS) -ldl
ifeq ($(ARCH),$(HOSTARCH))
	$(B)/example/minimal
endif
.PHONY: example
