# sys-host. SPDX-License-Identifier: MIT
include $(dir $(lastword $(MAKEFILE_LIST)))../../shared/toolchain.mk   # zig cc + gnu23 / c++23 (shared/toolchain.mk)
#   make            libsyshost.a
#   make test       unit tests (tests/unit, fakes only: no game, no GPU, no audio device) + seam, settings and abi checks
#   make test-unit  unit tests only;  make test-golden  replay local recordings (tests/golden-local/, never committed)
#   make abi-check / abi-layout / seam-check / cross-check (Windows + macOS back-end files) / settings-check / settings-doc, vendor-hash
#   make example    build and run examples/minimal.c against libsyshost.a alone (docs/STANDALONE.md)
#   make package    build/pkg: library, header, LICENSE, THIRD_PARTY.md, licenses/MPLUS1p-OFL.txt
#   make tools      build/hhreplay (list or replay a recording), build/synth (write the synthetic recording), build/romfscheck, build/hwopusbench,
#                   build/fontprobe (which shared font this machine gives, per type; --card: test card PNGs + PASS/FAIL, --all-modes, --lang)
CC ?= cc
# HOSTCC: for the tools run during the build (bin2c); CC may be a cross compiler
HOSTCC ?= cc
CFLAGS ?= -O2 -g
B ?= build
# settings_desc.h + setdesc_conformance.h: the one copy (CONTRACTS.md 5); a build outside the monorepo sets it
SETDESC_INC ?= ../../shared/settings
# audio-host (modules/audio-host): the audio services are forwarded there (below)
AUDIOHOST_DIR ?= ../audio-host
# shared/plat: the OS primitives (header-only; research/winand-p2-design-20261214.md)
NXPLAT_INC ?= ../../shared/plat
NXPLAT_H := $(wildcard $(NXPLAT_INC)/*.h)
WFLAGS := $(CSTD) -Wall -Wextra -Wpedantic -Werror -I$(NXPLAT_INC)
GIT_REV := $(shell git rev-parse --short=12 HEAD 2>/dev/null || echo unknown)
LIBFLAGS := -fvisibility=hidden -fPIC

FRONT_SRC := $(wildcard src/front/*.c)
BACK_SRC := $(wildcard src/back/*.c)
# the platform layer (include/syshost_plat.h, CONTRACTS 4.4): one file per OS, each empty on the other OSes
PLAT_SRC := $(wildcard src/plat/*.c)
PLAT_OBJ := $(patsubst src/plat/%.c,$(B)/plat/%.o,$(PLAT_SRC))
PLAT_INC := -Iinclude -I$(SETDESC_INC) -Isrc/plat
GEN_FONT := $(B)/gen/font_bundled.c
GEN_BTN := $(B)/gen/font_buttons.c
FRONT_OBJ := $(patsubst src/front/%.c,$(B)/front/%.o,$(FRONT_SRC))
# the SDK API rows (src/sdk, CONTRACTS 4.9)
SDK_SRC := $(wildcard src/sdk/*.c)
SDK_OBJ := $(patsubst src/%.c,$(B)/%.o,$(SDK_SRC))
# zlib 1.3.1, inflate side only (third_party/zlib, zlib licence, unmodified): the zlib.* SDK rows (src/sdk/zlib.c).
# Built with Z_PREFIX (every symbol z_*), so it never meets a system libz in the same program.
ZLIB_DIR := third_party/zlib
ZLIB_SRC := $(addprefix $(ZLIB_DIR)/,adler32.c crc32.c inffast.c inflate.c inftrees.c zutil.c)
ZLIB_OBJ := $(patsubst $(ZLIB_DIR)/%.c,$(B)/zlib/%.o,$(ZLIB_SRC))
ZLIB_FLAGS := -DZ_PREFIX -DZ_SOLO -DNO_GZIP_FILES
SDK_OBJ += $(ZLIB_OBJ)
# IJG libjpeg 8c, decompression side (third_party/libjpeg, IJG licence, upstream .c/.h unmodified but jmorecfg.h:
# MAX_COMPONENTS 5 and BLOCK_SMOOTHING_SUPPORTED off, as the SDK build; jconfig.h and
# sh_jprefix.h are ours: one-byte boolean and 32-bit INT32 as in the SDK build, every symbol sh_*): the image.jpegdec
# SDK row (src/sdk/image_jpeg.c, memory backend src/sdk/image_jmem.c).
JPEG_DIR := third_party/libjpeg
JPEG_SRC := $(addprefix $(JPEG_DIR)/,jaricom.c jcomapi.c jdapimin.c jdapistd.c jdarith.c jdatasrc.c jdcoefct.c jdcolor.c \
  jddctmgr.c jdhuff.c jdinput.c jdmainct.c jdmarker.c jdmaster.c jdmerge.c jdpostct.c jdsample.c jerror.c jidctflt.c \
  jidctfst.c jidctint.c jmemmgr.c jquant1.c jquant2.c jutils.c)
JPEG_OBJ := $(patsubst $(JPEG_DIR)/%.c,$(B)/libjpeg/%.o,$(JPEG_SRC))
SDK_OBJ += $(JPEG_OBJ)
# the SDK diagnostics (include/syshost_diag.h, CONTRACTS 4.15: nn::diag reports, sead halts, the heap wrappers;
# bound by core/rt/binders/nxglue_rt_diag.h): in libsyshost.a, no dependency
DIAG_SRC := $(wildcard src/diag/*.c)
DIAG_OBJ := $(patsubst src/%.c,$(B)/%.o,$(DIAG_SRC))
BACK_OBJ := $(patsubst src/back/%.c,$(B)/back/%.o,$(BACK_SRC))
$(FRONT_OBJ) $(BACK_OBJ): $(NXPLAT_H)
# The seam (CONTRACTS section 5): the back end sees only its own folder; the front end sees the back end's header.
BACK_INC := -Isrc/back
FRONT_INC := -Iinclude -I$(SETDESC_INC) -Isrc/back -Isrc/front -I$(AUDIOHOST_DIR)/include
# (tests and tools encode test packets with the vendored libopus, now audio-host's)
OPUS_INC := -isystem $(AUDIOHOST_DIR)/third_party/opus/include

# ---- audio-host (modules/audio-host): the audio services sys-host forwards to (src/front/audio.c; calls go one way).
# Built by its own Makefile into $(B)/audio-host (libaudiohost.a, libaudiohost_core.a). sys-host sees only
# include/audiohost*.h. Since AH3 libsyshost.a carries no audio-host object: sys-host's own objects are
# $(B)/libsyshost_objs.a, and $(B)/libsyshost.a is a linker script naming that archive and audio-host's two (GNU ld /
# lld, ELF targets), so a port that links libsyshost.a alone keeps linking until it names the archives itself. On a
# non-ELF target (MinGW, Darwin: no linker scripts) libsyshost.a still bundles the objects (the old staging rule).
AH_B := $(abspath $(B))/audio-host
$(AH_B)/objects.txt: FORCE
	@$(MAKE) --no-print-directory -C $(AUDIOHOST_DIR) B=$(AH_B) CC="$(CC)" CFLAGS="$(CFLAGS)" all

all: $(B)/libsyshost.a

# The recorder tap (tools/rec/hhrec_tap.h): make SYSHOST_REC_TAP=1 builds a libsyshost.a that records (NXGLUE_DEBUG_TRACE=rec=<file>).
# Scratch builds only; the shipped library never has it.
ifneq ($(SYSHOST_REC_TAP),)
TAP_FLAGS := -DSYSHOST_REC_TAP
TAP_OBJ := $(B)/rec/hhrec.o $(B)/rec/hhrec_tap.o
$(B)/rec/%.o: tools/rec/%.c tools/rec/hhrec.h tools/rec/hhrec_tap.h include/syshost.h
	@mkdir -p $(@D)
	$(CC) $(CSTD) -Wall -Wextra -Werror -ffp-contract=off -Iinclude -I$(SETDESC_INC) $(CFLAGS) $(LIBFLAGS) -c $< -o $@
endif

$(B)/back/%.o: src/back/%.c $(wildcard src/back/*.h)
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) $(BACK_INC) -c $< -o $@
$(B)/plat/%.o: src/plat/%.c include/syshost.h include/syshost_plat.h include/syshost_plat_compat.h src/plat/plat_internal.h src/plat/cpu_x86.h src/plat/nxglue_logpolicy.h $(NXPLAT_H)
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) $(PLAT_INC) -c $< -o $@
$(B)/sdk/%.o: src/sdk/%.c include/syshost.h include/syshost_sdk.h include/nx_sdk_row.h $(wildcard src/sdk/*.h src/front/*.h)
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) $(FRONT_INC) -Isrc/sdk -c $< -o $@
$(B)/sdk/zlib.o: src/sdk/zlib.c include/syshost.h include/syshost_sdk.h include/nx_sdk_row.h $(wildcard src/sdk/*.h $(ZLIB_DIR)/*.h)
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) $(ZLIB_FLAGS) -isystem $(ZLIB_DIR) $(FRONT_INC) -Isrc/sdk -c $< -o $@
$(B)/sdk/image_jpeg.o $(B)/sdk/image_jmem.o: $(B)/sdk/%.o: src/sdk/%.c include/syshost.h include/syshost_sdk.h include/nx_sdk_row.h $(wildcard src/sdk/*.h src/front/*.h $(JPEG_DIR)/*.h)
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) -isystem $(JPEG_DIR) $(FRONT_INC) -Isrc/sdk -c $< -o $@
$(B)/libjpeg/%.o: $(JPEG_DIR)/%.c $(wildcard $(JPEG_DIR)/*.h)
	@mkdir -p $(@D)
	$(CC) -std=c99 -w $(CFLAGS) $(LIBFLAGS) -c $< -o $@
# (upstream C as is: its own warning set, not ours)
$(B)/zlib/%.o: $(ZLIB_DIR)/%.c $(wildcard $(ZLIB_DIR)/*.h)
	@mkdir -p $(@D)
	$(CC) -std=c99 -w $(CFLAGS) $(LIBFLAGS) $(ZLIB_FLAGS) -c $< -o $@
# the NUP reader's zstd decoder (shared/third_party/zstd, one copy for the tree: libzstd 1.5.7 decompress side, BSD-3-Clause, unmodified) is built
# into this one unit (zstd's single-file decoder defines), upstream C with its own warnings; symbols stay hidden
ZSTD_DIR ?= ../../shared/third_party/zstd
$(B)/front/nup_zstd.o: src/front/nup_zstd.c src/front/nup_zstd.h $(wildcard $(ZSTD_DIR)/*.h $(ZSTD_DIR)/*/*.h $(ZSTD_DIR)/*/*.c)
	@mkdir -p $(@D)
	$(CC) -std=c11 -w $(CFLAGS) $(LIBFLAGS) -I$(ZSTD_DIR) -I$(ZSTD_DIR)/common -Isrc/front -c $< -o $@
$(B)/diag/%.o: src/diag/%.c include/syshost_diag.h src/diag/diag_internal.h src/front/internal.h
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) $(FRONT_INC) -Isrc/diag -c $< -o $@
$(B)/front/%.o: src/front/%.c include/syshost.h $(wildcard src/front/*.h src/back/*.h $(AUDIOHOST_DIR)/include/*.h)
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) $(FRONT_INC) $(TAP_FLAGS) -DSYSHOST_GIT_REV='"$(GIT_REV)"' -c $< -o $@
# The rev in syshost_version_string(): instance.o is rebuilt when HEAD moves (the stamp changes only then)
REV_STAMP := $(B)/gen/git_rev
$(REV_STAMP): FORCE
	@mkdir -p $(@D); echo "$(GIT_REV)" | cmp -s - $@ || echo "$(GIT_REV)" > $@
$(B)/front/instance.o: $(REV_STAMP)
FORCE:
# The embedded fallback font (M PLUS 1p Regular, SIL OFL 1.1; third_party/fonts/MPLUS1p-OFL.txt travels with it)
$(B)/bin2c: tools/bin2c.c
	@mkdir -p $(@D)
	$(HOSTCC) -O1 $< -o $@
$(GEN_FONT): third_party/fonts/MPLUS1p-Regular.ttf $(B)/bin2c
	@mkdir -p $(@D)
	$(B)/bin2c $< syshost_font_mplus1p > $@
$(B)/gen/font_bundled.o: $(GEN_FONT)
	$(CC) -O1 $(LIBFLAGS) -c $< -o $@
# The button-prompt bank (our drawings CC BY 4.0, letters from DejaVu Sans Bold; tools/art/mkbuttonfont.py makes it at
# release time, docs/BUTTON-PROMPTS.md)
$(GEN_BTN): assets/buttons/syshost_buttons.ttf $(B)/bin2c
	@mkdir -p $(@D)
	$(B)/bin2c $< syshost_font_buttons > $@
$(B)/gen/font_buttons.o: $(GEN_BTN)
	$(CC) -O1 $(LIBFLAGS) -c $< -o $@
# the menu rows as shared settings lists (include/syshost_setdesc.h): public calls only, outside the front end
SETDESC_OBJ := $(B)/setdesc/setdesc.o
$(B)/setdesc/%.o: src/setdesc/%.c include/syshost.h include/syshost_setdesc.h $(SETDESC_INC)/settings_desc.h
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) -Iinclude -I$(SETDESC_INC) -c $< -o $@
HH_TARGET := $(shell $(CC) -dumpmachine 2>/dev/null)
HH_ELF := $(if $(filter %mingw32 %mingw32msvc %-w64-% %darwin% %apple%,$(HH_TARGET)),,1)
# The setup screen's own background loop and music (assets/setup/: our procedural art and music, CC BY 4.0,
# assets/setup/LICENSE-assets): embedded, decoded on first use (src/setupart, include/syshost_setup.h). The art is
# packed at release time by tools/art/mksetupbg.py; the music is the Ogg Vorbis loop, decoded by stb_vorbis
# (third_party/stb, public domain or MIT) compiled inside setup_music.c with internal linkage (warnings off there).
SETUPART_OBJ := $(B)/setupart/setup_art.o $(B)/setupart/setup_music.o $(B)/gen/setup_bg.o $(B)/gen/setup_music.o
$(B)/gen/setup_bg.c: assets/setup/setup_bg.nxbg $(B)/bin2c
	@mkdir -p $(@D)
	$(B)/bin2c $< syshost__setup_bg_data > $@
$(B)/gen/setup_music.c: assets/setup/setup_loop.ogg $(B)/bin2c
	@mkdir -p $(@D)
	$(B)/bin2c $< syshost__setup_music_data > $@
$(B)/gen/setup_bg.o $(B)/gen/setup_music.o: $(B)/gen/%.o: $(B)/gen/%.c
	$(CC) -O1 $(LIBFLAGS) -c $< -o $@
$(B)/setupart/setup_art.o: src/setupart/setup_art.c include/syshost_setup.h $(wildcard $(ZLIB_DIR)/*.h)
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) $(ZLIB_FLAGS) -isystem $(ZLIB_DIR) -Iinclude -I$(SETDESC_INC) -c $< -o $@
$(B)/setupart/setup_music.o: src/setupart/setup_music.c include/syshost_setup.h third_party/stb/stb_vorbis.c
	@mkdir -p $(@D)
	$(CC) -std=gnu11 -w $(CFLAGS) $(LIBFLAGS) -Isrc/setupart/shim -Iinclude -I$(SETDESC_INC) -c $< -o $@
# the game identity's image codec (src/img/img_codec.c, CONTRACTS 6.3): stb_image (JPEG only) + stb_image_write (PNG),
# third_party/stb, public domain or MIT, internal linkage, warnings off for this file only (unmodified vendor code)
IMG_OBJ := $(B)/img/img_codec.o
$(IMG_OBJ): src/img/img_codec.c src/front/img_codec.h third_party/stb/stb_image.h third_party/stb/stb_image_write.h
	@mkdir -p $(@D)
	$(CC) -std=gnu11 -w $(CFLAGS) $(LIBFLAGS) -c $< -o $@
$(B)/libsyshost_objs.a: $(TAP_OBJ) $(FRONT_OBJ) $(SDK_OBJ) $(DIAG_OBJ) $(BACK_OBJ) $(PLAT_OBJ) $(B)/gen/font_bundled.o $(B)/gen/font_buttons.o $(SETDESC_OBJ) $(SETUPART_OBJ) $(IMG_OBJ)
	@rm -f $@
	ar rcs $@ $(filter %.o,$^)
ifeq ($(HH_ELF),1)
$(B)/libsyshost.a: $(B)/libsyshost_objs.a $(AH_B)/objects.txt
	@echo '/* libsyshost.a (staging, AH3): sys-host + audio-host. Ports: name the three archives; this script goes at the cut. */' > $@.tmp
	@echo 'GROUP ( $(abspath $(B))/libsyshost_objs.a $(AH_B)/libaudiohost.a $(AH_B)/libaudiohost_core.a )' >> $@.tmp
	@mv $@.tmp $@
else
$(B)/libsyshost.a: $(B)/libsyshost_objs.a $(AH_B)/objects.txt
	@rm -f $@
	cp $(B)/libsyshost_objs.a $@ && ar qcs $@ $$(cat $(AH_B)/objects.txt)
endif

# ---- the movie HLE (include/syshost_movie.h, src/movie, CONTRACTS 4.14): its own archive, the only part of sys-host
# that needs FFmpeg (avformat avcodec avutil swscale). FFMPEG = a prefix with include/ and lib/ (default DEPS, else
# pkg-config). libsyshost.a never carries it; a port that plays movies builds `movie` and links the archive.
# r18: the archive needs FFmpeg's headers only; FFmpeg is loaded at run time (src/movie/movie_ff.h: the process's
# own if a port links it, else system / bundled by dlopen), so a port links the archive with -ldl and nothing else.
FFMPEG ?= $(DEPS)
FFMPEG_CFLAGS ?= $(if $(FFMPEG),-isystem $(FFMPEG)/include,$(shell pkg-config --cflags libavformat libavcodec libswscale 2>/dev/null))
FFMPEG_LIBS ?= $(if $(FFMPEG),-L$(FFMPEG)/lib -Wl$(comma)-rpath$(comma)$(FFMPEG)/lib) $(if $(FFMPEG),-lavformat -lavcodec -lavutil -lswscale,$(shell pkg-config --libs libavformat libavcodec libavutil libswscale 2>/dev/null))
comma := ,
FFMPEG_FOUND := $(shell printf '\043include <libavformat/avformat.h>\n' | $(CC) $(FFMPEG_CFLAGS) -E -x c - >/dev/null 2>&1 && echo 1)
# r19 (movie-ffmulti): the FFmpeg-facing code (movie.c, movie_ff.c, movie_hw.c) is compiled once per FFmpeg major
# against that major's headers (src/movie/movie_bk.h renames its globals), and src/movie/movie_sel.c (no FFmpeg
# headers) picks the FFmpeg at run time and with it the backend. MOVIE_MAJORS = the libavcodec majors built, newest
# first: 63 = FFmpeg 9 (FFMPEG, the bundled one), 62 = FFmpeg 8 (FFMPEG8), 61 = FFmpeg 7 (FFMPEG7). FFMPEG8 / FFMPEG7 =
# prefixes with include/ (and lib/ for the tests): default <FFMPEG>/ffmpeg<N> or <FFMPEG>/../ffmpeg<N> (nxglue-deps:
# x86_64/ffmpeg8, aarch64/ffmpeg8 next to aarch64/deps; ~/nxglue-deps/build-ffmpeg-majors.sh).
MOVIE_MAJORS ?= 63 62 61
FFMPEG8 ?= $(patsubst %/include/libavcodec/avcodec.h,%,$(firstword $(wildcard $(FFMPEG)/ffmpeg8/include/libavcodec/avcodec.h $(FFMPEG)/../ffmpeg8/include/libavcodec/avcodec.h)))
FFMPEG7 ?= $(patsubst %/include/libavcodec/avcodec.h,%,$(firstword $(wildcard $(FFMPEG)/ffmpeg7/include/libavcodec/avcodec.h $(FFMPEG)/../ffmpeg7/include/libavcodec/avcodec.h)))
MOVIE_INC_63 = $(if $(FFMPEG_FOUND),$(FFMPEG_CFLAGS))
MOVIE_INC_62 = $(if $(FFMPEG8),-isystem $(FFMPEG8)/include)
MOVIE_INC_61 = $(if $(FFMPEG7),-isystem $(FFMPEG7)/include)
MOVIE_LIBDIR_63 = $(MOVIE_FFMPEG_LIBDIR)
MOVIE_LIBDIR_62 = $(if $(FFMPEG8),$(abspath $(FFMPEG8))/lib)
MOVIE_LIBDIR_61 = $(if $(FFMPEG7),$(abspath $(FFMPEG7))/lib)
MOVIE_BASE := $(CSTD) -Wall -Wextra -Werror -I$(NXPLAT_INC) $(CFLAGS) $(LIBFLAGS) -Iinclude -I$(SETDESC_INC)
MOVIE_HDRS := include/syshost_movie.h include/syshost_movie_loop.h src/movie/movie_ff.h src/movie/movie_hw.h src/movie/movie_zc.h src/movie/movie_bk.h src/movie/movie_backend.h  src/movie/movie_tcman.h include/syshost_movie_transcode.h src/movie/movie_colour.h $(NXPLAT_H)
MOVIE_BK_OBJ := $(foreach m,$(MOVIE_MAJORS),$(B)/movie/ff$(m)/movie.o $(B)/movie/ff$(m)/movie_ff.o $(B)/movie/ff$(m)/movie_hw.o $(B)/movie/ff$(m)/movie_zc.o $(B)/movie/ff$(m)/movie_loop.o) $(foreach m,$(MOVIE_MAJORS),$(B)/movie/ff$(m)/movie_tc.o)
MOVIE_TFLAGS = $(CSTD) -Wall -Wextra -Werror -I$(NXPLAT_INC) -Iinclude -I$(SETDESC_INC) -Itests $(CFLAGS)
define MOVIE_BK_RULES
$(B)/movie/ff$(1)/%.o: src/movie/%.c $(MOVIE_HDRS) src/front/nxglue_profile.h
	@mkdir -p $$(@D)
	@[ -n "$$(MOVIE_INC_$(1))" ] || { echo "sys-host movie: no FFmpeg headers for libavcodec $(1) (63: FFMPEG=<prefix> or DEPS; 62: FFMPEG8; 61: FFMPEG7; or leave it out of MOVIE_MAJORS)" >&2; exit 1; }
	$$(CC) $$(MOVIE_BASE) $$(MOVIE_INC_$(1)) -DMOVIE_BK=$(1) -DMOVIE_BK_IMPL -include src/movie/movie_bk.h -c $$< -o $$@
$(B)/tests/t_movie_colour_$(1): tests/movie/t_movie_colour.c tests/th.h $(MOVIE_HDRS) $(B)/libsyshost_movie.a
	@mkdir -p $$(@D)
	$$(CC) $$(MOVIE_TFLAGS) $$(MOVIE_INC_$(1)) -DMOVIE_BK=$(1) -include src/movie/movie_bk.h $$< $(B)/libsyshost_movie.a -ldl -lpthread -lm -o $$@
$(B)/tests/t_movie_hw_$(1): tests/movie/t_movie_hw.c tests/th.h $(MOVIE_HDRS) $(B)/libsyshost_movie.a
	@mkdir -p $$(@D)
	$$(CC) $$(MOVIE_TFLAGS) $$(MOVIE_INC_$(1)) -DMOVIE_BK=$(1) -include src/movie/movie_bk.h $$< $(B)/libsyshost_movie.a -ldl -lpthread -lm -o $$@
$(B)/tests/movie_bench_$(1): tests/movie/movie_bench.c $(MOVIE_HDRS) $(B)/libsyshost_movie.a
	@mkdir -p $$(@D)
	$$(CC) $$(MOVIE_TFLAGS) $$(MOVIE_INC_$(1)) -DMOVIE_BK=$(1) -include src/movie/movie_bk.h $$< $(B)/libsyshost_movie.a -ldl -lpthread -lm -o $$@
endef
$(foreach m,$(MOVIE_MAJORS),$(eval $(call MOVIE_BK_RULES,$(m))))
$(B)/movie/movie_sel.o: src/movie/movie_sel.c include/syshost_movie.h include/syshost_movie_loop.h include/syshost_movie_transcode.h src/movie/movie_backend.h src/movie/movie_tcman.h src/front/nxglue_profile.h $(NXPLAT_H)
	@mkdir -p $(@D)
	$(CC) $(MOVIE_BASE) '-DMOVIE_SEL_MAJORS=$(foreach m,$(MOVIE_MAJORS),X($(m)))' -c $< -o $@
$(B)/libsyshost_movie.a: $(B)/movie/movie_sel.o $(MOVIE_BK_OBJ)
	rm -f $@ && $(AR) rcs $@ $^
movie: $(B)/libsyshost_movie.a
$(B)/tests/t_movie: tests/movie/t_movie.c tests/th.h include/syshost_movie.h $(B)/libsyshost_movie.a
	@mkdir -p $(@D)
	$(CC) $(MOVIE_TFLAGS) $(FFMPEG_CFLAGS) $< $(B)/libsyshost_movie.a -Wl$(comma)--no-as-needed $(FFMPEG_LIBS) -ldl -lpthread -lm -o $@
# t_movie_tc: the per-box transcode through its public calls (no FFmpeg linked; T_FFMPEG_DIR per major); also a tool
$(B)/tests/t_movie_tc: tests/movie/t_movie_tc.c tests/th.h include/syshost_movie_transcode.h src/movie/movie_tcman.h $(B)/libsyshost_movie.a
	@mkdir -p $(@D)
	$(CC) $(CSTD) -Wall -Wextra -Werror -Iinclude -Itests $(CFLAGS) $< $(B)/libsyshost_movie.a -ldl -lpthread -lm -o $@
# t_movie_loop: the host-side loop player through the public calls only (no FFmpeg headers, none linked: the dispatcher
# loads each major from T_FFMPEG_DIR); -rdynamic so the dlopen'ed FFmpeg allocates through the test's counting malloc
$(B)/tests/t_movie_loop: tests/movie/t_movie_loop.c tests/th.h include/syshost_movie_loop.h $(B)/libsyshost_movie.a
	@mkdir -p $(@D)
	$(CC) $(CSTD) -Wall -Wextra -Werror -Iinclude -I$(SETDESC_INC) -Itests $(CFLAGS) -rdynamic $< $(B)/libsyshost_movie.a -ldl -lpthread -lm -o $@
# t_movie_hw_<major> / movie_bench_<major>: the loader and the decoder seam of one backend, built with NO FFmpeg linked
# (the library loads that major from T_FFMPEG_DIR at run time). movie_bench = the FFmpeg 9 one (as before r19).
$(B)/tests/movie_bench: $(B)/tests/movie_bench_63
	cp $< $@
movie-bench: $(foreach m,$(MOVIE_MAJORS),$(B)/tests/movie_bench_$(m)) $(B)/tests/movie_bench
MOVIE_FFMPEG_LIBDIR ?= $(if $(FFMPEG),$(abspath $(FFMPEG))/lib,$(shell pkg-config --variable=libdir libavcodec 2>/dev/null))
# make test runs them when FFmpeg is found (G0 passes DEPS); otherwise one SKIP line
test-movie:
	@if [ -n "$(FFMPEG_FOUND)" ]; then $(MAKE) --no-print-directory $(B)/tests/t_movie $(B)/tests/t_movie_loop $(B)/tests/t_movie_tc $(foreach m,$(MOVIE_MAJORS),$(B)/tests/t_movie_hw_$(m) $(B)/tests/t_movie_colour_$(m)) && \
	  { $(B)/tests/t_movie > $(B)/tests/t_movie.log 2>&1; rc=$$?; grep -E '^(PASS|FAIL|SKIP|XFAIL|XPASS) ' $(B)/tests/t_movie.log; \
	    [ $$rc = 0 ] || { head -60 $(B)/tests/t_movie.log; echo "test-movie: FAILED"; exit 1; }; } && \
	  for m in $(MOVIE_MAJORS); do \
	    case $$m in 63) d='$(MOVIE_LIBDIR_63)';; 62) d='$(MOVIE_LIBDIR_62)';; 61) d='$(MOVIE_LIBDIR_61)';; *) d=;; esac; \
	    T_FFMPEG_DIR="$$d" T_MOVIE_DATA=tests/movie/data $(B)/tests/t_movie_hw_$$m > $(B)/tests/t_movie_hw_$$m.log 2>&1; rc=$$?; \
	    grep -E '^(PASS|FAIL|SKIP|XFAIL|XPASS) ' $(B)/tests/t_movie_hw_$$m.log | sed "s/^/[ff$$m] /"; \
	    [ $$rc = 0 ] || { grep -E 'FAIL|failed|movie' $(B)/tests/t_movie_hw_$$m.log | head -60; echo "test-movie: FAILED (t_movie_hw_$$m)"; exit 1; }; \
	    T_FFMPEG_DIR="$$d" T_MOVIE_DATA=tests/movie/data $(B)/tests/t_movie_loop > $(B)/tests/t_movie_loop_$$m.log 2>&1; rc=$$?; \
	    grep -E '^(PASS|FAIL|SKIP|XFAIL|XPASS|loop-allocs) ' $(B)/tests/t_movie_loop_$$m.log | sed "s/^/[ff$$m] /"; \
	    [ $$rc = 0 ] || { grep -E 'FAIL|failed|movie|loop' $(B)/tests/t_movie_loop_$$m.log | head -60; echo "test-movie: FAILED (t_movie_loop, ff$$m)"; exit 1; }; \
	    T_FFMPEG_DIR="$$d" T_MOVIE_DATA=tests/movie/data $(B)/tests/t_movie_tc > $(B)/tests/t_movie_tc_$$m.log 2>&1; rc=$$?; \
	    grep -E '^(PASS|FAIL|SKIP|XFAIL|XPASS) ' $(B)/tests/t_movie_tc_$$m.log | sed "s/^/[ff$$m] /"; \
	    [ $$rc = 0 ] || { grep -E 'FAIL|failed|movie|plan|run' $(B)/tests/t_movie_tc_$$m.log | head -60; echo "test-movie: FAILED (t_movie_tc, ff$$m)"; exit 1; }; \
	    T_FFMPEG_DIR="$$d" T_MOVIE_DATA=tests/movie/data $(B)/tests/t_movie_colour_$$m > $(B)/tests/t_movie_colour_$$m.log 2>&1; rc=$$?; \
	    grep -E '^(PASS|FAIL|SKIP|XFAIL|XPASS) ' $(B)/tests/t_movie_colour_$$m.log | sed "s/^/[ff$$m] /"; \
	    [ $$rc = 0 ] || { grep -E 'FAIL|failed|colour' $(B)/tests/t_movie_colour_$$m.log | head -60; echo "test-movie: FAILED (t_movie_colour_$$m)"; exit 1; }; \
	  done; \
	else echo "SKIP test-movie: FFmpeg headers not found (DEPS=<prefix>)"; fi

# ---- tests
UNIT_TESTS := $(patsubst tests/unit/%.c,%,$(wildcard tests/unit/t_*.c))
TEST_SUPPORT := tests/fake/fake.c tools/rec/hhrec.c tools/rec/replay.c tests/golden/synth.c $(B)/gen/settings_rows.c
TEST_HDRS := tests/th.h tests/fake/fake.h tools/rec/hhrec.h tools/rec/replay.h tests/golden/synth.h include/syshost.h \
             include/syshost_plat.h $(wildcard src/front/*.h src/back/*.h src/plat/*.h)
# the settings table as C (tests/unit/t_menu.c compares it with the menu rows)
$(B)/gen/settings_rows.c: src/settings/settings.tsv tools/gen_settings.sh tools/settings.conf
	@mkdir -p $(@D)
	sh tools/gen_settings.sh c src/settings/settings.tsv > $@
TFLAGS := $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE -I$(NXPLAT_INC) $(FRONT_INC) $(OPUS_INC) -Itests/fake -Itools/rec -Isrc/sdk

$(B)/tests/%: tests/unit/%.c $(TEST_SUPPORT) $(TEST_HDRS) $(B)/libsyshost.a
	@mkdir -p $(@D)
	$(CC) $(TFLAGS) $(CFLAGS) $< $(TEST_SUPPORT) $(B)/libsyshost.a -lpthread -ldl -lm -o $@
GD_BAD := 1 2 3 4 5 6
# the game-data plug-in test loads the example plug-in (examples/gamedata_plugin, a test fixture) by its path
$(B)/tests/t_gamedata_plugin: tests/unit/t_gamedata_plugin.c $(TEST_SUPPORT) $(TEST_HDRS) include/nxglue_gamedata.h $(B)/libsyshost.a $(B)/nxglue-gamedata-example.so $(B)/xmp_pack $(foreach i,$(GD_BAD),$(B)/gdbad/nxglue-gamedata-bad$(i).so)
	@mkdir -p $(@D)
	$(CC) $(TFLAGS) -Isrc/front $(CFLAGS) -DEXAMPLE_PLUGIN='"$(abspath $(B))/nxglue-gamedata-example.so"' $< $(TEST_SUPPORT) $(B)/libsyshost.a -lpthread -ldl -lm -o $@
# the example game-data plug-in (include/nxglue_gamedata.h alone, no library) and its stream packer: test fixtures, never shipped
$(B)/nxglue-gamedata-example.so: examples/gamedata_plugin/nxgd_example.c include/nxglue_gamedata.h
	@mkdir -p $(@D)
	$(CC) -std=c11 -Wall -Wextra -Werror -fPIC -shared -fvisibility=hidden -Iinclude -I$(SETDESC_INC) $(CFLAGS) $< -o $@
$(B)/gdbad/nxglue-gamedata-bad%.so: examples/gamedata_plugin/nxgd_example.c include/nxglue_gamedata.h
	@mkdir -p $(@D)
	$(CC) -std=c11 -Wall -Wextra -Werror -fPIC -shared -fvisibility=hidden -Iinclude -I$(SETDESC_INC) $(CFLAGS) -DNXGD_EXAMPLE_BAD=$* $< -o $@
$(B)/xmp_pack: examples/gamedata_plugin/xmp_pack.c
	@mkdir -p $(@D)
	$(CC) -std=c11 -Wall -Wextra -Werror $(CFLAGS) $< -o $@
# the platform layer's tests also see its internal header (the fatal message builder)
$(B)/tests/t_plat: tests/unit/t_plat.c $(TEST_SUPPORT) $(TEST_HDRS) $(B)/libsyshost.a
	@mkdir -p $(@D)
	$(CC) $(TFLAGS) -Isrc/plat $(CFLAGS) $< $(TEST_SUPPORT) $(B)/libsyshost.a -lpthread -ldl -lm -o $@

# the font card test (synthetic font, no OS font) links the card code on top of the common support
$(B)/tests/t_fontcard: tests/unit/t_fontcard.c $(B)/fontcard.o tools/fontcard.h $(TEST_SUPPORT) $(TEST_HDRS) $(B)/libsyshost.a
	@mkdir -p $(@D)
	$(CC) $(TFLAGS) -Itools $(CFLAGS) $< $(B)/fontcard.o $(TEST_SUPPORT) $(B)/libsyshost.a -lpthread -lm -o $@

# the NUP test makes its zstd files with libzstd from DEPS (test only): $(DEPS)/include/zstd.h + $(DEPS)/lib/libzstd.a,
# a static per-arch build (~/nxglue-deps/build-zstd.sh, zstd 1.5.7, zig 0.17.0). No host pkg-config: a host libzstd
# is the wrong arch for ARCH=aarch64 and absent on some build hosts. Without both files those cases SKIP.
NUP_ZSTD_DIR := $(if $(DEPS),$(if $(wildcard $(DEPS)/include/zstd.h),$(if $(wildcard $(DEPS)/lib/libzstd.a),$(DEPS))))
NUP_TZSTD := $(if $(NUP_ZSTD_DIR),-DHAVE_LIBZSTD -idirafter $(NUP_ZSTD_DIR)/include)
NUP_TZSTD_LIB := $(if $(NUP_ZSTD_DIR),$(NUP_ZSTD_DIR)/lib/libzstd.a)
# the game identity test draws its JPEG and reads the PNG back with the vendored stb headers (third_party/stb)
$(B)/tests/t_identity: tests/unit/t_identity.c $(TEST_SUPPORT) $(TEST_HDRS) third_party/stb/stb_image.h third_party/stb/stb_image_write.h $(B)/libsyshost.a
	@mkdir -p $(@D)
	$(CC) $(TFLAGS) -isystem third_party/stb $(CFLAGS) $< $(TEST_SUPPORT) $(B)/libsyshost.a -lpthread -ldl -lm -o $@
$(B)/tests/t_nup: tests/unit/t_nup.c $(TEST_SUPPORT) $(TEST_HDRS) include/syshost_nup.h $(B)/libsyshost.a
	@mkdir -p $(@D)
	$(CC) $(TFLAGS) $(NUP_TZSTD) $(CFLAGS) $< $(TEST_SUPPORT) $(B)/libsyshost.a $(NUP_TZSTD_LIB) -lpthread -lm -o $@
# the virtual RomFS test checks against the ports' image writer (tests/ref/romfs_build_ref.c)
$(B)/tests/t_romfs: tests/unit/t_romfs.c tests/ref/romfs_build_ref.c tests/ref/romfs_build_ref.h include/syshost_romfs.h $(TEST_SUPPORT) $(TEST_HDRS) $(B)/libsyshost.a
	@mkdir -p $(@D)
	$(CC) $(TFLAGS) $(CFLAGS) $< tests/ref/romfs_build_ref.c $(TEST_SUPPORT) $(B)/libsyshost.a -lpthread -lm -o $@

test-unit: $(addprefix $(B)/tests/,$(UNIT_TESTS))
	@rc=0; for t in $(UNIT_TESTS); do $(B)/tests/$$t > $(B)/tests/$$t.log 2>&1 || rc=1; \
	  grep -E '^(PASS|FAIL|SKIP|XFAIL|XPASS) ' $(B)/tests/$$t.log; done; \
	  cat $(B)/tests/*.log | awk '/^th-summary/ { for (i = 3; i <= NF; i++) { split($$i, kv, "="); s[kv[1]] += kv[2] } } \
	    END { printf "test-unit: total=%d pass=%d fail=%d skip=%d xfail=%d xpass=%d\n", s["total"], s["pass"], s["fail"], s["skip"], s["xfail"], s["xpass"] }'; \
	  [ $$rc = 0 ] || { for l in $$(grep -lE '^(FAIL|XPASS) ' $(B)/tests/*.log); do echo "== $$l"; head -60 $$l; done; \
	                    echo "test-unit: FAILED"; }; exit $$rc

test: test-unit test-movie sdk-lint route-check-test seam-check settings-check vendor-hash vendor-check abi-check cross-check
	@echo "make test: ok"

# ---- tools: replay and the synthetic recording
tools: $(B)/hhreplay $(B)/synth $(B)/fontprobe $(B)/romfscheck $(B)/hwopusbench $(B)/nxglue-gamedata-example.so $(B)/xmp_pack
# hwopusbench [seconds] [kbit/s per channel]: CPU cost of hwopus decoding through the IPC path (synthetic packets)
$(B)/hwopusbench: tools/hwopus_bench.c tests/fake/fake.c $(TEST_HDRS) $(B)/libsyshost.a
	@mkdir -p $(@D)
	$(CC) $(TFLAGS) $(CFLAGS) tools/hwopus_bench.c tests/fake/fake.c $(B)/libsyshost.a -lpthread -lm -o $@
# fontprobe [type...]: which shared font this machine gives (real OS source), for boards and bug reports
# fontprobe --card: test cards and a per-type PASS/FAIL (tools/fontcard.c, stb_truetype + stb_image_write, public domain, third_party/stb)
$(B)/fontcard.o: tools/fontcard.c tools/fontcard.h third_party/stb/stb_truetype.h third_party/stb/stb_image_write.h
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) -isystem third_party/stb -Itools $(CFLAGS) -c tools/fontcard.c -o $@
$(B)/fontprobe: tools/fontprobe.c tools/fontcard.h include/syshost.h $(B)/libsyshost.a $(B)/fontcard.o
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) -D_GNU_SOURCE -Iinclude -I$(SETDESC_INC) -Itools $(CFLAGS) tools/fontprobe.c $(B)/fontcard.o $(B)/libsyshost.a -ldl -lpthread -lm -o $@
# romfscheck <romfs folder> | --image <file> | --root <game folder> [--read] [--bench] [--hash] [--write <file>]: the virtual image
$(B)/romfscheck: tools/romfscheck.c include/syshost_romfs.h include/syshost_gamedata.h include/nxglue_gamedata.h include/syshost_nup.h include/syshost_mods.h $(B)/libsyshost.a
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) -Iinclude -I$(SETDESC_INC) $(CFLAGS) tools/romfscheck.c $(B)/libsyshost.a -lpthread -ldl -lm -o $@
$(B)/hhreplay: tools/rec/hhreplay.c tools/rec/replay.c tools/rec/hhrec.c tests/fake/fake.c $(TEST_HDRS) $(B)/libsyshost.a
	@mkdir -p $(@D)
	$(CC) $(TFLAGS) $(CFLAGS) tools/rec/hhreplay.c tools/rec/replay.c tools/rec/hhrec.c tests/fake/fake.c $(B)/libsyshost.a -lpthread -lm -o $@
$(B)/synth: tests/golden/synth.c tools/rec/hhrec.c tools/rec/hhrec.h
	@mkdir -p $(@D)
	$(CC) $(TFLAGS) $(CFLAGS) -DSYNTH_MAIN tests/golden/synth.c tools/rec/hhrec.c -lpthread -o $@

# Golden tests: each row of tests/golden/expect.tsv names a local recording (tests/golden-local/<name>.hhrec, made
# from the user's own game; never committed), the root to replay, masks, and whether it must pass or is an expected
# failure until its milestone. A missing recording is a SKIP.
test-golden: $(B)/hhreplay
	@sh tools/rec/golden.sh $(B)/hhreplay tests/golden/expect.tsv tests/golden-local

# ---- checks
# tools/route_check.py (the arrival check of a run log, docs/WARP.md) on synthetic logs
route-check-test:
	@sh tests/route/run.sh
# the SDK rows' c++filt lint (CONTRACTS 4.9): each row's demangled parameter list gives its sig
$(B)/tests/sdk_dump: tests/sdk/sdk_dump.c include/syshost_sdk.h include/nx_sdk_row.h $(B)/libsyshost.a
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) -Iinclude -I$(SETDESC_INC) $(CFLAGS) $< $(B)/libsyshost.a -lpthread -lm -o $@
sdk-lint: $(B)/tests/sdk_dump
	@sh tests/sdk_lint.sh $(B)/tests/sdk_dump
seam-check:
	@CC="$(CC)" sh tools/seam_check.sh src/back && CC="$(CC)" sh tools/seam_check.sh --selftest
# the Windows and macOS back-end files, compiled for those targets (syntax only; no SDK headers needed)
cross-check:
	@NXGLUE_WINCC="$(NXGLUE_WINCC)" sh tools/cross_check.sh
# a distributable layout: library, header, licences (the embedded font's OFL text travels with the library)
package: all
	rm -rf $(B)/pkg && mkdir -p $(B)/pkg/include $(B)/pkg/lib $(B)/pkg/licenses
	cp include/syshost.h include/syshost_sdk.h include/nx_sdk_row.h include/syshost_dump.h include/syshost_plat.h include/syshost_plat_compat.h include/syshost_savebak.h include/syshost_nfp.h include/syshost_irs.h include/syshost_account.h include/syshost_warp.h include/syshost_romfs.h include/syshost_gamedata.h include/nxglue_gamedata.h include/syshost_nup.h include/syshost_mods.h include/syshost_sysdata.h include/syshost_setup.h include/syshost_paths.h include/syshost_setdesc.h $(B)/pkg/include/ && mkdir -p $(B)/pkg/include/settings && cp $(SETDESC_INC)/settings_desc.h $(B)/pkg/include/settings/ && cp $(B)/libsyshost_objs.a $(B)/pkg/lib/libsyshost.a && cp $(AH_B)/libaudiohost.a $(AH_B)/libaudiohost_core.a $(B)/pkg/lib/
	cp LICENSE THIRD_PARTY.md $(B)/pkg/ && cp $(ZSTD_DIR)/LICENSE $(B)/pkg/licenses/zstd-LICENSE.txt && cp third_party/fonts/MPLUS1p-OFL.txt third_party/fonts/DejaVu-LICENSE.txt $(B)/pkg/licenses/ && cp $(ZLIB_DIR)/LICENSE $(B)/pkg/licenses/zlib-LICENSE.txt && cp $(JPEG_DIR)/README $(B)/pkg/licenses/libjpeg-README.txt && cp $(AUDIOHOST_DIR)/third_party/opus/COPYING $(B)/pkg/licenses/opus-COPYING.txt
settings-check:
	@sh tools/gen_settings.sh check src/settings/settings.tsv $(FRONT_SRC) $(BACK_SRC) $(PLAT_SRC)
	@sh tools/gen_settings.sh md src/settings/settings.tsv | cmp -s - docs/SETTINGS.md || \
	  { echo "settings-check: docs/SETTINGS.md is stale (make settings-doc)"; exit 1; }
	@sh tools/gen_menu.sh rows src/settings/settings.tsv | cmp -s - src/front/menu_rows.inc || \
	  { echo "settings-check: src/front/menu_rows.inc is stale (make settings-doc)"; exit 1; }
	@sh tools/gen_menu.sh flags src/settings/settings.tsv | cmp -s - src/setdesc/menu_flags.inc || \
	  { echo "settings-check: src/setdesc/menu_flags.inc is stale (make settings-doc)"; exit 1; }
# the generated files of the settings table: docs/SETTINGS.md and the menu rows (tools/gen_menu.sh, docs/SETTINGS-FORMAT.md)
settings-doc:
	sh tools/gen_settings.sh md src/settings/settings.tsv > docs/SETTINGS.md
	sh tools/gen_menu.sh rows src/settings/settings.tsv > src/front/menu_rows.inc
	sh tools/gen_menu.sh flags src/settings/settings.tsv > src/setdesc/menu_flags.inc
# files other libraries vendor byte-identical: their hashes are recorded in tools/vendor-out.sha256
VENDOR_OUT := tools/gen_settings.sh tests/th.h
vendor-hash:
	@sha256sum -c --quiet tools/vendor-out.sha256 && echo "vendor-hash: $(words $(VENDOR_OUT)) exported file(s) match tools/vendor-out.sha256" || \
	  { echo "vendor-hash: an exported file changed: make vendor-hash-update, then update every consumer (docs/SETTINGS-FORMAT.md)"; exit 1; }
vendor-hash-update:
	sha256sum $(VENDOR_OUT) > tools/vendor-out.sha256
# files sys-host vendors byte-identical from another library: tools/vendored.sha256 (settings_desc.h is not one: it is
# read from SETDESC_INC, the one copy in shared/settings; the package puts it in include/settings/)
vendor-check:
	@sha256sum -c --quiet tools/vendored.sha256 && echo "vendor-check: vendored file(s) match tools/vendored.sha256" || \
	  { echo "vendor-check: a vendored file differs from its recorded hash (copy the origin's bytes)"; exit 1; }
abi-check:
	@sh tools/abi_check.sh
abi-layout:
	python3 tools/gen_abi_layout.py gcc nm tests/abi/layout_lp64.h
	python3 tools/gen_abi_layout.py arm-linux-gnueabihf-gcc arm-linux-gnueabihf-nm tests/abi/layout_ilp32.h

clean:
	rm -rf $(B)

.PHONY: movie movie-bench test-movie example FORCE sdk-lint vendor-check package cross-check all test test-unit test-golden tools seam-check settings-check settings-doc vendor-hash vendor-hash-update vendor-hash vendor-hash-update abi-check abi-layout clean

# examples/minimal.c: the library used alone (docs/STANDALONE.md)
example: $(B)/example/minimal
	$(B)/example/minimal
$(B)/example/minimal: examples/minimal.c include/syshost.h $(B)/libsyshost.a
	@mkdir -p $(@D)
	$(CC) $(CSTD) -Wall -Wextra -Werror -Iinclude -I$(SETDESC_INC) $< $(B)/libsyshost.a -o $@ -lpthread -lm

# precheck (gate PRE, seconds, no build): the platform ratchet: no new OS #ifdef or direct OS primitive call outside the
# back ends (shared/plat/ratchet.sh; winand P2)
precheck: plat-ratchet
plat-ratchet:
	@sh $(NXPLAT_INC)/ratchet.sh sys-host
.PHONY: precheck plat-ratchet
