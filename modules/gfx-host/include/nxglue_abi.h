// nxglue_abi.h: the one library version number of nxglue (lib-rename S2L F2; review proposal 3, owner lib-api-versions 12-06).
// A port passes NXGLUE_ABI in every `abi` field it fills (core/port NxgluePort.abi, the core/rt and module configs and
// hosts); the port entry checks it once and the older entries (nxrt_init, the module *_create / *_init calls) accept it.
// It moves only on a real break: additive changes (appended, size-gated fields; new calls) never bump it. New fields are
// told apart by the struct's size field, never by this number. Versions of real boundaries stay apart from it:
// NXRT_GAMELIB_ABI(_A32) and NXRT_SDK_PLAN_ABI (game code built separately), GUESTLIFTER_ABI, NXMOD_API, the plug-in
// ABIs (NXGLUE_GAMEDATA_ABI_*, GFXHOST_PLUGIN_ABI, GFXHOST_GLSL_ABI) and the file formats (caches, packs, variants,
// rules, trace, mod manifest, setup dump, log line).
// Vendored: the canonical copy is shared/abi/nxglue_abi.h; every copy has the same bytes (tools/version_sync.sh --check).
// SPDX-License-Identifier: MIT
#ifndef NXGLUE_ABI_H_INCLUDED
#define NXGLUE_ABI_H_INCLUDED
#define NXGLUE_ABI 3                          // plain integer: version strings spell it
#define NXGLUE_ABI_OK(a) ((a) == NXGLUE_ABI)  // what every entry accepts in an `abi` field
#endif
