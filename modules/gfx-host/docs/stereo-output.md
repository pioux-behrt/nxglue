# 3D display output: output size and the OS's output mode

VR V1 step S3 (research/vr-v1-plan-20261202.md). Rows: `NXGLUE_STEREO` (off / sbs / tb / frameseq) and
`NXGLUE_STEREO_FORMAT` (auto / 1080p60 / 720p60 / 720p120 / 800p120; applies on restart). Code: `src/nvn/stereo_out.c`
(the request), `src/nvn/stereo_pack.h` (the size table, the mode pick, the halves).

## What the library does

With 3D on and a format other than auto, at window open (before the swapchain is made):

- **Fullscreen**: it picks the display mode of exactly that size at pixel density 1, at the rate nearest the format's
  within 1.5 Hz (59.94 counts as 60), and sets it on the window (SDL3 `SDL_SetWindowFullscreenMode`). No such mode: the
  display's mode is kept. Log: `[stereo] output 1920x1080@60: fullscreen mode 1920x1080@60.00 set (window 1920x1080 pixels)`
  or `... the display has no such mode (N modes): its mode kept`.
- **A window**: the window is sized to the format (in points at its pixel density). A maximised or tiled window may
  keep the window manager's size; the log names the size the window got.
- 3D off or format auto: nothing is called.

The window is the port's; the library finds SDL3 in the process at run time (no link dependency, no ABI change). A
process without an SDL window logs `no SDL3 in the process` / `no SDL Vulkan window` and keeps its window.

## Aspect

Half SBS / TB squeeze each eye 2:1 into its half; the 3D display stretches each half back over the whole screen. The
present letterboxes the 16:9 game in the whole window first and then squeezes that rect into each half, so each eye
sees a 16:9 game area whatever the window's shape (tests/core/t_core_stereo.c `output_sizes`). The render size stays the
whole window's (output_scale): each eye is the image downsampled 2:1 along the squeezed axis. A per-eye render size
comes with per-eye rendering (S5).

## Mode set or scaling: per window system

| Window system | What `SDL_SetWindowFullscreenMode` does | Who sets the output mode the display sees |
|---|---|---|
| KMSDRM (no compositor) | a real mode set | the library (this row) |
| X11 | a real mode set (RandR) | the library (this row) |
| Wayland (sway, labwc, weston, KDE, GNOME) | emulated: the window gets the size, the compositor scales it to its output | the OS's output setting |

Under Wayland a 1920x1080 SBS frame on a 3840x2160 output is scaled 2x uniformly, so the halves stay halves; the
display still receives the compositor's mode. For a 3D projector or TV, set the OS output to the format's mode so the
display receives 1920x1080 / 1280x720 itself.

## Output-mode filter (where the output mode is fixed)

Owner 12-03: where the library cannot set the output mode (the device fact "output mode fixed": SDL's Wayland driver,
so Batocera labwc, ROCKNIX sway, KDE / GNOME desktops; override `NXGLUE_DEBUG_FACT=stereo_output_fixed=0/1`), the 3D rows offer
only what the live output mode carries (read at window open with `SDL_GetCurrentDisplayMode`; tests:
`NXGLUE_DEBUG_FACT=stereo_output_mode=WxH@Hz`). The size request above is then not made: the window keeps the output's size, the
eyes are rendered for it and the present scales once into the surface.

| Live output mode | 3D mode offered | Size row offered |
|---|---|---|
| 1920x1080 @60 | side by side (first), top / bottom | auto, 1080p60 |
| 1280x720 @60 | top / bottom | auto, 720p60 |
| 1280x720 @120 | frame sequential | auto, 720p120 |
| 1280x800 @120 | frame sequential | auto, 800p120 |
| anything else (4K, 1440p, 1080p @50 / @120, ...) | off only | auto |

Rates match within 1.5 Hz. A value in effect (saved, ini or environment) the output does not offer moves to the
output's own (or off) for that run, with a `[stereo] output ... does not offer ...` log line; the saved value is not
rewritten by the fallback itself. KMSDRM, X11, Windows, macOS: every row offered (the request sets a real mode).
Top / bottom at 1080p60 is offered next to side by side (owner 12-03, vr-s3-wayland-720-fu1: the projector lists it);
a mode the output does not offer falls back to side by side there. Open for the owner:
side by side at 720p60, 50 Hz modes, and whether 4K / 1440p desktops should offer side by side scaled.

## Board OS notes

Live reads 2026-12-03 (VERIFIED: `b rock5 / b nova`, /sys/class/drm/*/modes and the compositor process):

- **Batocera (rock5)**: Wayland, labwc. HDMI-A-2 lists 3840x2160 ... 1920x1080 (7 entries) ... 1280x800, 1280x720 (3).
  Output mode: `batocera.conf` `global.videooutput` / the preferred-resolution keys, listed with
  `batocera-resolution listModes` (the conf's own comments name it; the exact key and the value format are UNVERIFIED:
  read `batocera-resolution listModes` on the board before a 3D session).
- **ROCKNIX (RK3588 board)**: Wayland, sway (its config `/storage/.config/sway/config` pins the workspace to
  `DP-1`). Output mode: a sway `output DP-1 mode 1920x1080@60Hz` line in that config, or `swaymsg output DP-1 mode ...`
  for the session (UNVERIFIED on the board: the live output list needs the session's SWAYSOCK).
- **x86 desktop**: Wayland desktops (KDE, GNOME) scale as above: set the display's mode in the desktop's display
  settings. X11 sessions get the real mode set.

## Not covered (later steps)

- The menu, notices, the debug HUD and a port's overlay draw over the whole window (they span both halves in SBS / TB):
  the overlay is the port's own render pass.
- 720p120 / 800p120 are frame-sequential sizes: the request works the same, the vblank-locked eye pacing is S4 / S4b.
- HDMI 3D frame packing (an HDMI 3D InfoFrame) is not planned.

## x86 builds only (owner 12-05)

3D output is built for x86 only: the Arm boards are too weak for stereo, and an x86 box drives the projector.
`GFXHOST_STEREO_BUILD` (src/nvn/stereo_pack.h) is 0 on aarch64 and 32-bit Arm builds (a compile-time fact, not a port
name). Such a build:

- hides the five 3D rows (3D display, 3D output size, 3D depth, 3D screen depth, Swap eyes);
- reads the 3D mode as off in the present and at window open, whatever the environment, the ini or the menu stored
  (the stored value is kept, so an ini shared with an x86 box keeps its 3D rows; one log line at window open);
- never runs the output request (no output-mode filter, no EDID read, no size request);
- keeps the UI images' scale taken once (the window-change retake, `renderer_ui_note_window`, is compiled on x86 only).

The present's 3D branch stays in the code but is never taken. Tests: `t_core_settings` (case `t_stereo_build`) runs on
both builds, and `t_core_settings_nostereo` builds the same file with `GFXHOST_STEREO_BUILD=0` on x86.
