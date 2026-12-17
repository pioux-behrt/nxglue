# shared/settings: the settings-descriptor format

The one copy of the settings-descriptor format the libraries share (framework CONTRACTS.md section 5):
`settings_desc.h` (the descriptor structs, `SETDESC_VERSION`, the flag bits up to `SETDESC_F_KNOWN_V1`) and
`setdesc_conformance.h` (the conformance checks a producer runs in its tests).

There are no copies (shape settings-desc-one, 12-08): modules, core parts and ports read this folder (`SETDESC_INC` in
each Makefile, default `../../shared/settings`; `NXGLUE_INC_settings` in `mk/nxglue.mk`), and the SDK bundle ships both
files once in `include/settings/`. `make check` row settings-one fails on a second tracked file of either name.

The format revision is read from the header at build time (`make abi`: `SETDESC_VERSION`, `SETDESC_F_KNOWN_V1`).
A dedicated `SETDESC_REV` macro (plan r2 section 6) is a header change for all three modules: it goes as a gated
proposal (proposals/shared/), not as an import edit.
