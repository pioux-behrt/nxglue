# Settings standard: one convention for every port's settings

How a port and the libraries name, show, apply and save settings. It writes down what the live tables already do:
the one settings format (sys-host `docs/SETTINGS-FORMAT.md`) of gfx-host's `src/settings/settings.tsv`, the input-host and
sys-host tables, the shared port config aggregator (`runtime/config/config.c` in the ports) and the ports' own
`*_config_def.c` tables (survey 11-22: ten ports,
and one more). Where a port differs today, the gap is a migration item (section 8), not a new rule. The idea of a
written standard comes from the recomp-ui project (MIT); this text is our own.

Contracts: descriptors `settings_desc.h` v1 (CONTRACTS §1.20), the menu (§1.17). Lint: `tools/settings_lint.sh`
(report-only; section 9). The rule ids (S1 ..., L1 ...) are the lint's.

## 1. One control per value (S1)

- Each value has exactly one ini key in one section, one environment name (`<LIB>_<X>`, port alias `P_<X>`) and at
  most one menu row. Two rows never write the same value; a library row and a port row never both own it.
- Examples on main: the stick deadzone moved to input-host's `stick_deadzone` (r40): the gfx-host menu row binds to
  it or hides, it does not keep its own copy. Adding gfx-host's `[video]` list retires the legacy Display / Debug rows
  that showed the same values.
- A row that only selects what another row edits ("Apply to:") is `NO_PERSIST`, not a second copy of the value.

## 2. Rows are gated by facts, never by port names (S2)

- A row is shown or hidden by `SetdescState.available`, from a capability or a device / build fact: one GPU hides the
  GPU row, Vsync lists only the modes the surface offers, `COMBO_EXTERNAL` hides the three Controls rows, a port hides
  deband / aspect / frame interpolation where the back end is not Metal.
- What differs per game is a profile value or a port default (`SETDESC_F_PORT_DEFAULT`, `ORIGIN_PORT`; e.g.
  `GFXHOST_ADAPTIVE_LEVERS`), never `if (port == ...)` and never a port name in a key, label or page id.
- Locked is not hidden: a value fixed by the environment or the command line shows ` lock` and its footer names the
  variable (origin ENV / CLI).

## 3. Names and values

| What | Convention (live examples) |
|---|---|
| Section | `[video]` (gfx-host), `[input]` (input-host), `[audio]`, `[system]` (sys-host), `[net]`, `[game]` (the port's own), `[debug]` (L8) |
| Key | lower_snake, unprefixed inside its section, at most 32 characters: `present_mode`, `stick_deadzone`, `movie_audio` (L1). A unit the value carries goes at the end of the key: `menu_hold_ms`, `reclaim_idle_s` |
| Environment | `<LIB>_<X>` upper case (`NXGLUE_PRESENT`), the port alias `P_<X>`; `P_VK_<X>` only for the LAS-lineage gfx-host names (`SETDESC_F_VK_ALIAS`) |
| Page id | `<page id>:<order>` in tables; ids lower_snake. Standard pages: `display`, `audio`, `controls`, `system`, the port's `game` page, `debug` (L4). Another id is allowed (e.g. `gameplay`) and is titled from its id |
| Label | at most 26 printable ASCII characters, sentence case: "Anisotropic filtering", "Game's dynamic resolution", "Stick deadzone" (L3). No "(applies on restart)" in new labels: the gutter mark says it (section 4) |
| BOOL | ini `0` / `1`; the reader also takes `true/false`, `on/off`, `yes/no` (config.c) (L6) |
| ENUM | ini text lower_snake words or a fixed code: `l3_r3_hold`, `auto`, `16:9`, `75%`, `en-US`; menu label at most 16 characters (L7). Each choice may list older texts as aliases (`text|value|label|alias,alias`) |
| INT | an integer; with `scale` the ini and menu show fixed point (`volume = 1.00` is 100 with scale 100). The unit goes in `unit` (`"%"`, `" ms"`), never in the ini value |
| DYNENUM | saved by its full text (a device name), `""` = system default / auto; a saved device that is gone shows "Saved: <name> (not here)" and stays saved |
| STRING | paths and free text; read-only in the v1 menu |
| ACTION | no value, always `NO_PERSIST`; destructive ones confirm twice (section 6) |
| Audience | `player` (the page), `advanced` (its `Advanced >` list), `debug` (shown only where the page's advanced audience is debug); `-` in a table = environment / ini only (L10) |

## 4. Apply class: live, restart, rebuild (L5)

| Class | Table `apply` | Flags | Menu gutter |
|---|---|---|---|
| live: takes effect at once | `live` | none | ` ` |
| restart: at the next start | `restart` | `SETDESC_F_RESTART` / `GFXHOST_MENU_RESTART` | `*` |
| rebuild: at the next start after the port re-lifts its game code (setup screen stale check, §1.21) | none yet (C tables set the flag; the tables' `apply` has no rebuild word) | `SETDESC_F_REBUILD` / `GFXHOST_MENU_REBUILD`, always together with RESTART | `#` |

- Every row of a page has the gutter column (r45), so the class shows before any change; a page with marks gets its
  legend; while a marked row's value differs from the one in effect every list shows `Restart to apply: <labels>`.
- A row is live unless the value truly cannot change while running; "restart" is not a shortcut for "not wired yet".
- Optional table flags after the class: `legacy`, `nopersist`, `bench`, `setup`.

## 5. Persistence

- Precedence, lowest first: library default < port default (`ORIGIN_PORT`) < ini < menu (same rank as ini) < env <
  command line (`--set`). `--list-settings` prints each value with its origin.
- The ini is UTF-8 text, `key = value`, one `[section]` per list. The writer keeps everything it does not own:
  unknown keys of owned sections, unknown sections, comments, a newer library's keys, other tools' notes, written back
  as they were (config.c `unk_add`).
- Write only changed keys: a key is written when its value came from the ini or the menu (origin INI / MENU). Values
  still at a library or port default are not written, so a later default change reaches the player, and env /
  command-line values never land in the ini (the writer keeps the ini's own text for a locked item). Today's writer
  writes every row of a section (migration item M2).
- Save atomically (temp file and rename), debounced while the menu is open (at most every 2 s) and at quit. Actions
  and `NO_PERSIST` items are never written.
- Old file names (`old_inis`, e.g. a pre-rename ini file name) are a read fallback; the save goes to the
  port's own name.

## 6. Destructive actions and Restore defaults (CONTRACTS §1.17 r66)

- An ACTION that loses player data or work (reset bindings, delete a save, restore defaults) confirms twice:
  `GFXHOST_MENU_CONFIRM` on a menu row. The first A shows "Press again to confirm" for 3 s; a second A runs it; any
  other input, the timeout or closing cancels. Quit keeps its own A-twice row.
- Restore defaults is per page (`GFXHOST_MENU_PAGE_RESTORE` in the page spec): it resets that page's settings to the
  defaults the menu copied when the list was added, as menu changes (so they save like any change). It never touches
  game saves, paths (the game path), actions, locked or `NO_PERSIST` items or other pages; bindings only from the page
  that holds them. It lists the restart / rebuild rows it changed.

## 6a. Tabs, help and keep-or-revert (CONTRACTS §1.17 r67, menu v2)

- **Tab order.** The menu shows one tab per page with a shown row: the port's own pages first (the `game` page and any
  other id outside this list, in the port's order), then `display`, `performance`, `audio`, `controls`, `system`,
  `cheats`, `mods`, `debug`. A port names its pages by these ids; the library sorts them, so a port's
  `gfxhost_menu_set_pages` order matters only among its own pages.
- **Quit game** is the last row of the System tab (a library row); a port does not add its own Quit row.
- **Help.** The menu's help box shows the cursor row's `help` text. Every player row should carry one short sentence a
  player understands (follow-up: the library tables' `description` column is developer text today; a short
  player `help` is a P3 / P4 item, with a lint WARN for a player row without help).
- **Keep or revert.** A live row that can leave the screen unusable (Resolution, a live Fullscreen) asks "Keep ...?"
  for 15 s and reverts unless confirmed. A port that publishes a live display-mode row names it `fullscreen` (the key)
  to get the prompt; restart rows never ask.

## 7. Removed and renamed keys

- A removed or renamed key is read once: the reader maps it to its new key (an alias with an optional value map, e.g.
  a port `show_fps` -> `video.hud`, `1=fps,0=off`) or to its section (`SETDESC_F_LEGACY_FLAT`: a v0.2.1 flat key read
  outside its section). The next save writes only the new key, so the old one is dropped. A key that is neither a row
  nor an alias is unknown and kept (section 5): so every removal needs an alias row, or the old key stays forever.
- A downgrade-safe write form may be kept for one release where an older binary reads the same file
  (`ini_write_maps`: `system.language` as `en-US`, `video.gpu = auto`).
- Renamed environment names are read for one release with one log line "X is deprecated: read as Y".
- Every removal or rename gets a row in the migration list below, with the release after which the alias goes.

## 8. Migration items (open)

| # | Item | Where | Until |
|---|---|---|---|
| M1 | v0.2.1 flat keys read outside their section (`legacy`): gfx-host `antialias`, `gpu`, `present_mode`, `resolution`, `upscaler`; sys-host `volume`, `reverb`, `movie_audio`, `language`; one port 21 rows | settings.tsv `apply` legacy, port `LEG` rows | drop the flat reads one minor release after v0.3.0 |
| M2 | the shared config.c writes every row of a section, defaults included (`write_section`), not only changed keys | ports' `runtime/config/config.c` | a config.c change in the shared aggregator (ports copy it today: a library proposal) |
| M3 | `show_fps` -> `video.hud` alias | a port `ini_aliases` (and its copies) | with M1 |
| M4 | downgrade write forms `system.language` (`en-US`), `video.gpu = auto` | a port `ini_write_maps` (and copies) | when v0.2.1 binaries are no longer supported |
| M5 | the gfx-host stick deadzone row deprecated (input-host `stick_deadzone` owns the value) | gfx-host menu | v0.2.3 (as the menu header says) |
| M6 | env prefix rename an old env prefix -> the new one, one release | one port config def | one release after the rename |
| M7 | DONE menu stage 1 (11-28): the label "GPU (applies on restart)" spelled its class (the `*` mark says it since r45); now "GPU" | gfx-host settings.tsv | done |
| M8 | most ports keep settings as C tables, not settings.tsv: the table lint covers them only through `--list-settings` | ports | — |

## 9. The lint: `tools/settings_lint.sh` (report-only)

- `tools/settings_lint.sh tsv <settings.tsv>...` checks a table in the one settings format (17 columns, sys-host
  `docs/SETTINGS-FORMAT.md`); `tools/settings_lint.sh list <file|->` checks a port's `--list-settings` output (C tables). It prints
  `WARN` for a break of this standard and `INFO` for migration items and non-standard pages / sections, then a summary,
  and exits 0. `--strict` exits 1 on any `WARN` (for a test or a port that wants it).
- Rules: L0 layout, L1 key form, S1 a key twice, L3 label length / ASCII / sentence case / class in the label, L4 page
  form and standard pages, L5 apply class and flags, L6 bool default, L7 choice text and label, L8 standard section,
  L10 audience, S2 a port name in a key, label or page id (port words from `NXGLUE_PORT_WORDS`, the private list the
  rt-names check uses), M1 legacy keys.
- `make settings-lint` in gfx-host runs its selftest and lints the four library tables. Not wired into any gate.
