# Settings format (the one format of gfx-host, sys-host, input-host and audio-host)

One `settings.tsv` column layout for every module settings table (S2L F1e, owner settings-audit 12-06): gfx-host,
sys-host, input-host and audio-host, and every tool that reads them (the generators, the settings checks,
`tools/check-env-names.sh`, `tools/check-port-values.sh`, `tools/settings_kinds.py`, gfx-host `tools/settings_lint.sh`
and `tools/i18n_scan.sh`). There is no other layout and no reader of an older one.

One shared generator, `tools/gen_settings.sh`: sys-host is the origin; input-host and audio-host vendor the script
byte-identical and check it by hash (`tools/vendored.sha256`, like `tests/th.h`); the SDK bundle carries input-host's
copy. What differs per library lives in `tools/settings.conf`. gfx-host reads the same format with its own generator
(its `c` / `md` / `items` / `presets` outputs and menu rules); sys-host's menu rows come from its own
`tools/gen_menu.sh` (below).

## The table: `src/settings/settings.tsv`

Lines starting with `#` and blank lines are ignored. Every other line has 17 tab-separated columns (format 1.1); a
line of any other width fails every reader. `-` means "none" in every column. An empty `default` is the empty string
(not `-`).

| # | Column | Meaning |
|---|---|---|
| 1 | name | The row name, an identifier. sys-host, gfx-host and audio-host: the environment name (`NXGLUE_FONT`). input-host: the ini key (`stick_deadzone`). A `state` row: its ini key. Sources are checked against this column. |
| 2 | env | The environment name. `-` = the name itself (a `state` row: none). Otherwise the full name (`NXGLUE_DEBUG_SCRIPT:input`); must start with `PREFIX` or `NXGLUE_`, upper case. |
| 3 | vk | 1: the port alias is `P_VK_<X>` (gfx-host: the LAS name had `VK_`), 0: `P_<X>`. `<X>` is the env name without `PREFIX`. |
| 4 | type | `bool`, `int`, `float`, `string`, `choice` (one of the choices), `control` (a layout control's ini name). |
| 5 | port | 1: a port default (ORIGIN_PORT) may set it; 0: user only (input-host: environment only, never in the ini). 2: a port value only (a game fact: the port profile or its compiled defaults; never read from the environment, no audience; gfx-host `GFXHOST_SETTING_INFO_PORT_ONLY`). |
| 6 | default | The value when unset; `-`: built in (the description says how); empty: the empty string. |
| 7 | range | `int` / `float`: `min..max`, then optional `;step=N` (the menu step) and `;unit=U` (the menu unit, e.g. `%`); the default must lie in it. `string`: `min..max` = its length in characters. `-` otherwise. |
| 8 | audience | `player`, `advanced`, `debug`: the row is a menu item; `state`: an ini state row (below); `-`: environment / ini only. |
| 9 | key | The ini key of the menu item (lower_snake, unique). `-` when no item (or, for input-host, the name is the key). |
| 10 | page | `<page id>:<order>`. |
| 11 | apply | `live` or `restart`, then optional flags: `legacy` (key in old flat ini files), `nopersist`, `bench`, `setup` (also on the first-launch setup options page: SETDESC_F_SETUP). |
| 12 | label | The menu label, at most 26 printable ASCII characters. |
| 13 | choices | `;`-joined entries. A row with `MENU_STRICT=1` (gfx-host) needs `text\|value\|label[\|alias,alias]`; otherwise an entry may be just `text`.  The word `dynamic` (type `string` only): the choices are filled at run time (gfx-host `GPU`, sys-host `audio_device`). |
| 14 | description | One line, no tabs. md appends `[a b c]` for choices and `[min..max]` for a range, so do not repeat them. |
| 15 | player_help | The player's text in the menu's description panel: at most 240 printable ASCII characters, plain sentences, a shown text (it goes through the i18n tables; gfx-host `tools/i18n_scan.sh`). `-`: none (gfx-host's panel shows the description). Reaches the menu as `SetdescItem.player_help` (gfx-host) or the row's help (sys-host). |
| 16 | cost | A performance cost hint `gpu:N,cpu:N,vram:N` with N 0..3 (none, low, medium, high on mobile GPUs), then an optional `;<note>`. A hint by rule, not a figure: a value above 1 needs an evidence tag `ev:<proposal note>` in the note (a bench with a checked run-ident line), else `settings_lint.sh` fails it (L12). `-`: not measured. `SetdescItem.cost`. |
| 17 | section | The section id inside the page (`screen`, `image`, lower_snake): the menu's section header. `-`: none. `SetdescItem.section`. |

A row with no audience has `-` in columns 9 to 12 and 15 to 17. If it has an audience, `apply` must be set; `key`,
`page` and `label` may be `-` unless `MENU_STRICT=1`.

### State rows (audience `state`)

A value the library keeps in the ini for itself, not a setting (first case: gfx-host `upscaler_temporal_migrated`,
the one-time temporal upscaler migration marker, CONTRACTS 1.38). Its name is its ini key (= the key column); it has
no environment name (env `-`, vk 0, port 0), so no source reads it by name, and it is not in `docs/SETTINGS.md`, the
setting-info table, `kinds.tsv` or `tools/settings-legacy.tsv`. A menu generator emits it as a hidden item of its
list (saved and read by the ini, never shown); page, apply and label are set as for a debug row; columns 15 to 17
are `-`.

## The generator: `tools/gen_settings.sh md|c|check <tsv> [sources...]`

- `md`: `docs/SETTINGS.md` (state rows left out). Columns Env, VK, Range and Menu appear only when some row uses
  them, so a library without those keeps a plain 5-column table. Range shows `min..max` of `int` / `float` rows.
- `c`: a C file with `<LIB>_setting_row` and `<LIB>_setting_rows[]` / `<LIB>_setting_row_count` (strings, `NULL` for `-`).
  A library may map it to its own struct; gfx-host's `items` output (its menu item table) stays in gfx-host.
- `check`: the format (17 columns, types, ranges, defaults in choices, menu and state rules, names and env names
  unique), then
  - when sources are given and `READ_RE` is set: every name the sources read is a row and every row (state rows
    aside) is read;
  - when `ENUM_FILE` is set: the enum `<ENUM_PREFIX>X`, up to `<ENUM_PREFIX><ENUM_END>`, lists the rows in order.

`tools/settings.conf` (shell, sourced; `SETTINGS_CONF=` overrides the path):

| Variable | Use |
|---|---|
| `LIB`, `PREFIX` | C identifier stem; env-name prefix (`SYSHOST_`). |
| `TITLE`, `PREFIX_FIELD`, `MD_CMD` | Text of the md header. |
| `READ_RE`, `NAME_RE` | How a source reads a setting (ERE, matched with `grep -ohE`) and how the row name is picked from one match. sys-host: `syshost__setting(inst, "SYSHOST_X")`; input-host: `R("name"`; audio-host: `audiohost__setting(inst, "NXGLUE_X")` or `setting(o, "...")`; gfx-host (own generator): `gfxhost__getenv("GFXHOST_X")` or `ENV("GFXHOST_X")`. |
| `ENUM_FILE`, `ENUM_PREFIX`, `ENUM_END` | Optional enum order check (input-host `S_*`). |
| `MENU_STRICT` | 1 for gfx-host's menu rules. |

## sys-host menu rows: `tools/gen_menu.sh <tsv>`

sys-host's standard Audio and System menu rows (CONTRACTS 6.1) are the table's rows with an audience, in table
order: `make settings-doc` writes `src/front/menu_rows.inc` (the `M_<KEY>` enum and the row table `src/front/menu.c`
includes) and `make settings-check` fails when it is stale. Page `audio` / `system` is the section; type `bool`,
`int`, `choice`, `string` with `dynamic` choices (a device) or `string` (typed text, its range the length); the range's
step and unit, the default, the label, `player_help` (the row's help), `apply` (live, legacy, setup) and the choices
(`text|value|label`, values 0.. in order) give the rest.

## Vendoring

`make vendor-hash` (sys-host) checks `tools/vendor-out.sha256`: the sha256 of every file other libraries vendor
(`tools/gen_settings.sh`, `tests/th.h`). Change one of them, run `make vendor-hash-update`, and update the copy and the
hash in every consumer in the same change; a consumer's `make vendor-check` then fails until it does.

## History

- 11-14: sys-host's own table moved from 5 to 14 columns (format 1.0).
- 11-28 (format 1.1, menu redesign stage 1): columns 15 to 17 (`player_help`, `cost`, `section`) appended;
  `SetdescItem` gains `player_help`, `cost` and `section` at its end (`settings_desc.h` minor step).
- 12-11 (S2L F1e): the one format. gfx-host's 15-column table gains the env (2) and range (7) columns, audio-host's
  4-column table (name, type, default, meaning) becomes 17 columns; the 14-column reading is gone; audience `state`,
  port 2 and the range's `step` / `unit` / string length are part of the format; sys-host's menu rows are generated.
