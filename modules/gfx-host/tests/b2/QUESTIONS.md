# B2 test questions

These are the places where the spec leaves the expected behaviour open or contradicts itself. The tests never
encode a guess. A test that depends on an open question calls `TH_SKIP("QUESTIONS.md Qn ...")`, or it checks only
what the spec does state, with a comment naming the question. "Spec" means `include/gfxhost_next.h`,
`gfxhost_testing.h`, `gfxhost_util.h`, `docs/CONTRACTS.md`, `tests/data` and `tests/profiles`.

Q1-Q37 were raised against CONTRACTS r4. The r5 spec (commits 0d07c90..678e033) answers all of them except Q17's
`nm` half and Q36's layer use, which no B2 test needs. Q38-Q43, raised against r5, are answered by r6 (commits
4e4248b, 1873c3e, 9b67c5c). Q44-Q47, raised against r6, are answered by r7 (14c33ec). Each closed entry points to its answer.

## Open (r7)

**Q17 (part). The F5.4 `nm` check**
- Where: F5.4's check says "grep and `nm` per object".
- The ambiguity: no B2 target builds the library's objects for the test suite, so `check_sources.sh` runs only the
  grep (getenv only in `src/nvn/vulkan/driver_env.c`).
- Options: add a target that lists the objects, or keep the grep.

## Note on the getenv test (adopted into CONTRACTS §4 r6)

`t_settings.c` interposes `getenv` and counts only calls from the test executable itself (`dladdr` of the
caller). This assumes the library under test is linked statically, as `b2.mk` does (`B2_LIB=<archive>`). It is
done so that the Vulkan loader's own `HOME` / `XDG_*` lookups don't count. A shared-library build of gfx-host would
make these checks pass vacuously.

## Closed by r7

| Q | Was | Answer | Tests |
|---|---|---|---|
| Q44 | the seen-list format | CONTRACTS §2.5 r7 seen list: `gfxhost-seen <FMT>` header, `<stage> <hash> <variant> <spirv key>` lines | `t_setting_from_snapshot_applies` (B3) writes one and checks only its SPIR-V entries go |
| Q45 | E_BUSY with an idle instance; the lock file | CONTRACTS §2.5 r7 Locks: `<root>/.lock`, LOCK_SH by writers only while writing, LOCK_EX\|LOCK_NB by cache_clear; an idle instance holds nothing | `t_cache_clear_busy`, `_busy_exclusive`, `_idle_instance` |
| Q46 | cache_clear flags != 0 | gfxhost_util.h r7: E_INVALID | `t_cache_clear_flags` |
| Q47 | what cache_clear keeps; missing root | gfxhost_util.h r7: keeps root, `.lock` and unknown entries; missing root OK; non-folder root E_IO | `t_cache_clear_keeps_unknown`, `_missing_root`, `_root_is_file` |

## Closed by r6

| Q | Was | Answer | Tests |
|---|---|---|---|
| Q38 | the placement limit (16) was unreachable | header r6 `GFXHOST_MAX_THREAD_PLACEMENTS` = `GFXHOST_THREAD_ROLE_COUNT` (6); CONTRACTS §6 r6 (a duplicate within the limit is E_INVALID) | `t_limit_macros_match_table`, `t_placement_limit` |
| Q39 | hex case of `id-<hex>` | CONTRACTS §2.5 r6 hex text: always written lowercase, parsed in either case | `t_id_config`, `t_config_id_folder` (exact compare) |
| Q40 | `gfxhost_reset` and knob effects in B2 | CONTRACTS §1.12 r6: reset only restarts the guest frame count; `GFXHOST_CACHE_RESET` only stored in B2, effect B3 (§2.5 r6) | `t_cache_reset_stored`; reset tests unchanged; reset effect tests B3 |
| Q41 | does create make `cache_root` | CONTRACTS §1.2 r6: mkdir -p, mode 0700 (root, driver folder, per-game folder for CONFIG); E_IO text; cleanup of folders it made | `t_create_makes_cache_folders`, `t_create_cache_root_io_error`, `t_create_failed_keeps_old_folders`, `t_create_failed_removes_made_root` |
| Q42 | `replace=` path join; `0X` | gfxhost_util.h / CONTRACTS §1.11 r6: cwalk join with base_dir, read() gets the joined path; `0x` / `0X`; absolute or `..` is E_INVALID with the line | `t_util_rules_hex_case`, `t_util_rules_replace_join`, `t_util_rules_replace_refused` |
| Q43 | unknown rotation / filter in `present_set` | CONTRACTS §1.6 r6: E_INVALID in a field selected by `set`; any flip bit with the FLIP set bit is E_UNSUPPORTED | `t_present_set_unknown_values`, `t_present_set_flip_reserved` |

## Closed by r5

| Q | Was | Answer |
|---|---|---|
| Q1 | B2 scope; create is B3 | CONTRACTS §1.12, r5: minimal create / destroy in B2, no library threads |
| Q2 | the minimal config | CONTRACTS §1.2 r5: size, host_abi, host, cache_root, nothing else |
| Q3 | `gfxhost_threads` 0 in sync mode | §0 table r5, header, gfxhost_testing.h: 0 with last error clear |
| Q4 | when last_error clears | §0 r5 / §1.1 r5: every call that can fail sets it on failure, clears it on success |
| Q5 | last_error text | §0 r5: `<call>: <GFXHOST_E_ name>: <detail>` (checked by `b2_create_fails` and `t_last_error_format`) |
| Q6 | only four abi selectors | header r5 `GFXHOST_ABI_HASH` .. `_DRIVER_ENV` (5..10), §1.1 r5 |
| Q7 | result_name of 0x10 / 0x11 | §1.1 r5: "GFXHOST_UNKNOWN" |
| Q8 | `.size` on output arrays | §0 C1 r5: the library writes it, the caller sets nothing |
| Q9 | generator specs | CONTRACTS §5.2 r5 (matches the tests' interpretation) |
| Q10 | fallback id / folders not observable | §3 r5 `id_name`, `game_dir`, `pipeline_file`; §2.5 r5: folders exist at create (CONFIG) / at the freeze |
| Q11 | ID_NONE vs OPEN | header r5: NONE is never reported by a live instance |
| Q12 | snippet over the limit | §5.4 r5: size is not content, E_LIMIT (§6, §0 precedence) |
| Q13 | kind of HOOK / ASYNC_ONLY / BLOCKING rules | §1.5 r5 rule kinds; header GFXHOST_RULE_* r5 |
| Q14 | error precedence | §0 r5 precedence list |
| Q15 | n = 0 | §1.5 r5: add_shader_rules OK with id 0, first_id_out may be NULL; prep_add n 0 with NULL or not |
| Q16 | duplicate keys, alias vs new name, lookup knob | §1.2 r5 (duplicate: E_INVALID), gfxhost_util.h r5 (new name wins; first alias), `gfxhost_setting_get` + NXGLUE_DEBUG_FEATURE=cb_vec4 |
| Q17 | getenv file | r5 / F5.4 r5: only `src/nvn/vulkan/driver_env.c`; the cache root comes from `gfxhost_util_default_cache_root` (the `nm` half stays open, above) |
| Q18 | render-scale edge cases | §1.6 r5 set_render_scale row |
| Q19 | setter numbers | §1.6 r5: present_set, rule_enable (same state too), pacing_set, set_render_scale; guest clock none |
| Q20 | placement duplicates, worker count | §1.2 r5 (duplicate or unknown role: E_INVALID); §1.4 r5 (1 .. one per CPU; at most m) |
| Q21 | unknown prep_add stage | header / §1.5 r5: E_INVALID (STAGE_ANY included) |
| Q22 | synthetic blobs reaching on_shader | §1.5 r5 Post: on_shader runs before decode (B3) |
| Q23 | stats_level unknown bits | §1.8 r5: ignored |
| Q24 | EV_THREAD timing | §1.8 r5: only for threads that start or end after create |
| Q25 | interest / hook mismatch | §1.2 r5 E_INVALID; ABI rule 5 r5 |
| Q26 | module missing | §1.2 r5: E_MODULE_VERSION (absent or older) |
| Q27 | cancel_waits with a waiter | §1.2 r5: a waiter exists only from B3 |
| Q28 | misuse logging with NULL inst | §0 r5: the call does nothing |
| Q29 | release builds | §4: "A release library refuses a non-NULL testing with E_UNSUPPORTED" (unchanged; the separate release stub stays) |
| Q30 | no policy-default knob | §1.2 r5: NXGLUE_DEBUG_FEATURE=cb_vec4 is the B2 policy knob |
| Q31 | stats_passes unknown frame | §0 table r5 / §1.8 r5: 0 with E_NOT_FOUND |
| Q32 | handle_fault and last_error | §0 r5: never touches it |
| Q33 | hook_stats records | §1.8 r5: one per (plugin, hook) set, ordered, calls 0 if never called |
| Q34 | the version-1 size | §0 C1 r5: `sizeof` in the first release (pinned in tests/abi at ABI_BASE) |
| Q35 | guest_zero void vs result | §0 table r5 / §1.3 r5: GfxhostResult (OK, E_NOT_FOUND) |
| Q36 | Profiles layer absent | §4 r5: a Vulkan-Profiles layer build, `make profiles-ci` intersected files; "No B2 test needs the layer" |
| Q37 | rules text grammar | CONTRACTS §1.11 |

The r4 contradictions listed earlier are resolved by r5:
- F5.9 / F6.22 now say "every call that can fail";
- unknown flag bits are ignored while unknown values are refused (rule 2);
- `GFXHOST_KILL_EXIT_CODE` is 86, not 77;
