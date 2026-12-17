# mk/shipped-flags.mk: the generated-code flags probe (owner 11-27 gate-shipped-flags; moved here from nxglue-ops gate/ 12-08,
# ports-in-monorepo 9.5, so the gate, a developer and the release workflow read one copy). SPDX-License-Identifier: MIT
# Read-only, builds nothing: `make -s -C ports/<code> <the build vars> -f <bundle>/mk/nxglue-port.mk -f <this file> gsf-print`.
# Prints the flags the build uses for generated code (the unit build decides: GENOPT ?= -O1, GENARCH / GENCPU / the CPU-probe result), so every
# gate row and release note can say what it tested. tools/sdk/mksdk.sh installs it as the SDK bundle's mk/shipped-flags.mk.
gsf-print:
	@echo "[gate-flags] GENOPT=$(GENOPT) GENARCH=$(GENARCH) GENCPU=$(GENCPU) GENFLAGS=$(filter-out -I% -ffile-prefix-map=% -fdebug-prefix-map=% -fmacro-prefix-map=%,$(GENFLAGS))"
