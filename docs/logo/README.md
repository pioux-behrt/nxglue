# nxglue logo

The mark (a jar of glue: N in blue, X in coral, and a lid), the lockup ("NX" + "glue"), the favicons and the app icon.
There is one logo: the same files are used on every page ground (no theme variants, no theme switching).
All files have a transparent ground (the app icon carries its own dark plate). Art: CC BY 4.0, nxglue contributors. The letter outlines derive from Barlow 800
(SIL OFL 1.1, Copyright 2017 The Barlow Project Authors; `LICENSES/Barlow-OFL.txt`). All text is outlined: no font is
needed to show them.

| file | use |
|---|---|
| `nxglue-lockup.svg`, `nxglue-lockup-w512.png` | the logo |
| `nxglue-wordmark.svg` | the word alone |
| `nxglue-mark.svg`, `nxglue-mark-256.png`, `nxglue-mark-64.png` | the mark (64 px and up) |
| `nxglue-favicon-16.png`, `nxglue-favicon-32.png`, `favicon.ico` | 32 px and under, drawn on their own pixel grids; `../favicon.ico` = `favicon.ico` |
| `nxglue-appicon.svg`, `nxglue-appicon-{512,256,128,64,48}.png`, `nxglue-appicon.ico` | the app icon: package and desktop entry (`nxglue-appicon-256.png`), system menus, Windows |

Colours: N blue #1F8FCB, X coral #EE5F4C, and neutral grey #7A7A7A for "glue" and the lid. Contrast (WCAG 2)
on white #ffffff / on dark #0d1117: grey 4.29 / 4.41, blue 3.59 / 5.27, coral 3.29 / 5.75.
The window icon (`core/src/window_icon.inc`, `tools/art/mkwindowicon.py`) is the mark at 64 px with the favicon at 32 px
as its small alternate.

The app icon is the mark at its own scale (the paths of `nxglue-mark.svg`, unchanged) centred on a 512 px square with a
rounded dark plate (#151A21, rim #2B323C, 16 px clear margin, corners transparent), so it keeps its shape in launchers and
task bars on any ground. The plate adds no new shape or colour to the mark; the logo itself stays plate-free. The PNGs are
`rsvg-convert -w N -h N nxglue-appicon.svg`. 32 px and under use the favicon art as it is (no plate: the fused mark fills
the square); `nxglue-appicon.ico` holds favicon 16 and 32 plus the plated 48, 64 and 256 (each entry is its PNG file, byte for byte,
behind an ICO directory, as in `favicon.ico`). No game material: the icon is the nxglue logo only.

```html
<img src="docs/logo/nxglue-lockup.svg" alt="nxglue" width="320">
```
