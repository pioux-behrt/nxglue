# Changelog

Versioning: major.minor is kept in step with gfx-host, the patch number is independent; ABI and CONTRACTS numbers belong to each library.

## Unreleased (ABI 2)
- (r12 touch insets, 12-15; proposal input-host/20261215-screen-insets-touch) CONTRACTS 1.10: `inputhost_touch_insets` (up to 32 drawn crops of the touch surface beside `inputhost_touch_place`, which keeps its meaning; a press on an inset maps through its crop and drags on at its scale; `INPUTHOST_TOUCHF_INSET`), `inputhost_touch_taps` (up to 16 rows: a port action touches a surface point, tap or hold, `INPUTHOST_TOUCH_SRC_TAP`; a real touch wins), stylus mode `INPUTHOST_STYLUS_INSETS` (the cursor stays on the insets and hops between them) and the per-call `stylus_on` (a state turns the stylus on; the player row is unchanged). Additive: no NXGLUE_ABI step, abi-check pins the new layouts; no settings, no environment variables.
- (r11 screen touch, 12-14; proposal input-host/20261214-screen-touch) The guest touch surface (CONTRACTS 1.9): `inputhost_touch_surface` (the port's pixels), `inputhost_touch_place` (where the renderer drew it: rectangle + quarter turns), `inputhost_touch_state` (built: one point), `inputhost_touch_cursor`; back end `inputhost_be_touch` (the touch contract's call: id 0 the mouse left button, other ids touch screens; window pixels; the SDL3 back end feeds it); `InputhostTouchPoint` = the contract's 40 bytes + source, px, py. Virtual stylus settings `touch_stylus` (off, right_stick, left_stick, gyro, touchpad; default off), `touch_stylus_speed`, `touch_stylus_button` (menu rows for touch games only). `INPUTHOST_SCREEN_SWAP_ACTION` row. Layout profile `profiles/ctr_layout.h`. Additive: struct layouts of the old types unchanged; no NXGLUE_ABI step.
- (S2L F1e one settings format, 12-11) The vendored `tools/gen_settings.sh` reads only the 17-column format (no 14-column rows); `src/settings/settings.tsv` and `docs/SETTINGS.md` unchanged.
- (S2L F1 one env prefix, 12-11) Every player setting of this library is read from the environment as `NXGLUE_<X>` alone (no module name, no port `<P>_<X>` / `<P>_VK_<X>` spelling; ini keys unchanged); the launcher settings too (`NXGLUE_DATA_ROOT`, `_DATA_XDG`, `_PCORE`, `_PCORE_GUEST`, `_AFFINITY`, `_GAMEDATA`, `_FFMPEG_DIR`, `_FFMPEG_SYSTEM_DIRS`; `<P>_LOG_APPEND` is gone). Settings lists mark such items with `SETDESC_F_ENV_NXGLUE`. Direct cut-over: the old names are not read. Guard: tools/check-env-names.sh (make check).

One library version (lib-rename S2L F2, review proposal 3, owner lib-api-versions 12-06): every `abi` field carries
NXGLUE_ABI (include/nxglue_abi.h, canonical shared/abi/nxglue_abi.h; 1); the per-part ABI numbers, their OLDEST floors,
sub-ABIs, per-header *_VERSION macros and *_abi() getters are gone. The old names are deleted, no bridge (owner 12-07): ports spell NXGLUE_ABI. Struct layouts are unchanged; fields added later go by size.

- `INPUTHOST_SCREEN_ACTIONS(group)` / `INPUTHOST_SCREEN_ACTIONS_N` (CONTRACTS 1.8 r10; header only, no ABI step; proposal input-host/20261208-screen-actions): the three action rows screen_toggle / screen_cycle / screen_peek (unbound, WITHHOLD) a port with several screens appends to its action table; their pressed / held bits go to the renderer's screen-action call. Test `t_actions_screen_rows`.
- Guest rows `hid.sevensixaxis` (CONTRACTS 7; no ABI step; proposal input-host/20261206-sdkrow-hid-motion): the console's own six-axis sensor, docked answers (calls succeed, at rest, no states), as the 12 old ports' copies answered. With core/rt's `binders/nxglue_rt_hid.h` an old port binds every guest hid row (Npad, six-axis, seven-six-axis, touch, mouse, keyboard) and its style events from one header instead of its own `runtime/input/hid_guest.c` copy.
- `inputhost_pad_masked(ih)` (CONTRACTS 6c; additive, no ABI step; proposal input-host/20261206-pad-masked): 1 while the pad is withheld from the game (the last `inputhost_ui_result` carried `INPUTHOST_UI_MASK_GAME`: library menu, an ImGui menu or name entry, a port settings UI). A port's catch-up and warp logic asks the library and keeps no copy of the mask.
- Pointer source `gyro_stick` (CONTRACTS r10 PROPOSED, proposal flyboy/20261204-aim-layer; no ABI step): the pad's gyro and
  `pointer_stick` together, without holding the modifier (aim: gyro for fine aim, the stick for big turns). Value appended;
  older indices unchanged; default stays `auto`.
- Six-axis rows: the acceleration a game reads is in the HID frame (gravity, -1 G on z for a controller lying flat; Ryujinx MotionInput, MIT), the negative of the library sample. Before, every game saw any controller upside down: real pad passthrough and the gestures (proposal 20261203-sixaxis-hid-frame; no ABI step). The shake gesture adds a yaw (4 G along x, 3 turns/s about z, 5 Hz): in one tested game accel alone reads as a plain throw, with the yaw it is the spin throw.
- Players 2-8 (CONTRACTS 3.2 r8; no ABI step): setting `players` gains `multi` (default stays `single`): one pad per player, a waiting pad past the last player, hotplug fills and frees players, player 1 never keyboard-only while a pad is there, player 1 follows the controller in use (swap at once while player 1 is untouched, after 30 s idle, never in local co-op), bindings, family, prompts and rumble per player, indicators show the player. `inputhost_assign`, `inputhost_swap` and `inputhost_players_request` work under multi; the guest ShowControllerSupport answers the arg's min / max. Policy single is unchanged.
- Motion gestures on buttons and six-axis rows (proposal 20261202-virtual-motion; no ABI step, INPUTHOST_ABI stays 2):
  `motion_buttons` (default 0: nothing changes, to the bit), `motion_shake`, `motion_flick_up/down/forward`
  (controls), `motion_tilt` (a stick), `motion_strength`, and the profile list `motion_gestures` (which gesture rows the
  menu shows; empty by default). The gestures add to the source (a pad's own gyro still passes through).
  `inputhost_motion_read` takes sensor 1 too (the right controller of a pair; the same stream). Guest rows `hid.sixaxis`
  (L2: GetSixAxisSensorState(s)) and `hid.sixaxis.ctl` (L1: handles, start/stop, at rest, fusion, zero-drift mode) read
  it, so a template port's game gets motion without a port copy. Rows appended: no older settings or menu index moved.

- Menu keys (rule 6; no ABI step): while the menu is open, Q / Page Up give L, E / Page Down R (the
  gfx-host menu's tabs), Space A, F Y (hold to see the game) and R X (restore defaults), next to the arrows, Return and
  Escape / Backspace; like those they never reach the game while the menu is open.

- Guest Npad layer (CONTRACTS 7 r7, INPUTHOST_SDK_VERSION 2; no ABI step): GetNpadState(s) for the five style types, SetSupportedNpadStyleSet / GetNpadStyleSet / BindNpadStyleSetUpdateEvent, the hold type, ShowControllerSupport (both overloads) and the vibration rows, with `InputhostGuestHost` (the port's event hooks) and the `inputhost_guest_*` calls. New default for all ports: Pro while the game accepts Pro, else the best accepted style; the style-set update event is signalled on every mask change and hotplug. Ports delete their runtime/input/hid_guest.c copies.
- Guest SDK rows (CONTRACTS 7; no ABI step): `include/guest/inputhost_sdk.h` (`inputhost_sdk_table`, `inputhost_sdk_families`, `inputhost_sdk_row`, INPUTHOST_SDK_VERSION 1) with the touch screen, mouse and keyboard state rows (no input reaches the game through them yet) and their init rows, in `libinputhost.a`. Ports bind them in place of their own no-touch stubs.
- Port profile (framework CONTRACTS r2 section 5; no ABI step): the port's `nxglue.profile` `[input] <name>` values are port defaults (ORIGIN_PORT) at create, between the library defaults and the environment; `[port] prefix` (+ `_`) is the env alias when `InputhostConfig.port_prefix` is NULL.
- Port actions (CONTRACTS 1.8): `inputhost_actions_declare`, `inputhost_action_group_enable`, `inputhost_action_poll`, `inputhost_action_info`, `InputhostActionDesc`, `InputhostActionInfo`, `INPUTHOST_ACTION(i)` for the binding / capture / label calls, ini keys `bind_pad_act_<id>` / `bind_key_act_<id>`. Named actions a port declares (warps, cheat toggles, a stand-in's controls), remappable, in groups that turn on and off, optionally withheld from the game while on. INPUTHOST_ABI 2 (additive, OLDEST stays 1). A port that declares none sees no change.

## 0.2.3 (ABI 1)

0.2.2 was prepared, tagged and pushed (2026-11-17) but never released (no GitHub release object): this release carries it (section below) since the published 0.2.1. INPUTHOST_ABI stays 1.

- Digital-axis D-pad (`axis_dpad`, default auto): a pad whose D-pad reports as two axes (hat-as-axis) drives the D-pad buttons; rest-to-rest axis filter in the core.
- `test-sdl` hides real pads attached to the test box (tests only).

## 0.2.2 (ABI 1; folded into 0.2.3; tag pushed 2026-11-17, no GitHub release)

- Touchpad pointer source (`pointer_touchpad`, `pointer_touchpad_click`, `inputhost_be_touchpad`); auto order
  touchpad, gyro, stick (CONTRACTS r2).
- Standard menu rows (`inputhost_menu_rows`, `game_uses`, `pointer_rows`, the settings-descriptor adapter; r3), with
  the pointer gate re-gated.
- Input scripts wait on the game log: `W:<timeout>:log:<regex>`; `script_log` setting.
- `settings_desc.h` re-vendored from gfx-host r45 (`SETDESC_F_REBUILD`, `SETDESC_F_KNOWN_V1` 0x7f).
- Not frozen before v0.3.0; ports pin a commit.

## 0.2.1 (first release, pre-release quality, ABI 1)

- Console-neutral input core (CONTRACTS r1): device table, single-player policy, shaping, bindings, input scripts (including nav and rstick forms), rumble router with device-level stop rules, motion and pointer, key-name table, settings.
- SDL3 back end (`libinputhost_sdl.a`) with tests on virtual pads; rumble failure logging.
- Legacy characterisation harness: frozen snapshot of the first port's input code with golden logs and a differential test.
- Shared settings generator vendored from sys-host (`docs/SETTINGS.md`).
- Not frozen before v0.3.0; ports pin a commit.
