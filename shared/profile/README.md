# shared/profile: the port profile, nxglue.profile

One file per port, kept in the port's repository: every per-port value a library needs (a library
exposes generic keys with defaults; the port's profile sets the values; no library names a port). Sections, one per
library: `[port]` (the port itself: `prefix`), `[nvn]` (gfx-host), `[hos]` (sys-host), `[input]` (input-host),
`[lifter]` (guest-lifter; its own reader, `guestlifter/profile.py`), `[rt]` (the runtime core) and `[launcher]` (no library at run time: the
launcher template's generator `tools/launcher/gen-launcher.sh` reads it for every launcher, AppRun and .desktop file of the
port, owner 12-07; typed keys in its header; no key sets an environment variable). Format and lookup
rules: the comment at the top of `nxglue_profile.h`; framework CONTRACTS.md section 5.

Precedence of a value: environment > player (menu, ini) > port profile > library default. A profile value sits where a
compiled port default (ORIGIN_PORT) sat, and wins over one. `[port] prefix` is the port's environment prefix: `P_<X>`
is read for a library's `<LIB>_<X>` (gfx-host `P_VK_<X>` where the settings table says so); a prefix the port still
passes in code wins over the profile's, and a different profile value is warned about.

Where a library finds it: `NXGLUE_PROFILE` (a path; empty or `none`: no profile), else the file the embedder gave
before the first lookup (`nxglue_profile_use` in each library's own call: `syshost_profile_use`, `syshost_movie_profile_use`,
`gfxhost_util_profile_use`, `inputhost_profile_use`; core/port calls them all from `nxglue_port_profile_file`), else
`nxglue.profile` in the executable's folder. A missing file is not an error. Each library logs the file it read once, with its own tag.

| library | where the profile is read | keys |
|---|---|---|
| gfx-host | `gfxhost_util_settings_from_env_spec` (the port's settings snapshot at start) | `[nvn] <X>` = `GFXHOST_<X>`, any case; only port-flagged rows of src/settings/settings.tsv; others are warned about and skipped |
| sys-host | `syshost__setting` (every `SYSHOST_<X>` lookup, after the environment) and the menu rows at create (ORIGIN_PORT) | `[hos] <X>` = `SYSHOST_<X>` |
| input-host | at create, between the defaults and the environment (ORIGIN_PORT) | `[input] <name>` = the settings row name |

`nxglue_profile.h` is a single header with static functions: each module includes its copy from one .c file with
`NXGLUE_PROFILE_IMPL`, so two libraries in one process never share a symbol. Copies: `COPIES.tsv`, kept identical by
`tools/sync_shared.sh` (`make check`).
