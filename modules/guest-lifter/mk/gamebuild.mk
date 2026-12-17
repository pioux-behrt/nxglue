# mk/gamebuild.mk: writes a port's build profile for tools/gamebuild (CONTRACTS r7). SPDX-License-Identifier: MIT
# Included by mk/guestlifter.mk (it uses its profile values). A port sets, then runs `make guestlifter-gamebuild-profile`:
#   GAMEBUILD_PROFILE_OUT  where to write it (default $(B)/gamebuild.profile, else build/gamebuild.profile); paths in it
#                          are relative to that file's folder unless absolute (the dist step copies the files it names)
#   GAMEBUILD_ID           the GAMELIB_ID this app needs (required)
#   GAMEBUILD_LIB          library file name (myport_game.so)
#   GAMEBUILD_CFLAGS       generated-code compile flags without -I (the port's GENFLAGS minus include paths)
#   GAMEBUILD_LINK         link flags (-shared -fuse-ld=lld ...)
#   GAMEBUILD_ENTRY        the port's entry file (tools/gamelib_entry.c)
#   GAMEBUILD_INCLUDE      header folders the generated code and the entry include (space-separated)
#   GAMEBUILD_GENERATOR    the generator command ({builder}/glgen/glgen a64: the C++ generator a builder ships)
#   GAMEBUILD_MODULES      the library's table order (default: the profile's module list without module_alias ones)
#   GAMEBUILD_OPTIONAL     modules a dump may lack (default subsdk0 when the profile has it)
#   GAMEBUILD_CC           compiler command (default: the builder's zig: {builder}/zig/zig cc)
#   GAMEBUILD_TARGET       target triple (default: the tool's host)
#   GAMEBUILD_PATCHES      the port's patch table (game_patches.tsv, the data form glgen reads), or none (r8)
#   GAMEBUILD_CACHE_MB     the object cache's prune cap in MB (default: 2 x one build + 64 MB; r8)
#   GAMEBUILD_SDKBIND      the SDK bind tool command (default {builder}/bin/sdkbind); with the profile's sdk_bind not off
#                          the profile gets sdk_bind / sdk_bind_deny / sdkbind_profile and gamebuild runs it before the
#                          generator (r11)
#   GAMEBUILD_SDK_KEEP     1: dual build (sdkbind --keep, gen.py --hle-keep)
#   GAMEBUILD_SDK_INCLUDE  header folders thunks.c needs besides the include list (core/rt, sys-host)
#   GAMEBUILD_HINTS        extra key = value lines (ram_per_job_mb, ram_floor_mb, work_mb, lib_mb, c_bytes, weights,
#                          cflags_v2, cflags_v3), separated by ';'
# The generator arguments are the profile's (GL_GENARGS minus --jobs and --cold-keep: a player's machine has no keep
# list), so the tool passes exactly what `make gen` used and what GAMELIB_ID encodes.
# Defaults (gamebuild-move B0, 11-27): a port that names its library GAMELIB, its id GAMELIB_ID, its generated-code
# flags GENFLAGS and its link GAMELIB_SHARED sets nothing here; any of them may still be set.
#   GAMEBUILD_CFLAGS   GENFLAGS minus every -I (the -D / -W / -O / arch words stay: what make compiles with)
#   GAMEBUILD_INCLUDE  the -I folders of GENFLAGS, in order (the a32 ones too), else the library include + runtime
#   GAMEBUILD_GENERATOR glgen a32 for a profile with arch = a32, else glgen a64
#   GAMEBUILD_PATCHES  the profile's patch table(s) as make gen passes them (game_patches.tsv [+ _local.tsv]), or none;
#                      a .py table is refused (no Python in builds, owner 11-21: convert it to .tsv first)
#   GAMEBUILD_HINTS    c_bytes + weights measured from the generated C when $(GUESTLIFTER_GEN) holds it
# `make guestlifter-gamebuild-kit` writes the profile with relative paths plus the files it names in gamebuild-src/
# next to it (headers of each include folder, the entry, the HLE list, the patch tables), so the exe folder can be
# copied to a board; no path of the build machine stays in it. No game code goes in the kit.
GAMEBUILD_PROFILE_OUT ?= $(if $(B),$(B),build)/gamebuild.profile
GAMEBUILD_ID          ?= $(GAMELIB_ID)
GAMEBUILD_LIB         ?= $(notdir $(GAMELIB))
GAMEBUILD_CFLAGS      ?= $(strip $(filter-out -I%,$(GENFLAGS)))
GAMEBUILD_LINK        ?= $(GAMELIB_SHARED)
GAMEBUILD_ENTRY       ?= tools/gamelib_entry.c
GAMEBUILD_INCLUDE     ?= $(or $(patsubst -I%,%,$(filter -I%,$(GENFLAGS))),$(GUESTLIFTER_INCDIR)/guestlifter runtime)
GAMEBUILD_GENERATOR   ?= {builder}/glgen/glgen $(if $(filter a32,$(GL_GUEST)),a32,a64)
GAMEBUILD_PATCHES     ?= $(if $(filter %.tsv,$(GL_PATCHES)),$(GL_PATCHES) $(GL_PATCHES_LOCAL),none)
GL_GB_PYPATCH         := $(filter %.py,$(GL_PATCHES))
# the HLE list the profile names (the kit: its copy in gamebuild-src/; GL_HLE itself stays as the port gave it, because
# the port hashes GL_HLE into GAMELIB_ID and a kit sub-make must see the same inputs as the build)
GL_GB_HLE             ?= $(GL_HLE)
GL_GB_HLE_KEEP        ?= $(GL_HLE_KEEP)
GL_GB_GENC             = $(wildcard $(GUESTLIFTER_GEN)/*/*.c)
GL_GB_SIZES            = $(if $(GL_GB_GENC),$(shell for m in $(GUESTLIFTER_LIFTED_MODULES); do printf '%s ' $$m; cat $(GUESTLIFTER_GEN)/$$m/*.c 2>/dev/null | wc -c; done))
GL_GB_HINTS_AUTO       = $(if $(GL_GB_SIZES),$(shell echo '$(GL_GB_SIZES)' | awk '{for(i=1;i<NF;i+=2){n[i]=$$i;b[i]=$$(i+1);t+=$$(i+1)}} END{if(t>0){printf "c_bytes = %d;weights =",t; for(i=1;i<NF;i+=2) if(b[i]>0) printf " %s:%.2f",n[i],b[i]/t}}'))
GAMEBUILD_HINTS       ?= $(GL_GB_HINTS_AUTO)
# paths in the profile: absolute (the build machine), or as given (the kit: relative to the profile's folder)
GL_GB_P                = $(if $(GL_GB_REL),$(1),$(abspath $(1)))
GAMEBUILD_MODULES     ?= $(filter-out $(addsuffix @%,$(GUESTLIFTER_ALIASES)),$(shell $(GL_PROF) modules | tr ' ' '@' | tr '\n' ' '))
GAMEBUILD_OPTIONAL    ?= $(filter subsdk0,$(GUESTLIFTER_LIFTED_MODULES))
GL_GB_GENARGS = $(strip $(subst --jobs $(GUESTLIFTER_JOBS),,$(if $(GENCOLD_KEEP),$(subst --cold-keep $(abspath $(GENCOLD_KEEP)),,$(GL_GENARGS)),$(GL_GENARGS))))

.PHONY: guestlifter-gamebuild-profile
guestlifter-gamebuild-profile:
	@test -n "$(GAMEBUILD_ID)" || { echo "guestlifter-gamebuild-profile: GAMEBUILD_ID is required"; exit 2; }
	@test -z "$(GL_GB_PYPATCH)" || { echo "guestlifter-gamebuild-profile: patches = $(GL_GB_PYPATCH) is Python (no Python in builds): convert it to .tsv"; exit 2; }
	@mkdir -p $(dir $(GAMEBUILD_PROFILE_OUT))
	@{ echo "# gamebuild.profile: written by mk/gamebuild.mk ($(GUESTLIFTER_PROFILE)); read by tools/gamebuild"; \
	  echo "gamebuild   = 1"; \
	  echo "id          = $(GAMEBUILD_ID)"; \
	  echo "lib         = $(GAMEBUILD_LIB)"; \
	  echo "modules     = $(strip $(GAMEBUILD_MODULES))"; \
	  echo "optional    = $(GAMEBUILD_OPTIONAL)"; \
	  echo "hle_modules = $(GL_HLE_MODS)"; \
	  $(if $(GL_GB_HLE),echo "hle         = $(call GL_GB_P,$(GL_GB_HLE))";) \
	  $(if $(GL_GB_HLE_KEEP),echo "hle_keep    = $(call GL_GB_P,$(GL_GB_HLE_KEEP))";) \
	  echo "genargs     = $(GL_GB_GENARGS)"; \
	  echo "generator   = $(GAMEBUILD_GENERATOR)"; \
	  $(if $(strip $(GAMEBUILD_PATCHES)),echo "patches     = $(if $(filter none,$(GAMEBUILD_PATCHES)),none,$(strip $(call GL_GB_P,$(GAMEBUILD_PATCHES))))";) \
	  $(if $(GAMEBUILD_CACHE_MB),echo "cache_mb    = $(GAMEBUILD_CACHE_MB)";) \
	  $(if $(GAMEBUILD_CC),echo "cc          = $(GAMEBUILD_CC)";) \
	  $(if $(GAMEBUILD_TARGET),echo "target      = $(GAMEBUILD_TARGET)";) \
	  $(if $(filter-out off,$(GL_SDKBIND_KEY)),echo "sdk_bind    = $(GL_SDKBIND_KEY)"; echo "sdkbind_profile = $(abspath $(GUESTLIFTER_PROFILE))"; \
	    $(if $(GAMEBUILD_SDKBIND),echo "sdkbind     = $(GAMEBUILD_SDKBIND)";) \
	    $(if $(call GL_GET,sdk_bind_deny),echo "sdk_bind_deny = $(call GL_GET,sdk_bind_deny)";) \
	    $(if $(filter 1,$(GAMEBUILD_SDK_KEEP)),echo "sdk_keep    = 1";) \
	    $(if $(GAMEBUILD_SDK_INCLUDE),echo "sdk_include = $(abspath $(GAMEBUILD_SDK_INCLUDE))";)) \
	  echo "cflags      = $(strip $(GAMEBUILD_CFLAGS))"; \
	  echo "link        = $(strip $(GAMEBUILD_LINK))"; \
	  echo "entry       = $(call GL_GB_P,$(GAMEBUILD_ENTRY))"; \
	  echo "include     = $(strip $(call GL_GB_P,$(GAMEBUILD_INCLUDE)))"; \
	  printf '%s\n' "$(GAMEBUILD_HINTS)" | tr ';' '\n' | sed 's/^ *//' | grep -v '^$$' || true; \
	} > $(GAMEBUILD_PROFILE_OUT).tmp && mv $(GAMEBUILD_PROFILE_OUT).tmp $(GAMEBUILD_PROFILE_OUT)
	@echo "gamebuild profile: $(GAMEBUILD_PROFILE_OUT)"

# the kit: gamebuild-src/i<N>/ = the headers (*.h, keeping sub-folders) of include folder N, plus the entry, the HLE
# list and the patch tables; then the profile again with those relative paths. (Files of an older kit are overwritten;
# make clean removes the build folder.)
GAMEBUILD_KIT ?= $(dir $(GAMEBUILD_PROFILE_OUT))gamebuild-src
GL_GB_INCS     = $(strip $(GAMEBUILD_INCLUDE))
GL_GB_N        = $(words $(GL_GB_INCS))
GL_GB_IDX      = $(shell seq 1 $(GL_GB_N) 2>/dev/null)
GL_GB_PATCHL   = $(filter-out none,$(strip $(GAMEBUILD_PATCHES)))
.PHONY: guestlifter-gamebuild-kit
guestlifter-gamebuild-kit:
	@test -z "$(GL_GB_PYPATCH)" || { echo "guestlifter-gamebuild-kit: patches = $(GL_GB_PYPATCH) is Python: convert it to .tsv"; exit 2; }
	mkdir -p $(GAMEBUILD_KIT)
	$(foreach i,$(GL_GB_IDX),mkdir -p $(GAMEBUILD_KIT)/i$(i) && (cd $(word $(i),$(GL_GB_INCS)) && find . -name '*.h' -exec cp --parents {} $(abspath $(GAMEBUILD_KIT))/i$(i)/ \;) &&) true
	cp $(GAMEBUILD_ENTRY) $(GAMEBUILD_KIT)/
	$(if $(GL_HLE),cp $(GL_HLE) $(GAMEBUILD_KIT)/)
	$(if $(GL_HLE_KEEP),$(if $(filter $(notdir $(GL_HLE_KEEP)),$(notdir $(GL_HLE))),@echo "guestlifter-gamebuild-kit: hle and hle_keep have one file name ($(notdir $(GL_HLE))): name them apart"; exit 2,cp $(GL_HLE_KEEP) $(GAMEBUILD_KIT)/))
	$(if $(GL_GB_PATCHL),cp $(GL_GB_PATCHL) $(GAMEBUILD_KIT)/)
	$(MAKE) --no-print-directory -f $(firstword $(MAKEFILE_LIST)) guestlifter-gamebuild-profile GL_GB_REL=1 GAMEBUILD_PROFILE_OUT=$(GAMEBUILD_PROFILE_OUT) \
	    GAMEBUILD_ENTRY=gamebuild-src/$(notdir $(GAMEBUILD_ENTRY)) "GAMEBUILD_INCLUDE=$(foreach i,$(GL_GB_IDX),gamebuild-src/i$(i))" \
	    $(if $(GL_HLE),GL_GB_HLE=gamebuild-src/$(notdir $(GL_HLE))) $(if $(GL_HLE_KEEP),GL_GB_HLE_KEEP=gamebuild-src/$(notdir $(GL_HLE_KEEP))) GAMEBUILD_ID=$(GAMEBUILD_ID) \
	    "GAMEBUILD_PATCHES=$(if $(GL_GB_PATCHL),$(addprefix gamebuild-src/,$(notdir $(GL_GB_PATCHL))),none)" "GAMEBUILD_HINTS=$(GAMEBUILD_HINTS)"
	! grep -E "^(hle|hle_keep|entry|include|patches|sdkbind_profile) *= *(.* )?/|^(cflags|genargs) *=.*=/|^genargs *= *(.* )?/" $(GAMEBUILD_PROFILE_OUT)  # (no path of this machine in the kit)
