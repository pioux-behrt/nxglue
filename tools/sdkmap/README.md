# tools/sdkmap: SDK re-implementation progress map

A treemap in the style of decomp progress pages: one outer cell per SDK module (nn::os, nn::util, libc++, zlib,
middleware ...), one inner cell per exported function, **sized by guest code bytes** (function size from the dump's
dynamic symbol table; there are no source lines for guest SDK code).

| colour | state |
|---|---|
| gray | unimplemented: still lifted guest code (a "CANDIDATE" in the hover = a standard open codec/library where a host-native version is a likely speed win) |
| blue | partial: a row exists but does not bind in this build (family closure, L2 variant, blocking row), or a member of a partial-ok family |
| green | fully re-implemented on the host: bound by sdkbind (bind.tsv of the build) |
| green, hatched | pending: bound only by rows on an unlanded branch (`--pending-as-landed` turns them green) |
| purple | stays lifted by design (policy.tsv: proprietary middleware, bit-exact code); the reason is in the hover |
| orange | bypassed / not used (bypass.tsv): present in the dump but never runs, because the port replaces the whole component at a higher level (the movie player -> host FFmpeg) or the module is never loaded; the reason is in the hover. Its own segment, not lifted code: left out of "still lifted" |

Module outlines are thicker than function outlines. Hover (HTML: floating tooltip, SVG: `<title>`): function = demangled name,
module, bytes, state, why (stub / fallback / refusal reason), sys-host row + source file:line, tier, family, imported by
the port or not, aliases; module = bytes and counts per state, percent done, family notes. Callers are not computed (n/a).
A second view (IPC services: service -> command, sized by handler source bytes; green = implemented, blue = stub that
logs and answers ok) is drawn when `--services` names the port's handler sources.

```
tools/sdkmap --port game-a                      # port looked up in ~/.config/sdkmap/ports.tsv (see ports.tsv.example)
tools/sdkmap --port game-a,game-b               # combined: sizes averaged, best state, imports per port
tools/sdkmap --dump <exefs> --bind <build>/sdkbind.local [--pending <sdkbind.local of a branch>] \
    --rows modules/sys-host/src/sdk [--pending-rows <branch>/modules/sys-host/src/sdk] --services <port services src>
```
**HTML = hierarchical drill-down.** The page embeds one JSON tree (module -> nested namespaces / classes from the demangled
names, single-child chains collapsed -> functions) and draws one level at a time: each non-leaf cell is a stacked fill
(green / pending / blue / purple / gray in proportion to bytes) labelled with its % done; click zooms into its children,
the breadcrumb, Esc or the browser back button go up. Hover shows subtree totals (and the function hovers as above).
No network, no external files. **Bucketing** (at every level, and in the SVG): children under `--min-pct` (0.15) of their parent's
bytes or under `--min-px` (64) px^2 at the render size, whichever groups more, become one "other: <state>" cell per
state (never a mixed cell); modules under `--min-module-pct` (0.5) of the total go into an "other modules" group with the same
per-state cells inside. An "other" hover gives count, bytes and the 30 largest members, then "+N more". Header totals count
all functions. `--no-bucket` = full detail (large files). `--view "a>b"` also writes `<name>-view.svg`, one drill level
rendered with the page's algorithm (used by the tests and for checking the layout without a browser).

Output: HTML + json.gz only; `--svg` also writes the static SVG exports (off by default). `--links` / `--build-info` add a link bar and build note to the page. `--out` (default `~/sdkmap-out`, env `SDKMAP_OUT`) `<port>-<date>.{svg,html}` and
`-services.svg`. **The output carries names and addresses from the user's dump: local only, never commit or publish**
(tools/deny-patterns/paths.txt covers `sdkmap.local/` and `research/sdkmap/`). The tool holds no game data. Game code
(main module, not SDK) is left out of the picture and named in the header; `--with-game` adds it as one cell.
**Host-native before the unlift log.** Names a port binds itself count too: `--hle <port runtime dir>` (ports.tsv column 5,
default `~/<port>/src/runtime`) scans `HLE_FUNC("...")`, quoted mangled names and `hle_symbols.txt`. `hle_symbols.txt` = body replaced
by a host call = green; `HLE_FUNC` = imports bind to host code first but the lifted body stays for callers inside the SDK = blue.
Policy kind `replaced` marks whole-module replacements green (the NVN loader); `hlelib` names the library in the hover. The NVN
driver internals are unnamed in the dumps, so they are not in the map. A32 ports match by mangled name only (none today).
Policy (`policy.tsv`, hand-written, pattern -> value, reason): module rules for non-nn code, design (stays lifted),
candidate, note. Python 3 standard library only (the NSO reader and an LZ4 block decoder are in the file); `c++filt` for names.
Bypass (`bypass.tsv`, hand-written, no addresses, patterns over SDK / middleware names): kind `nso` = an NSO (not main) that holds a marker name
is bypassed whole (the movie subsdk; the NSO file name is not used, so a duplicate-sdk subsdk0 is not caught), kind `fn` = a function pattern; columns
regex, reason, ports (`*` or a list), evidence. It applies only where a function would otherwise be gray or stays-lifted-by-design, never over green /
pending / blue and never to game code; the unnamed internal code of a bypassed NSO is bypassed too. `--bypass FILE` picks another table.
Tests: `make -C tools/sdkmap test`.

**Descriptions and status in the hover.** `--descriptions <tsv>` (default `~/.config/sdkmap/descriptions.tsv`; columns key, kind module|library, text, confidence ok|?; keyed by SDK names, so it stays local and uncommitted) adds a "What it is" line to module and namespace hovers (`(unsure)` for `?`). `--unlifts <tsv>` (default `$SDKMAP_UNLIFTS`, else `~/.config/sdkmap/unlifts.tsv` when readable) adds a "Status" line built at render time: a row applies to a module when the module or library name, or an `nn::<ns>` token, appears in the row family text. The blob stores each description once per module, not per function.

## Show game code, Size by, effort, filters

- **Show game code** (hash `#game=1`): the game's own code (main module) is always in the blob as one cell in the stays-lifted colour (mean over ports on the combined map); the toggle shows or hides it. With it on, the panel compares game code with SDK code and shows what unlifts remove of all lifted code (guest bytes, a proxy for build time).
- **Unnamed internal code** (hash `#unnamed=1`, combines with game / port / state / size): SDK module text not covered by any named function (static or internal code, no symbol), one cell per module (nso) under an "unnamed internal code" group, neutral slate colour, state "unnamed" (unknown: lifted today, some goes native with its module; own state-filter row). Always in the blob. Bytes mode uses the bytes; Functions is estimated (bytes / mean function size of the module, tooltip says so); effort 0. Combined map: size = mean over the ports that have the module; the port filter applies. The panel shows the line "Unnamed internal code: X bytes (Y% of SDK text) in N modules".
- **Size by** Bytes / Functions / Effort (hash `#size=bytes|count|effort`) re-lays out every level; the state bars and checker shares use the same measure.
- **Effort is an estimate**: `~/.config/sdkmap/effort.tsv` (key, tier, weight, note; local, keyed by SDK names, never committed; `--effort` or `SDKMAP_EFFORT`). Per function: tier weight x (imported ? 1 : 0.1) x (1 + 0.1 x (ports - 1)) x 0.7 if the family has a mode-F behaviour oracle in unlifts.tsv. Tiers: A host library exists 0.2, B thin wrapper 0.5, C SDK logic 2, D middleware stays lifted 0. Unlisted modules are tier C. Design state, tier D and game code have effort 0 and are not drawn in effort mode (panel line "stays lifted by design: 0 effort"). Green and pending keep their estimated effort (the done share); gray and partial carry the full effort.
- **Filters** (port / state): non-matching leaves are removed, group totals recomputed, empty groups dropped and the map laid out again; the small-item bucketing ("other modules", per-state "other" cells) is re-run in the browser on the filtered tree with the thresholds in the blob (`bk`). The blob carries the unbucketed tree (+2.7% gzip on the 2-port map).
- Tests: `tests/test_page.js` runs the page script on a stub DOM under node (hash state, layout by measure, game cell, effort 0 for design, filter re-layout, bucketing on a filtered port).
