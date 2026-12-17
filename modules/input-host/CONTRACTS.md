# input-host contracts

This document is for someone who writes tests from it and `include/inputhost.h` alone. Where this document and other
prose differ, this document is the contract and the prose is a bug. In cross-repo text it is "input-host CONTRACTS".
It describes the present; its history is in git and CHANGELOG. The test that holds each rule is named beside it.
Policy `single` (one player) and policy `multi` (3.2) are both in force; rules not built yet say so.

## 0. Common rules

- C11, MIT. Two static libraries: `libinputhost.a` (the core: no SDL, no console word) and
  `libinputhost_sdl.a` (the SDL3 back end, the only code that includes an SDL header).
- Config-then-create: an inert `InputhostConfig`, then `inputhost_create`, which succeeds completely or leaves
  nothing. More than one instance per process is allowed (tests).
- Every public struct starts with `uint32_t size`; a reader checks optional fields with `INPUTHOST_HAS(s, T, field)`.
- Neither input-host nor its siblings (gfx-host, sys-host, net-host) include each other's headers. Where numbers
  must agree (the pad button bits with gfx-host's menu pad), both contracts state them and the port copies the word.
- No game-derived data in the repo (section 6).

## 1. Versions, results, sizes

### 1.1 Versions

| Item | Rule | Test |
|---|---|---|
| `NXGLUE_ABI` | the one library version (top-level CONTRACTS 3). `inputhost_create` refuses `InputhostConfig.abi` or `InputhostHost.abi` other than it with `INPUTHOST_E_ABI`. Ports pin a commit | `t_create_rejects_bad_args` |
| `inputhost_version_string()` | `"input-host <major>.<minor>.<patch> abi <N> (<git rev>)"`; logged at create | `t_version_string` |
| Layout | pinned per data model in `tests/abi/` (as sys-host's `make abi-check`) | `make abi-check` |

- `inputhost_profile_use(path)` names the port profile file (`[input]`) before `inputhost_create`
  reads it; NULL = beside the executable, "none" = no profile; NXGLUE_PROFILE still wins; the same file again is
  INPUTHOST_OK, another one after the read INPUTHOST_E_DENIED (nothing changes).

### 1.2 Struct sizes and results

- A `size` smaller than the version-1 size is `INPUTHOST_E_INVALID`; a larger one is accepted (`t_create_rejects_bad_args`, `t_has_macro`).
- Results: `OK` 0, `E_INVALID` -1, `E_ABI` -2, `E_NO_PLAYER` -3, `E_NO_DEVICE` -4, `E_NOT_SUPPORTED` -5, `E_BUSY` -6,
  `E_LIMIT` -7, `E_DENIED` -8. A declared but unimplemented call returns `E_NOT_SUPPORTED` with one log line.
- `inputhost_create` builds the instance and logs `inputhost_version_string()` (`t_create_and_player_state`,
  `t_callbacks_outside_locks_and_version_logged`). Not built: `light`: `E_NOT_SUPPORTED`, one log line
  per call kind per instance; `assign` and `swap` the same under policy `single` (3.2) (`t_unsupported_logs_once`).

### 1.3 Vocabulary

- Player-state `buttons` are logical pad bits by position (`INPUTHOST_BTN_*`). A port's layout (`InputhostLayout`)
  names its controls; each BUTTON control owns one position bit, each STICK_DIR control one keyboard stick direction.
  The Switch front end's layout is `profiles/switch_layout.h` (data only): control index = the v0.2.1 front end's `BIND_*` slot.
- Host pad codes `INPUTHOST_PADH_*`: 0-25 the back end's gamepad buttons by position, 26/27 the triggers as buttons;
  ini names `south` .. `rtrigger` (the v0.2.1 front end's). Keys are USB usage numbers; names equal the SDL back end's scancode names.
- `InputhostConfig.flags & INPUTHOST_CFG_UI_GATE`: the port's menu gates the pad (design 5.1): it feeds
  `inputhost_ui_state` to its menu after every pad event and every frame, and hands the answer to
  `inputhost_ui_result(game, MASK_GAME | OPEN)`. Without the flag the pad passes straight to the bindings.
- `inputhost_frame()` returns `INPUTHOST_FRAME_UI_CHANGED` when a host script changed the UI pad (feed again).

### 1.7 Menu rows

| Rule | Test |
|---|---|
| `inputhost_menu_rows(ih, section, out, cap, count)` lists the standard rows of one section (`INPUTHOST_MENU_PAD`, `NXGLUE_VIBRATION`, `_POINTER`, `_ADVANCED`) or all (`INPUTHOST_MENU_ALL`), in `order` (section x 100 + position). The table is the library's (src/core/menu.c); type, range, default, audience and help come from the settings table, so labels and order are the same in every port and in `src/settings/settings.tsv` (key, page `controls:<order>`, label columns) | `t_menu_rows_motion_game_shows_pointer`, `t_menu_rows_same_for_every_port` |
| Pointer gate: the `_POINTER` section is listed when `pointer_rows` = `auto` (default) and the config has `INPUTHOST_CFG_POINTER` (motion) or `INPUTHOST_CFG_TOUCH` (touch screen), or `pointer_rows` = `on`; never with `off`. One info line per instance says which and why | `t_menu_rows_touch_game_shows_pointer`, `t_menu_rows_no_pointer_game_hides_pointer`, `t_menu_rows_override` |
| The port sets the flags from the game: motion = the game imports or calls the six-axis sensor entries, touch = the touch-screen entries (the port's guest code knows the names; the core never does). `pointer_rows` is an ordinary setting: a port profile sets it with `ORIGIN_PORT`, the ini and the environment win over that | `t_menu_rows_override` |
| `inputhost_menu_game_uses(ih, uses)`: the game's imports are bound only after the instance (and often the menu) exists, so the port passes what it found after load (`INPUTHOST_CFG_POINTER` and/or `_TOUCH`, or 0). From then on the gate reads these bits instead of the config flags, which keep their player-state meaning; the list's `state` asks again on every draw, so a menu built earlier follows. Other bits or a NULL instance: `E_INVALID`. One info line per call, and the gate line is logged again | `t_menu_rows_game_uses_after_load` |
| A hidden row's setting stays valid: read from the ini and the environment, written by `inputhost_config_save` | `t_menu_rows_hidden_settings_stay_valid` |
| Integer form: INT the value, FLOAT `round(value x scale)`, BOOL 0/1, CHOICE the index, CONTROL the layout control (-1 none). CONTROL choices: None, then the layout's BUTTON controls in layout order (`inputhost_menu_choice`) | `t_menu_choices` |
| `E_LIMIT` when `cap` is short (`*count` = rows needed); a bad section, NULL count or a row `size` below version 1: `E_INVALID` | `t_menu_rows_limits_and_bad_args` |
| `inputhost_setdesc.h` (optional): the rows as one shared settings list, owner `inputhost`, section `input`, page `controls`, item id = setting index; static list (all rows) for the aggregator's tables, instance list whose `state` gives `available = 0` for gated rows and `locked = 1` for environment values; choice labels clipped to 16 characters (" press" dropped first) | `t_setdesc_list` |

### 1.8 Port actions

| Rule | Test |
|---|---|
| `inputhost_actions_declare(ih, descs, n)`: up to 32 named actions (id `[a-z0-9_]` <= 23 chars, unique; label <= 26 printable ASCII; default pad host code and key; flags `REPEAT`, `WITHHOLD`; group 0..31). Replaces the table, bindings go to the defaults; a bad desc changes nothing (`E_INVALID`) | `t_actions_bad_args` |
| Groups start off. Off: the action's bindings do nothing and its controls reach the game untouched. On: a press sets the action's bit; a `WITHHOLD` action's bound pad control and key do not reach the game (the menu path is not affected). A group that comes on latches its actions that are held: no press until released | `t_actions_group_withhold`, `t_actions_latch_and_repeat` |
| `inputhost_action_poll(ih, player, pressed, held)`: bit i = action i; `pressed` = presses since the last poll (then cleared), `REPEAT` adds one every 250 ms while held; `held` = now. Players above 1 read 0 | `t_actions_latch_and_repeat` |
| Remap: the binding, capture and label calls take `control = INPUTHOST_ACTION(i)` (64 + i); a conflicting binding swaps only with an action of the same group (never with a layout control: an action may share a control with the game on purpose). `inputhost_bind_reset` resets the actions too. `inputhost_action_info` lists them for a remap page | `t_actions_rebind_ini_capture` |
| Ini: `bind_pad_act_<id>` / `bind_key_act_<id>` (`p<N>.` prefix for players 2-8), written by `inputhost_config_save` only when not the default; declare before `inputhost_config_kv` (an undeclared id is ours and ignored) | `t_actions_rebind_ini_capture` |
| `INPUTHOST_SCREEN_ACTIONS(group)` (r10, header only): `INPUTHOST_SCREEN_ACTIONS_N` (3) desc initialisers in this order: `screen_toggle` "Second screen on/off", `screen_cycle` "Next screen layout", `screen_peek` "Peek second screen"; unbound (pad -1, key 0), `WITHHOLD`, the given group. Declared from index k, bit k + i of `pressed` / `held` is row i (toggle 1, cycle 2, peek 4 after the shift), the bits the renderer's screen-action call takes | `t_actions_screen_rows` |
| `INPUTHOST_SCREEN_SWAP_ACTION(group)` (r11, header only): one desc initialiser `screen_swap` "Swap screens", unbound, `WITHHOLD`, the given group; a port puts it right after its `INPUTHOST_SCREEN_ACTIONS` rows (index k + 3) and hands bit k + 3 of `pressed` to the renderer's swap. Which screen is large and the layouts stay the renderer's | `t_screen_swap_action` |
| No action declared: nothing changes (the recompute skips the table; the traces' goldens are unchanged) | `t_actions_none_change_nothing`, `t_traces` |

### 1.9 The guest touch surface (r11, proposal input-host/20261214-screen-touch)

Additive (new calls, new structs; no NXGLUE_ABI step). One point (one finger) at a time.

| Rule | Test |
|---|---|
| `inputhost_touch_surface(ih, w, h)`: the surface's pixels, a port value (any time; 0 x 0 = none: presses ignored, a held point released). One of w, h 0, or either above 65535: `E_INVALID` | `t_touch_args`, `t_touch_one_finger` |
| `inputhost_touch_place(ih, place)`: where the surface is drawn, window pixels: `x, y, w, h` (w, h > 0, finite), `rot` 0..3 quarter turns clockwise of the image (the renderer's convention: the image's top-left is drawn at the rectangle's top-right for rot 1), `visible`, `reserved` 0; NULL = nowhere (presses ignored, a held point released). A bad place changes nothing (`E_INVALID`) | `t_touch_args`, `t_touch_rotation` |
| Mapping: a window point (px, py relative to the rectangle, 0..1, half-open) turns back by rot to the surface's u, v; pixel = floor(u x w), floor(v x h), at most w - 1, h - 1 | `t_touch_mouse_inside_outside_edges`, `t_touch_rotation` |
| `inputhost_be_touch(ih, id, finger, phase, x, y, pressure, t)` (the touch contract's call, research android-touch-contract 3.2): id 0 = the window's mouse (`INPUTHOST_TOUCH_SRC_MOUSE`, finger 0, left button), another id = a touch screen (`_SCREEN`); x, y window pixels; phases `INPUTHOST_TOUCH_DOWN` 1, `_MOVE` 2, `_UP` 3, `_CANCEL` 4 (finger -1: every finger of the id). Only DOWN starts a point (MOVE of a press that began outside starts nothing); MOVE moves the owner's; UP / CANCEL end it. pressure clamped 0..1. Bad phase, finger, or a non-finite point: `E_INVALID`. A DOWN starts the point only inside the drawn rectangle (the other screen and letterbox bars are outside); while held, a point past an edge is the edge pixel. With `visible` 0 every press maps through the rectangle, clamped, flagged `INPUTHOST_TOUCHF_HIDDEN` (the flag follows a later place while held). Ignored while the user's input is blocked (#11) | `t_touch_mouse_inside_outside_edges`, `t_touch_letterbox_and_hidden` |
| One finger: the first source + id to press owns the point until it releases; every other press, move and release waits | `t_touch_one_finger` |
| Masked game input (the port's gate masks the game, or focus is not `GAME`): no press starts and a held point is released at the next recompute | `t_touch_masked` |
| `inputhost_touch_state(ih, out, cap, count)`: the points down now (0 or 1). `InputhostTouchPoint` = the touch contract's 40 bytes (id 0, x, y 0..1 of the surface, pressure, flags, t_down_ns, seq: +1 on every change) + source, px, py (surface pixels), reserved. `INPUTHOST_TOUCHF_HIDDEN` is bit 1 (bit 0 stays the contract's pointer flag). `E_INVALID`: NULL, cap < 0, a small `size` | `t_touch_args` |
| Virtual stylus, setting `touch_stylus` (off by default; with a surface only): `right_stick` / `left_stick`: that stick moves a cursor (start: the centre) at `touch_stylus_speed` x the surface width per second at full tilt (the pointer's curve, 8 % rest), the same pixels per second vertically, once per `inputhost_frame` by the time since the last (at most 0.1 s); the stick reads 0 for the game. `gyro`: the owning pad's newest gyro reading (100 ms fresh) moves it, a quarter turn = the width at speed 1 (yaw left = left, pitch up = up). `touch_stylus_button` (a host pad position, default `rstick`, or none) presses at the cursor while held, and is not the game's (removed before bindings). The cursor stays inside | `t_stylus_off_by_default`, `t_stylus_stick_moves_and_presses`, `t_stylus_gyro_and_left_stick` |
| `touch_stylus = touchpad`: finger 0 of the owning pad's touchpad (`pointer_touchpad` picks one of two) is the whole surface, absolute; down = press; the pointer does not see it. Other modes let a touchpad point go | `t_stylus_touchpad` |
| `inputhost_touch_cursor(ih, out)`: `active` (a stick or gyro stylus with a surface), `down`, x, y (pixels), wx, wy (the cursor in window pixels through the last place) for the port to draw | `t_stylus_stick_moves_and_presses` |
| Menu rows (1.7): `touch_stylus`, `touch_stylus_speed`, `touch_stylus_button` close the pointer section and are listed only when the game reads the touch screen (`INPUTHOST_CFG_TOUCH`, or `inputhost_menu_game_uses`) | `t_stylus_menu_rows`, `t_menu_rows_touch_game_shows_pointer` |
| SDL3 back end: `SDL_EVENT_MOUSE_BUTTON_*` (left) and `MOUSE_MOTION` with the left button held (x pixel density), `SDL_EVENT_FINGER_*` (x the window's pixel size, id = the touch id, never 0; no window: skipped); the events SDL makes from the other kind (`SDL_TOUCH_MOUSEID`, `SDL_MOUSE_TOUCHID`) are skipped; none is consumed | `t_mouse_and_fingers_reach_the_touch_surface` |
| Layout profile `profiles/ctr_layout.h` (`inputhost_ctr_layout`, data only): A east, B south, X north, Y west, L, R, ZL, ZR (the later model's and the Circle Pad Pro's), Start, Select, the D-pad; keyboard directions for the Circle Pad (left stick) and the C-Stick (right stick) | `t_ctr_layout` |

### 1.10 Touch insets, tap rows, the stylus on insets (r12, proposal input-host/20261215-screen-insets-touch)

Additive (two calls, four structs, one point flag, one source; no NXGLUE_ABI step; `make abi-check` pins the new layouts). `inputhost_touch_place` keeps its meaning (the whole surface). No environment variables, no player rows.

| Rule | Test |
|---|---|
| `inputhost_touch_insets(ih, insets)`: up to `INPUTHOST_TOUCH_MAX_INSETS` (32) insets in drawing order, each a window rectangle `x, y, w, h` showing the surface pixels `sx, sy, sw, sh`, `rot` 0..3 (1.9's convention), `flags` (`INPUTHOST_INSETF_NOTOUCH`: display only); `stylus` (`INPUTHOST_STYLUS_WHOLE` / `_INSETS`, a port value), `stylus_on` 0 / 1. NULL or n = 0: none. Any size, n, non-positive or non-finite rectangle, rot, flag, stylus or stylus_on out of range: `E_INVALID`, nothing changes | `t_insets_args` |
| A DOWN inside an inset that takes touch (insets before the whole place, the last drawn first) starts the point at the crop's pixel (inside the crop, never one past it), flagged `INPUTHOST_TOUCHF_INSET` (bit 2, not HIDDEN). While held it follows the pointer at that inset's scale and may leave the crop, clamped to the surface; it keeps the inset it started on when the insets or the whole place change or go | `t_insets_inside_outside_order`, `t_insets_drag_leaves_crop`, `t_insets_rotation`, `t_insets_hidden_place` |
| Insets beside a shown whole place: a press maps through the inset it is on, else the whole place as 1.9, else nothing. With the whole place hidden and an inset that takes touch, a press on no inset does nothing (1.9's hidden catch-all applies only while no inset takes touch). `inputhost_touch_place(NULL)` releases only a point held through the whole place | `t_insets_with_whole_place`, `t_insets_hidden_place` |
| `inputhost_touch_taps(ih, taps)`: up to `INPUTHOST_TOUCH_MAX_TAPS` (16) rows: port `action` index (0..31), `mode` `INPUTHOST_TAP_TAP` (down for 2 presented frames) / `_HOLD` (while held), surface `x, y` (0..65535, clamped to the surface), `active`, `reserved` 0. A row starts on its action's press (the action's group on, input not masked) when the point is free: the first active row of that action touches its pixel's centre, source `INPUTHOST_TOUCH_SRC_TAP` (5). A real touch (mouse, screen, touchpad, stylus) takes the point from a tap and the row is done until the next press; a tap does not start while a real touch holds the point. A row that goes, turns inactive or changes lets go. Bad rows: `E_INVALID`, nothing changes | `t_insets_args`, `t_touch_taps` |
| Stylus `INSETS` (a stick or gyro stylus, the whole place not shown, an inset that takes touch): the cursor moves in window space over the insets only (full tilt crosses the inset's width per second at `touch_stylus_speed` 1, the same window pixels vertically); at an edge it hops to the nearest inset whose centre lies in the stick's direction (not while the stylus presses: a drag stays on its inset). It enters on the inset showing its surface point, else the first inset's centre; `inputhost_touch_cursor` reports the surface pixel and the window point on the inset. A press is flagged `INPUTHOST_TOUCHF_INSET`. With the whole place shown (a peek) the stylus roams the whole surface from the same point | `t_stylus_insets_hop` |
| `stylus_on` 1: the stylus is on now (the right stick when the player's `touch_stylus` is off; otherwise the player's choice) without changing the player's row; 0: the row decides, the stick is the game's again | `t_stylus_on_per_state` |

## 2. The seam

- `src/core/` and `include/inputhost.h` compile with only `include/` and `src/core/` on the include path, name no
  identifier starting with `SDL`, and contain none of the words in `tools/deny-words.txt` (guest shapes, console API
  words, the sibling libraries). `make seam-check`, with a selftest (`tests/seam/bad_*`) that each rule refuses.
- Pad family names (Xbox, PlayStation, Nintendo) are allowed: they pick button-prompt words and nothing else.
- Every `include/inputhost*.h` header is checked too.

### 2.2 The back-end seam (`inputhost_backend.h`)

- A back end adds a device with `inputhost_be_add(info, ops, ctx)` and feeds raw events (`be_button`, `be_axis`,
  `be_sensor`, `be_key`, `be_text`, `be_touchpad`, `be_touch` (id 0 the window's mouse; the touch screens, 1.9)) on its event thread; `be_consumed()` says a capture took the last event. Output goes back
  through `InputhostDeviceOps` (rumble, player index, close), always under the core's device lock: a close never
  runs while a rumble call is in flight (#9).
- `INPUTHOST_DEVF_SYNTHETIC` devices (fake, replay, host script) are exempt from the user-input block (#11).
- `no_user_input` set after create (`inputhost_setting_set`, e.g. a port default at origin port) applies at once: the devices already attached follow (#11). The environment's value still wins.
- The fake back end and the replay back end are in `inputhost_test.h`, inside `libinputhost.a`.

### 2.3 Motion and the pointer

- Motion frame of `inputhost_be_sensor` and `InputhostMotionSample`: x right, y away from the user, z up; gyro in
  turns per second about those axes, accel in G. The back end converts (the SDL one: `(x, -z, y)`, rad/s / 2 pi, m/s^2 / g).
- `inputhost_motion_read` makes the samples due on the host clock (period 1 / `motion_rate_hz`, default 5 ms; at most
  32 kept), newest first, `seq > after_seq`. A sample takes the newest reading older than itself; none for 100 ms =
  zero angular velocity + `INPUTHOST_MOTION_STALE`. Only the slot's owning pad's sensors count (policy single; multi:
  player 1's pad).
- `INPUTHOST_CFG_POINTER`: the `pointer_*` settings act on the player state (modifier withheld, the pointer's stick
  zeroed, `pointer_recenter` rewritten to `InputhostConfig.pointer_recenter`); without the flag nothing is rewritten
  (`t_pointer_stick_is_not_the_games`). `pointer_hide`: `INPUTHOST_MOTION_HIDDEN` on read; how the guest shows it is the port's.
- The touchpad (`INPUTHOST_CAP_TOUCHPAD`): `inputhost_be_touchpad(id, touchpad, ntouchpads, finger, down, x, y)`,
  x and y 0..1 from the top left; with two touchpads 0 is the left and 1 the right (SDL's order). Pointer source 3
  (`InputhostPointer.source`): `pointer_source = touchpad`, or `auto` when the slot's owning pad has a touchpad.
  `auto` = touchpad, else gyro, else stick. Finger 0 of one pad turns the virtual controller by its motion
  (finger right = yaw right, finger up = pitch up), `pointer_speed` x 0.15 turns per pad width; the height of a
  single pad counts 0.48 (its 1920 x 920 scale), two pads are square. A finger going down or up moves nothing (no
  jump on a new touch); other fingers are ignored; motion while another source is chosen is dropped; the modifier's
  stick adds to it as to the gyro. `pointer_touchpad` (right, left) picks the pad on a pad with two. A finger down
  or touchpad motion is pointer use (`pointer_hide`) and use of the pad (it takes the slot, policy single; multi: the
  player 1 swap rule of 3.2).
  `pointer_touchpad_click` (a control, default none): while the touchpad is the pointer, the touchpad click
  (`INPUTHOST_PADH_TOUCHPAD`) also presses that control; with none the click is only a bindable host button.
  Tests: `t_touchpad_*` (T0), `t_touchpad_events_reach_the_pointer` (T2, SDL virtual touchpads).
- `pointer_source` value
  `gyro_stick` (index 5): pointer source 1 when the slot's owning pad has a gyro, else
  2; `pointer_stick` turns the controller on top of the gyro with no modifier held, by the stick rule above (speed,
  curve, ramp), and that stick is not the game's. Stick at rest: the gyro samples alone, to the bit. Aiming games
  (gyro for fine aim, stick for big turns). Test `t_pointer_gyro_stick_adds`.

## 3. Rules (design 4.5, 4.6, 7.4.1)

The legacy column says what the v0.2.1 front end does, pinned by the harness (`tests/legacy`, golden logs): "pinned"
means that front end meets the rule and a golden shows it; "xfail" means an `expect_` test shows that
it breaks the rule (an expected failure).

| # | Rule | Legacy (v0.2.1 front end) | Test (tests/unit/t_core.c) |
|---|---|---|---|
| 1 | `inputhost_player_state` is wait-free from any thread and returns the newest state (no frame latch) | pinned: every poll is fresh (`c28`, `c32`) | `t_state_reads_never_torn` |
| 2 | Player indices count from 0; out of range = `E_NO_PLAYER` and a zeroed struct | player 2 is always empty (`c32`); `n06` xfail | `t_players_out_of_range`; multi: `t_multi_slots_hotplug` |
| 3 | While focus is not GAME or the gate masks the game, the state is connected-but-neutral plus script and inject input | pinned (`c09`, `c15`, `c17`) | `t_focus_release_latch`, `t_ui_gate_and_menu_keys` |
| 4 | One deadzone: the library's shaping is the only stick filter (gfx-host's menu row is bound to it) | pinned (`c05`: one filter, gfx-host's unused) | `t_deadzone_*` (the port binds the menu row) |
| 5 | Exactly one chord detector is active (gfx-host's) | pinned (`c09`-`c14`) | n/a (gfx-host detects) |
| 6 | The UI state never passes through bindings; menu keys never reach the game as buttons | pinned (`c16`, `c36`) | `t_ui_gate_and_menu_keys` |
| 6b | Text focus (an on-screen keyboard: `inputhost_focus_set(FOCUS_TEXT)`): Return / keypad Enter, Escape, Backspace and Delete key-downs (Backspace and Delete repeating) go on the text queue as `"\r"`, `"\x1b"`, `"\b"`, `"\x7f"` and are not UI buttons, and the other menu keys (Space, Q / E, Page Up / Down, F, R) give no UI button (letters and Space are typed); Up / Down stay the UI d-pad, Left / Right are the UI shoulders (the text cursor); this wins over the menu keys while the menu is up. | new (no legacy) | `t_text_focus_keys` |
| 6c | `inputhost_pad_masked(ih)`: 1 while the last `inputhost_ui_result` carried `INPUTHOST_UI_MASK_GAME` (the port ORs the library menu, an ImGui menu / name entry and its own settings UI into that flag), else 0; NULL gives 0. Read once per frame by port catch-up logic; takes the state lock | new (no legacy) | `t_pad_masked_follows_ui_result` |
| 7 | Release latch: a control held when focus returns to GAME stays withheld until released | pinned (`c15`) | `t_focus_release_latch` |
| 8 | Rumble is bounded: every motor command has a life of at most 250 ms and is resent while it stands; focus loss, menu open, stop-all and destroy stop all motors | 250 ms life + 100 ms resend pinned (`c29`); stop on menu/focus not in the v0.2.1 front end | `t_rumble_resend_and_life`, `t_rumble_stops_on_menu_and_focus` |
| 8a | A stop is sent again at device level, as the pair (1, 1, 0) (0, 0, 0) a deduping layer cannot drop: 300 ms after the last nonzero value ended, port silent 500 ms (ticked by `inputhost_frame` and `inputhost_focus_set`), menu open / focus loss after any nonzero value, pad added, pad removed (before its close), stop-all and destroy (every pad). A port calls `inputhost_rumble_stop_all` on quit and on its fatal path | port commit `a2e9f9d` (after the v0.2.1 snapshot: no legacy scenario) | `t_rumble_stop_resent_300ms`, `t_rumble_stop_silent_500ms`, `t_rumble_stop_menu_focus_device_level`, `t_rumble_stop_on_add_remove_destroy` |
| 8b | After `inputhost_rumble_stop_all` (quit, fatal path) the instance stays silent: later `inputhost_rumble` calls answer OK and send zero until destroy, so the game's vibration sends during the teardown never restart a motor | proposals/input-host/20261119-merveilles-gaps.md item 4 (merveilles h1, 11-19) | `t_rumble_off_after_stop_all` |
| 9 | Device handles never leave the library; a rumble from any thread and a close on the event thread take the same device lock | xfail `b01` | `t_rumble_close_race` |
| 10 | No library thread; `notify` and `log` are never called with a library lock held | new (no legacy) | every test (tu.h counts callbacks under a lock) |
| 11 | User input can be blocked as a whole; fake and replay devices are exempt | pinned (`c27`, `c30`) | `t_user_input_block`, `t_script_grammar` |
| 12 | Settings carry an origin (default, port, ini, env, menu); existing ini keys keep their names and meanings | ini keys and bounds pinned (`c03`, `c03b`, `c04`) | `t_settings_origins`, `t_ini_round_trip` |
| 13 | Bindings are by role, not by device; device data is an optional override | pinned (`n10`) | `t_bind_swap_reset_save` |
| 14 | A saved assignment matches exact device, then same model, then any free pad; never keyboard-only while a pad is free | `n01`, `n02`, `n03` pinned; `n04`, `n09` xfail | `t_removed_while_held_never_keyboard_only` (saved assignment: not built); multi: `t_multi_slots_hotplug` |
| 15 | The keyboard is always live beside the pads | pinned (`n11`) | `t_removed_while_held_never_keyboard_only`; multi (keyboard = player 1 only): `t_multi_slots_hotplug` |
| 16 | Hotplug re-evaluates assignment at once; a returning remembered pad reclaims only an idle slot (`assign_reclaim`) | `n07`, `n08` xfail | hotplug: `t_removed_while_held_never_keyboard_only`; reclaim: not built |
| 17 | Every assignment decision is logged (`[inputhost] assign`) | xfail `n12` | `t_assign_log_leds_events`; multi (`policy multi` lines): `t_multi_slots_hotplug` |
| 18 | Policy `single` (default for one player): every pad drives player 1, the last used owns rumble, light and family | xfail `n05` | `t_single_every_pad_drives`, `t_noisy_stick_cannot_take_over` |
| 19 | The player indicator follows the slot (`player_leds`, default on) | xfail `n13` | `t_assign_log_leds_events`; multi (index = player): `t_multi_slots_hotplug` |
| 20 | Motion samples are timestamped; a stalled source reports zero angular velocity flagged stale, never a repeated reading | `t_motion_readings_keep_their_time`, `b02` through the differential | `t_motion_readings_keep_their_time` |

### 3.1 Rumble curve

Per motor after the band mapping: `out = 0 if a < floor, else clamp(gain * ((1 - w) * a + w * a^p), 0, 1)`.
Defaults are the v0.2.1 front end's values (b04): boost w 0.5, p 0.4, floor 0.015, gain 1 (0.04 -> 10352,
0.17 -> 21700 of 65535). Settings `vibration_strength`, `vibration_curve` (linear, boost, strong, custom),
`vibration_curve_exp`, `vibration_curve_mix`, `vibration_floor` (`t_rumble_curve_*`).

### 3.2 Policy multi

`players` = `multi` (a restart row; default `single`) with `max_players` > 1. `single` stays exactly as rules 14-19
say (`t_traces` and the single tests unchanged).
- One pad per player: the first pad takes player 1, each later pad the lowest free player; a pad past the last player
  waits and drives nothing until a player frees (oldest waiting pad first). A removed pad frees its player; when
  player 1 empties, the most recently used pad (any player, or waiting) moves into it, so player 1 is never
  keyboard-only while a pad is there. Every change logs `[inputhost] assign <event>: player N <- ..., policy multi`
  and queues PLAYER_CHANGED (player N); the indicator of each pad is its player index (`player_leds`).
- Player N's state comes from its own pad and its own `bind_pad` row; the keyboard, port actions, scripts, inject and
  the pointer drive player 1 only. A player without a pad reads `connected` 0 (player 1: always 1). The menu still
  reads every pad merged (`inputhost_ui_state`); under the gate the controls the menu takes are withheld from every
  player, a masked gate masks every player. `family` and FAMILY_CHANGED are per player.
- Player 1 follows the controller in use: a press (or stick past the deadzone) on player N's pad swaps it with player
  1 while player 1's pad is untouched this session or idle 30 s, and no other player's pad was used in the last 30 s;
  the replaced pad takes number N. No swap once local co-op is seen: two players' pads used within 1 s of each other,
  or `inputhost_players_request` granted 2+. A slot change stops the motors of both players on the pads they ran on.
- Rumble per player (rule 8, 8a, the same 250 ms life, 100 ms resend, 300 ms / 500 ms device stops per player);
  menu open, focus loss, stop-all and destroy stop every player.
- `inputhost_players_request(min, max)`: the players with a pad (at least 1), clamped to min .. min(max, max_players).
  `inputhost_assign(player, device)`: the pad moves to the player; a pad there takes the pad's old player (or a free
  one, or waits); E_NO_DEVICE when not a driving pad. `inputhost_swap(a, b)`: exchanges the pads. Under `single` both
  stay E_NOT_SUPPORTED.
- The guest ShowControllerSupport (7) answers the count of `inputhost_players_request(arg min, arg max)` (single: 1).
- Tests: `t_multi_slots_hotplug`, `t_multi_waiting_pad_and_request`, `t_multi_bindings_rumble_per_player`,
  `t_multi_p1_follows_controller`, `t_multi_no_swap_in_coop`, `t_multi_assign_swap`, `t_show_controller_support_multi`.

## 4. The legacy differential

The scenario files in `tests/legacy/scenarios/` are the shared input. The rule for a second driver that runs them
through input-host plus a test-only guest shim: its log equals the golden except for the lines that start with
`= expect` (the expectations, which are meant to change) and the differences listed by name in
`tests/legacy/INTENTIONAL.md`. That driver is not written.

## 5. Defaults

menu button = L3 + R3 plus the Start hold, Back + Start opt-in; deadzone 10 %; pointer modifier ZL, pointer
stick none, source auto (touchpad first, then gyro, then stick; `pointer_touchpad` right); vibration on; every pad drives player 1 when the game has one player; player
indicators on.

## 6. Test data

Synthetic scenarios, fake-device traces and the golden logs made from them are committed. Traces or logs recorded
from real play stay in `tests/golden-local/` (git-ignored): they can hold typed text and device identities.

## 7. Guest SDK rows (`include/guest/inputhost_sdk.h`)

- input-host owns the guest input layer; ports keep no copy of it. The rows use the
  shared row format (`include/guest/nx_sdk_row.h`, a byte-identical copy of `shared/sdk/nx_sdk_row.h`, shared/sdk/COPIES.tsv).
- `include/guest/` and `src/guest/` sit outside the seam of section 2 (they name guest shapes; the core and
  `include/inputhost*.h` still never do). The objects are in `libinputhost.a`. No public struct or call of
  `inputhost.h` depends on them.
- `inputhost_sdk_table(&n)` / `inputhost_sdk_families(&n)`: the rows and families (static storage); tools/sdkbind can
  read them beside the other libraries' tables. `inputhost_sdk_row(mangled)`: the row's function or NULL, for a port's
  import bindings until sdkbind binds the rows.
- Rows: `hid.init` (L0: InitializeTouchScreen, InitializeMouse, InitializeKeyboard, no effect);
  `hid.touch` (L2 v1: GetTouchScreenState<1> and <16>, {u64 sampling, s32 count, s32 reserved, TouchState[N] of 0x28});
  `hid.mouse` (L2 v1: GetMouseState, 0x28 bytes); `hid.keyboard` (L2 v1: GetKeyboardState, 0x30 bytes). Each state
  row zeroes the whole state, writes the next sampling number (one process-wide counter per row) and announces the
  write through `NxSdkEnv.os_write`. No touches, no mouse and no keyboard reach the game (input-host does not read them). An unmapped address writes nothing. Layouts after Ryujinx (MIT).
- Tests: `tests/unit/t_sdk_hid.c` (`t_rows_sane`, `t_init_rows`, `t_touch_states`, `t_mouse_keyboard_states`).
- The Npad layer
  (`src/guest/npad.c`; the rows sit in the same table, `src/guest/npad_rows.h`).
  - `hid.npad.state` (L2 v1, partial): GetNpadState for NpadFullKeyState, NpadJoyDualState, NpadJoyLeftState,
    NpadJoyRightState, NpadHandheldState, sig `pp` (state, NpadId reference). `hid.npad.states` (L2 v1, partial):
    GetNpadStates for the same five, sig `pip>i`: count < 1 writes nothing and returns 0, else the newest state only, 1.
    The state: {s64 sampling, u64 buttons, s32 lx, ly, rx, ry, u32 attributes} = 0x28 bytes, zeroed, one process-wide
    sampling counter. Buttons: control i of `profiles/switch_layout.h` -> bit i, the stick directions as bits 16-23
    beyond +-16000; attributes bit 0 = connected. A slot that answers no style keeps all zero but the sampling number.
    Every style type carries the same state (no single Joy-Con remap).
  - `hid.npad.style` (L1): SetSupportedNpadStyleSet (`i`, recorded on every call), GetNpadStyleSet (`p>i`),
    BindNpadStyleSetUpdateEvent (`ppi`), SetNpadJoyHoldType (`i`) / GetNpadJoyHoldType (`>i`, recorded, default 0
    vertical), ShowControllerSupport with the result info (`pp>i`: {s8 1 player, u32 selected npad id}) and without
    (`p>i`, A32 SDKs); both return 0. ShowControllerStrapGuide (`>i`): no applet, returns 0.
  - Style rule (default for every port): a connected player answers FullKey (Pro)
    while the recorded mask holds FullKey; otherwise the best accepted style: Handheld for the machine's own controls
    (`InputhostPlayerState.builtin`), then JoyDual, JoyLeft, JoyRight, Handheld. Handheld answers on NpadId 0x20
    (No1 then answers none), every other style on No1..No8. Before the game sets a mask all five are accepted. Player 1
    is always connected; players 2-8 follow `inputhost_player_state` (policy multi, 3.2). A mask without
    one of the five answers none. The first non-Pro answer logs one line.
  - The update event: the port's `bind_style_event` hook makes it (the library has no kernel); the library signals it
    through `signal_style_event` once at bind, once per bound id on every mask change, and when a bound id's answer
    changes (seen at a poll, or at `inputhost_guest_style_changed` after a device event). The same mask twice: none.
  - `hid.vibration` (L0): InitializeVibrationDevice (no effect), GetVibrationDeviceHandles (`pipi>i`: at most 2,
    handle = 0x03 << 24 | npad id << 8 | position), GetVibrationDeviceInfo (`pp`: {1 linear resonant actuator, position}),
    SendVibrationValue (`pp`) / SendVibrationValues (`ppi`), VibrationValue {f32 amp low, freq low, amp high, freq high}
    -> `inputhost_rumble(player, position)`; `inputhost_guest_vibration(ih, handle, lo, hi)` for a port's hid service.
  - Port calls (`inputhost_sdk.h`): `InputhostGuestHost` {size, ctx, ih (used when `NxSdkEnv.lib` is NULL),
    bind_style_event, signal_style_event, on_state (optional: before each connected state fill, for port glue such as
    injected holds), log (optional)} set once with `inputhost_guest_set_host`; `inputhost_guest_npad_style_mask`,
    `inputhost_guest_npad_style`, `inputhost_guest_npad_hold`, `inputhost_guest_style_changed`,
    `inputhost_guest_npad_reset` (guest reboot). `NxSdkEnv` (shared/sdk) is unchanged.
  - The rows take guest addresses only through `NxSdkEnv.g2h`, so one set serves A64 and A32 thunks (the A32 thunk
    widens its word arguments). Players 2-8 and ShowControllerSupport min / max: 3.2. Not built: a per-player
    `controller_style` override and the single Joy-Con remap (both would enter at the single style choke point).
  - Six-axis: `hid.sixaxis` (L2 v1, partial OK, type
    `18SixAxisSensorStateE`): GetSixAxisSensorState (`pp`) and GetSixAxisSensorStates (`pip>i`, newest first, at most
    32) write SixAxisSensorState 0x60 = {s64 delta time, s64 sampling, float3 accel G, float3 angular velocity turns/s,
    float3 angle, float3x3 direction, u32 attributes (bit 0 connected; a hidden pointer reads 0), u32 0} from
    `inputhost_motion_read(player of the handle's npad id, sensor 1 for device 1 else 0)`. `hid.sixaxis.ctl` (L1):
    GetSixAxisSensorHandles (`pipi>i`; handle = style index + 3 | npad id << 8 | device << 16, two for Handheld and
    JoyDual, device 0 left / 1 right / 2 full), Start/StopSixAxisSensor (no effect), IsSixAxisSensorAtRest (|w| <
    0.005 turns/s and |a| within 0.1 G of 1), Enable/IsSixAxisSensorFusion(Enabled), Get/Set/ResetGyroscopeZeroDriftMode
    (kept, default Standard). A port's own HLE of the same name still wins. Test `t_sixaxis_rows`.
  - Seven-six-axis: `hid.sevensixaxis` (L1, no type fragment):
    the console's own sensor, none while docked, answered as: InitializeSevenSixAxisSensor
    (`pl>i`), Start / Stop / ResetSevenSixAxisSensorTimestamp (`>i`) return 0, IsSevenSixAxisSensorAtRest (`>i`) 1,
    GetSevenSixAxisSensorStates (`pi>i`) 0 states, nothing written. Test `t_sevensixaxis_rows`. A port binds every
    row of this section through core/rt's `binders/nxglue_rt_hid.h`.
  - Gestures (core, motion.c): with `motion_buttons` 1, a held `motion_shake` control adds 2.5 G x strength at 8 Hz
    along x (at least 0.15 s); a press of a `motion_flick_up/down/forward` control adds one half-sine flick (3 turns/s and 3 G x
    strength for 0.1 s, then a return of a third for 0.3 s: the controller ends where it started); `motion_tilt` holds
    up to 30 degrees pitch / roll from a stick at no more than 2 turns/s. Added on top of any source; with
    `motion_buttons` 0 the samples are unchanged to the bit. The bound control still reaches the game. Menu: the
    gesture rows (pointer section, after the pointer rows) are listed only for the gestures named in the profile value
    `motion_gestures`. Tests `t_motion_gestures_flick_shake_tilt`, `t_motion_gestures_add_to_gyro`,
    `t_menu_rows_gestures_follow_profile`.
  - Tests: `tests/unit/t_sdk_npad.c` (`t_npad_state_layout`, `t_npad_states_newest_only`, `t_style_follows_mask`,
    `t_style_event_on_change`, `t_show_controller_support`, `t_vibration_handles`).
