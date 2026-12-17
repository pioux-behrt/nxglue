# History

nxglue brings together libraries that were first developed as separate repositories: gfx-host (the NVN graphics
layer on Vulkan), sys-host (system services), input-host (controllers), guest-lifter (the AArch64 / AArch32 code
lifter) and the nxglue core. Their v0.2.3 releases were merged into this one repository for v0.3.0, each library under
its own directory (`modules/`, `tools/guest-lifter/` (since lib-rename S2L: `modules/guest-lifter/`), `core/`).

This public repository starts from a single snapshot commit of that tree. The earlier development history is not
published. The release notes in each part's `CHANGELOG.md` / `CHANGES.md` describe what changed in each version, and
each part's `THIRD_PARTY.md` and `PROVENANCE.md` say where code came from.

gfx-host began as an extraction of the runtime of LAS Recomp (MIT, `modules/gfx-host/LICENSE.LASRecomp`);
`modules/gfx-host/UPSTREAM.md` lists the upstream base and the commits ported from it.
