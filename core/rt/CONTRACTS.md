# core/rt CONTRACTS

The runtime core: the loader and the small Horizon kernel behind `nxglue_rt.h`, as it stands today (history: git and
CHANGELOG). A port pins a commit. Every rule below names the test that holds it (`make -C core/rt test`).

## 0. Common rules

- **No environment.** The library never calls `getenv`. Debug knobs come through `NxrtHost.env(ctx, suffix)`, read
  once in `nxrt_init`: `CORE_GATES`, `TICK_SCALE`, `NO_THREAD_REAP`, `TRACE_SVC` (1 or a record path), `IPC_STRICT`, `LOG_CORES`, `DEV_VERSIONS`,
  `THREAD_DUMP`, and `GAME_LIB` (read when the game code library is looked for).
- **No signal handler, no process exit.** The library never calls `exit`, `_exit` or `atexit` and installs no
  handler. ExitProcess and a failed boot go to the host: `quit(why)` and `fatal(text)`. `fatal` must not return (if
  it does, the library aborts).
- **No port name, no game name, no title id** in `src/` or `include/nxglue_rt.h`. Everything that differs between
  games is data in `NxrtGame` (section 3). `tests/rules.sh` and the framework deny patterns check it;
  `t_svc/t_profile2` boots two profiles in one process.
- **Links nothing but libc and pthread.** `libnxglue_rt.a` has no undefined symbol of a module, of the lifter or of a
  port. Only `src/main.c` (`nxrt_main`) uses the nxglue core (`nxglue_run`, `nxglue_idle_pump`, `nxglue_quitting`);
  a program that does not call `nxrt_main` links without the core (`tests/rules.sh`).
- **Hooks and locks.** No library lock is held across a host or CPU hook, with three exceptions that must not call
  the library: `NxrtHost.log`, `NxrtCpuOps.ctx_describe`, `NxrtCpuOps.ctx_print_chain`.
- **Which calls block.** `nxrt_svc` (waits, sleeps, IPC), `nxrt_gate_reenter` / `nxrt_block_end` /
  `nxrt_preempt_point` (wait for a core gate, at most `gate_give_up_ms`), `nxrt_stop_threads` and `nxrt_teardown`
  (until every guest thread ended), `nxrt_thread_*` starts (a join of finished threads). Everything else takes the
  kernel lock for a bounded time or no lock.
- **One instance per process.** `nxrt_init` once; `nxrt_shutdown` (tests) allows another.

## 1. Versions, struct sizes, result codes

- `abi` fields carry the one library version `NXGLUE_ABI` (top-level CONTRACTS 3); a struct with another `abi` is
  `NXRT_E_ARG`. The version string follows the framework `VERSION`. Separately built game code has its own numbers:
  `NXRT_GAMELIB_ABI` (`_A32`) and `NXRT_SDK_PLAN_ABI` (section 9). New fields go at the tail of a size-gated struct.
- `NxrtConfig`, `NxrtGame`, `NxrtCpuOps`, `NxrtHost` start with `size, abi`. A shorter struct (an older port) is
  accepted and the missing tail reads as zero / NULL. `NxrtStats` and
  `NxrtModule` carry `size`; `nxrt_stats` writes only what fits (`t_svc/t_init_args`).
- The tables are copied by `nxrt_init`; the strings and arrays they point to must stay valid.
- Layout: `tests/abi/layout_lp64.txt`, checked by `make abi-check`; the header compiles as C11 and C++17.
- Host-side results are `NxrtErr`. Guest results are the Horizon codes `NXRT_R_*`, returned in `x[0]`.
- Outside the ABI: `nxglue_rt_testing.h`, everything under `binders/` and `tests/`.

## 2. CPU boundary

The kernel never sees a CPU struct.

- **Register view.** `nxrt_svc(uint64_t *x, uint32_t imm, uint64_t pc)`: `x[0..7]` are arguments in and results out,
  64-bit Horizon ABI, read and written in place. For a 64-bit guest `x` is the lifter's own register array (no
  copy). The kernel reads and writes no other register on this path. It finds the thread through its own
  thread-local pointer.
- **The context must be current** (all guest registers stored where `ctx_describe` reads them) at an SVC, at a host
  function call, and for a dump. Registers a lifter keeps in locals of callers further up are not in the context;
  that limits only the dump's call chain.
- **`NxrtCpuOps`**, filled by the port's binder; none is called per SVC:
  - `ctx_size`, `ctx_align`: one context per guest thread, allocated and freed by the kernel.
  - `ctx_init(ctx, start, owner)`: registers from `start->args[0..nargs)`, stack pointer `start->sp`, thread pointer
    `start->tls`; the exclusive monitor cleared. Called at CreateThread and again for the main thread's arguments.
  - `ctx_run(ctx, entry)`: runs guest code; returns when the entry function returns. The kernel may leave it by a
    non-local jump (ExitThread, a reboot): no host lock may be held across a call into the guest.
  - `ctx_describe`, `ctx_print_chain`: dumps; may be called with the kernel lock held, on another thread's context.
  - `thread_enter` / `thread_leave`: on each guest host thread, around `ctx_run` (floating-point mode, crash handler).
  - `ctx_inherit(to, from)`, `ctx_result(ctx)`: fibers (section 10). Not called unless a fiber is switched to.
  - `preempt_changed()` (NULL: none): called after every kernel change of `*preempt_word` (the gates' bit 1, a
    stop), on the thread that changed it, possibly with a kernel or gate lock held: it must not call the library. A
    lifter that keeps per-thread copies of the word (guest-lifter's Cpu.gate_flags) refreshes them here. The kernel
    changes the word with sequentially consistent atomics. Test: `tests/t_gate.c` t_priority_preempts (set + clear).
- **Exclusive monitors.** The kernel never reads or writes a monitor. Every kernel write to a guest word (mutex
  word, condvar key, arbiter value) is a sequentially consistent host atomic made under the kernel lock, so a guest
  exclusive store that raced it fails by value.
- **The binder's duties** (next step; header-only, compiled in the port): map the lifter's hook names to
  `nxrt_svc`, `nxrt_ticks`, `nxrt_unwind_point`, `nxrt_gate_reenter`, `nxrt_preempt_point`, `nxrt_current_ctx`; hand
  the lifter's preemption word to `NxrtConfig.preempt_word`; assert the lifter ABI it was written for.
- **Preempt word.** While a higher-priority thread waits for a held core gate the kernel sets bit 1 of
  `*preempt_word` (atomic or / and); generated code tests the word at function entry and calls
  `nxrt_preempt_point`. Other bits are the lifter's.

## 3. Profile and flags

**Rule: any behaviour one game needs from the library is a profile key with a default.** The library has no
per-port branch, no port list and no title-id table; a comment explains a behaviour by what a game does, not by
which game. Keys of `NxrtGame` (0 / NULL = the default):

| key | default | what it sets |
|---|---|---|
| `title_id` | none (required for mods) | GetInfo 18 (program id); the mods folder name |
| `builds[]`, `nbuilds` | none | main build id -> `version`, `tag`, `NXRT_BUILD_DEV` (known only with the `DEV_VERSIONS` knob) |
| `guest_bits` | required: 64 or 32 | 32: ELF32 modules (section 4), A32 game code tables (`NXRT_GAMELIB_ABI_A32`), the A32 boot entry names; use `NXRT_LAYOUT_A32` and the A32 binder |
| `layout` | required | the address layout (section 6); presets `NXRT_LAYOUT_A64`, `NXRT_LAYOUT_A32` |
| `modules[]`, `nmodules` | none | load and lookup order, bases, `NXRT_MODSPEC_*` |
| `entry_symbol`, `entry_nargs` | SDK start function, 4 | the main thread's entry and argument count (4 or 5) |
| `flags` | 0 | the table below |
| `gate_cores`, `gate_give_up_ms` | 4 (at most 8), 250 | core gates (section 5) |
| `host_stack_bytes`, `fiber_host_stack_bytes` | 256 MB, 1 MB | reserve per guest thread / fiber |
| `gamelib_name`, `gamelib_entry`, `gamelib_id` | none, none, "dev" | the game code library (section 4) |
| `app_memory_bytes` | `0xCD500000` | GetInfo 6 / 21 |
| `thread_name_prefix`, `main_thread_name` | "g", "g-main" | host thread names (section 5) |

Per boot, from the game's own files rather than the profile: the system resource size (GetInfo 16), the main
thread's priority and stack size (`main.npdm`, section 8).

| flag | meaning | off means |
|---|---|---|
| `NXRT_F_CORE_GATES` | one running thread per guest core, priority order (section 5). The `CORE_GATES=0` knob turns it off | every thread side by side |
| `NXRT_F_FIBERS` | host fibers (section 10) | `nxrt_fiber_*` answer `NXRT_E_UNSUPPORTED` (`find` / `current` NULL); nothing else changes |
| `NXRT_F_RTLD_INTERPOSE` | a module's own defined global names bind through the global lookup (section 4) | they bind to the module's own definition |
| `NXRT_F_THREAD_REAP_OFF` | debug: finished threads are not joined (also the `NO_THREAD_REAP` knob) | joined at the next thread start |
| `NXRT_F_NO_PREEMPT_WORD` | the CPU has no function-entry preemption: every SVC is a preemption point, logged once at init | SVCs test the gate only while the word's bit 1 is set |

Unconditional, because each acts only when the guest asks: DT_RELR, GNU-hash symbol counts, GetInfo 16 / 17 / 20 /
23 / 28, the page-accurate physical map, SVC 0x5F, thread reaping, TLS slot reuse.

A new behaviour enters as a flag whose off state is the old behaviour.

## 4. Loader

- **Formats.** NSO0, segments stored or LZ4; MOD0; ELF64 dynamic table with RELA, JMPREL and RELR; relocation
  types ABS64, GLOB_DAT, JUMP_SLOT, RELATIVE (another type: `NXRT_E_FORMAT`). Symbol count from DT_HASH, else from
  the GNU hash table (the end of the last chain). File reads are bounds-checked: a truncated or inconsistent file
  is `NXRT_E_FORMAT`, a missing one `NXRT_E_IO`, and nothing stays half-loaded (`t_loader/t_bad_files`). No NRO.
- **32-bit modules** (`guest_bits` 32, `src/loader/elf32.c`, `t_elf32`): ELF32 dynamic table with REL, JMPREL and
  RELR (32-bit words), the addend in place; types R_ARM_ABS32 (S + A), GLOB_DAT (S), JUMP_SLOT (S: the word in place is
  the PLT's, not an addend), RELATIVE (B + A); another type is `NXRT_E_FORMAT`. Symbol count from DT_HASH, else the
  GNU hash table (4-byte bloom words). A module must end below 4 GB. Binding order, interposition, symbols and the
  log lines are the 64-bit side's (one implementation, `nxrt_elf_bind`).
- **Module order** = the profile's order = lookup order. `NXRT_MODSPEC_OPTIONAL`: skipped when the file is missing.
  `NXRT_MODSPEC_ONLY_IF_LIFTED`: also skipped when the game code has no such module (`NxrtHost.module_lifted`,
  default: the loaded game code library's module list); its imports then bind to the host. At most 8 modules.
- **Binding order of an undefined name** (`t_loader/t_load_and_bind`): 1 a host implementation
  (`NxrtHost.host_symbol`); 2 a guest definition, the first module in lookup order; 3 zero for a weak name; 4 a
  logging stub from the host (`NxrtHost.stub_symbol`).
- **Defined names** bind to the module's own definition. With `NXRT_F_RTLD_INTERPOSE` a global or weak, default-
  visibility name binds through the global lookup, unless the module is linked symbolic (`t_loader/t_interpose`).
- **Symbols.** `nxrt_symbol(name)`: first definition in lookup order (hash index). `nxrt_symbol_at(addr, &off)`: the
  function symbol at or before `addr` inside that address's module (sorted index, built on first use, thread-safe).
- **Builds.** `nxrt_peek_build(path)` from an NSO header alone; `nxrt_build()` after `nxrt_load` (NULL: unknown,
  logged with the id). Ports ask `nxrt_build()->version` / `->tag`.
- **Game code library.** `nxrt_gamelib_load(game_dir, why, n)`: once per `nxrt_init`; looked for at the `GAME_LIB`
  knob (loaded as given), `NxrtHost.resource_path(gamelib_name)`, then `game_dir/gamelib_name`; the two latter need
  a `<library>.id` file equal to `gamelib_id`. The entry returns `NxrtGamelibTables` with `abi == NXRT_GAMELIB_ABI`
  (`NXRT_GAMELIB_ABI_A32` = 3 for `guest_bits` 32: `addrs` and `count` point to uint32_t; same layout)
  and the same id, else the load is refused with a reason (`t_loader/t_gamelib_refusals`).
- **Mods.** `nxrt_mods_*`: folders under `mods/` of the working directory, the layouts listed in `src/loader/mods.c`;
  folders named after another title id are skipped; on / off state lives in the host (`mod_off`, `mod_set_off`).

## 5. Kernel

**Threads.** One host thread per guest thread. States: created (CreateThread; a TLS slot and a context),
started (StartThread; a second start is `INVALID_STATE`, `t_thread/t_double_start`), finished (the entry returned,
ExitThread, or a reboot; the thread object is signaled), joined (reaped at the next thread start, or by the
reboot), freed (joined and no handle left). A host thread id is published by the thread itself under the kernel
lock before it can be seen as finished (`t_thread/t_reaper_race`). Thread ids count from 0x50 per boot. Host thread
names: the guest's own once `nxrt_thread_set_name` reports it, else `<thread_name_prefix><id>p<prio>c<core>`; the
main thread `main_thread_name` (profile keys, section 3).

**Handles.** 4095 slots; a new handle takes the first free slot from 1 and is `0x100 + slot` (the numbering every
port had; `t_handle/t_slot_numbering`). Objects are reference-counted (handles, host references, the thread list)
and freed at zero. Every handle read is under the kernel lock. `0xFFFF8000` is the calling thread.

**Locks.** One kernel lock; one lock per core gate; a leaf lock for the region list. Order: kernel lock, then one
gate lock; never the reverse; a thread never waits for a gate while it holds the kernel lock (asserted in
`NXRT_DEBUG` builds, `make test-debug`). IPC handlers run with no kernel lock held.

**Safe points.** A guest thread can be ended (reboot, ExitThread) only at: SVC entry and exit, a host function
call (the binder's `nxrt_unwind_point`), a preemption point (`nxrt_preempt_point`: a function entry or loop back
edge of generated code that tests the preempt word's bit 1, which a stop sets), inside a kernel wait or sleep (which
returns early while `nxrt_unwind_flag` is set; sleeps in slices of 50 ms). A loop with none of these (a CPU with
`NXRT_F_NO_PREEMPT_WORD`, or code generated without loop-edge preemption points that spins without a call) cannot
be stopped: the stop lists it every 3 s.

**Core gates** (`NXRT_F_CORE_GATES`; `t_gate/*`). A thread pinned to one core (CreateThread's core, -2 = core 0; a
one-core affinity mask) holds that core's gate while it runs guest code. -1 or a wider mask: no gate.
- It hands the gate on in every kernel wait, sleep, yield and IPC call, and in host waits bracketed by
  `nxrt_block_begin` / `nxrt_block_end`; it takes it back on the way to guest code.
- The next holder is the highest-priority waiter (lowest number), then the earliest.
- A higher-priority waiter gets the gate at the holder's next preemption point (function entry through the preempt
  word, or an SVC). Equal priorities take turns at waits and yields only.
- A thread that waited `gate_give_up_ms` runs without the gate this once; it is logged and counted in
  `NxrtStats.gate_give_ups`. A smoke run treats a nonzero count as a failure (a holder in a host wait without
  `nxrt_block_begin`, or a spin loop with no preemption point).
- The give-up is for a holder that is not in guest code. A waiter that waited half of `gate_give_up_ms` asks the
  holder (the preempt word's bit 1); a holder that reaches a preemption point answers, and the waiter then waits
  another `gate_give_up_ms` instead of giving up: a thread that runs guest code keeps its core against equal and
  lower priorities for as long as it does not wait, as on the console (a game may rely on it: a setup thread and
  the main thread of one core and one priority). It is logged once per wait ("no give-up") and not counted. After
  40 windows (10 s at the default) the waiter gives up as above.
- SetThreadCoreMask takes effect at the target's next gate change; the reported core is the mask's only core, else
  the ideal core if it is in the mask, else unchanged if still in the mask, else the mask's lowest.

**Wait semantics per SVC** (`t_sync`, `t_arbiter`, `t_waitsync`):
- *ArbitrateLock(owner, addr, tag)*: if the word is not `owner | WAITERS` any more, OK at once (the caller looks
  again). Else the thread waits until the mutex is handed to it. Cancelled reads as OK.
- *ArbitrateUnlock(addr)*: hand-over rule: the word becomes the highest-priority waiter's tag, with the waiters bit
  if another thread still waits, and that thread wakes; nobody waiting: 0. The tag written is the one the waiter
  passed (its own handle for every SDK caller). **Wake order** (every waiter set: mutex, condvar key,
  arbiter address): the higher priority first, then the thread that has waited longest, as on the console (12-01;
  before, equal priorities woke the most recent waiter first: `t_mutex_tie_oldest_first`, `t_condvar_tie_oldest_first`,
  `t_arbiter/t_signal_tie_order`). A signalled condvar waiter whose mutex is held queues for the mutex from the signal
  on, behind its earlier waiters (`t_condvar_mutex_queue_order`).
- *WaitProcessWideKeyAtomic(mutex, key, tag, timeout)*: **sets the key word to 1, then** releases the mutex by the
  hand-over rule, and waits. The key is written first because the SDK signals only on a non-zero key, read in user
  space under the mutex: a free mutex with key 0 during a wait is a lost wake (`t_condvar_key_before_release`).
  **A wake hands the mutex to the thread before it returns OK.** **Timeout or cancel returns without
  the mutex**; the caller takes it again itself (`t_condvar_no_retake`). **A wake that races the timeout wins**: if
  a waker finished with the thread while the timed wait was returning, the result is the waker's, never Timeout
  (`t_condvar_timeout_race`). `make test` proves both tests fail on the old code (`tests/variants.sh`). Timeout 0
  does not wait (Timeout, without the mutex). After a Timeout or Cancel the key word reads 0 again when no other
  thread waits on it (`t_condvar_timeout_key`, `t_condvar_no_retake`).
  Stress: `t_condvar_lost_wake_stress` (SDK-style producers and consumers; a lost wake hangs it).
- *SignalProcessWideKey(key, count)*: wakes waiters in wake order, `count <= 0`: all. Each takes its mutex if
  the word is 0, else becomes that mutex's waiter (waiters bit set). The key word is cleared when no waiter is left.
  **A kernel take of a free word keeps the waiters bit** when other threads still wait on that word: without
  it the new owner's user-space unlock stores 0 and they never wake (`t_mutex_take_keeps_waiters_bit`).
- **"Already ours".** Rule: a thread never becomes a waiter of a mutex whose word names
  it as owner, because only it could wake itself. If the word already holds the signalled thread's tag, the signal
  completes the wait: OK, it owns the mutex. Two port copies lacked the check; with it removed
  `t_sync/t_already_ours` hangs (`tests/variants.sh`). No valid guest program reaches the state once the two rules
  above hold, so the check costs nothing and removes a self-deadlock.
- *WaitForAddress / SignalToAddress*: the three wait types and three signal types of the console kernel; value
  checks give `INVALID_STATE`, an unknown type `INVALID_ENUM`, timeout 0 `TIMEOUT` without waiting. A signal with a
  count wakes in wake order. The kernel changes the word (DecrementAndWaitIfLessThan, IncrementIfEqual,
  ModifyByWaitingCountIfEqual) by compare-and-swap, so a racing guest atomic is never undone (12-01,
  `t_arbiter_cas_race`); a value that changed under it gives `INVALID_STATE`.
- *WaitSynchronization(handles, count, timeout)*: the lowest signaled index; `INVALID_HANDLE` (logged, first 8) for
  a handle that is none; timeout 0 polls; CancelSynchronization ends the current or the next wait with `CANCELLED`.
- *Timed waits* use the monotonic clock (`t_time/t_deadline_monotonic`; `tests/rules.sh` forbids the wall clock
  outside the macOS branch, which has no monotonic condition variables).
- *Blocked time*: time inside kernel waits, sleeps and gate waits is added to the calling thread's
  `nxrt_blocked_ns()` on the host clock, as before (frame pacing reads it).

**SVC table.** Implemented: 0x01 SetHeapSize, 0x02 SetMemoryPermission, 0x03 SetMemoryAttribute (no-op), 0x04 / 0x05
MapMemory / UnmapMemory, 0x06 QueryMemory, 0x07 ExitProcess (host `quit`, then the thread ends), 0x08-0x0A
Create / Start / ExitThread, 0x0B SleepThread, 0x0C / 0x0D thread priority, 0x0E / 0x0F core mask, 0x10
GetCurrentProcessorNumber, 0x11 / 0x12 / 0x17 Signal / Clear / ResetSignal, 0x13 / 0x14 shared memory, 0x15
CreateTransferMemory, 0x16 CloseHandle (always OK), 0x18 / 0x19 WaitSynchronization / Cancel, 0x1A-0x1D mutex and
condvar, 0x1E GetSystemTick (19.2 MHz), 0x1F ConnectToNamedPort, 0x21 / 0x22 SendSyncRequest (section 7), 0x24
GetProcessId (0x81), 0x25 GetThreadId, 0x26 Break (notification: OK; else fatal), 0x27 OutputDebugString, 0x29
GetInfo, 0x2C / 0x2D physical memory, 0x34 / 0x35 address arbiter, 0x45 CreateEvent, 0x5F FlushProcessDataCache
(no-op). Any other number is fatal. `NxrtConfig.svc_overrides` is consulted first for the numbers it names
(section 9). Thread SVCs on a handle that is not a thread answer `INVALID_HANDLE`. A kernel personality (section 15) replaces this table for the process; without one nothing changes.

**GetInfo** (`t_svc/t_getinfo`): 0 `0xF`; 1 all ones; 2 / 3 alias base / size; 4 / 5 heap base / max; 6, 21
`profile.app_memory_bytes`; 7, 22 heap size + `0x4000000`; 8, 9 zero; 11 random; 12 / 13 the window; 14 / 15 stack base / size;
16 the system resource size (`nxrt_set_system_resource_size`; `nxrt_boot` reads it from `main.npdm`); 17 zero; 18
`profile.title_id`; 20 a page of the HLE heap, one per boot; 23 one; 28 zero. Anything else: `INVALID_ENUM`, logged.

## 6. Guest memory

- **Identity map.** A guest address is a host address (`nxrt_g2h`). The host reserves `[guest_lo, guest_hi)` before
  `nxrt_init` and provides `commit` and `reset_guest`. The library never changes host page protections.
- **Layout presets** `NXRT_LAYOUT_A64`, `NXRT_LAYOUT_A32`: the exact numbers every 64-bit / 32-bit port used.
- **Regions** (QueryMemory; `t_mem/t_query_walk`): sorted list, at most 4096; types 3 code, 4 module data, 5 heap,
  6 shared memory, 7 physical, 0xB alias map / stack, 0xC TLS. A boot starts with TLS and each module's text
  (r-x), rodata (r--), data (rw-), then the main stack.
- **SetMemoryPermission**: always OK. The value is recorded when the range is exactly one region; a part of a
  region is counted (`NxrtStats.perm_ignored`) and left alone: the list is never split, so a guest sees the regions
  it saw before the library (`t_mem/t_permission`).
- **MapMemory / UnmapMemory**: by copy, and copy back.
- **MapPhysicalMemory**: backs only the pages not mapped yet (zeroed) and leaves mapped pages and their contents
  alone; adjoining physical regions are one region. UnmapPhysicalMemory cuts ranges out (`t_mem/t_physical`).
- **TLS**: 0x200 bytes per thread from the TLS region; the slot of a joined thread is zeroed and used again, lowest
  first; a full region makes CreateThread answer `OUT_OF_RESOURCE` (`t_thread/t_many_short_threads`, `t_tls_full`).
- **HLE heap** (`nxrt_hle_alloc`): zeroed, 16-aligned, never freed within a boot; full is fatal.
- **A reset wipes** the region list, the heap size, TLS slots and the HLE heap; the host's `reset_guest` then
  wipes the window itself.

## 7. IPC

- **Entry.** SendSyncRequest (0x21) uses the calling thread's TLS block (0x100 bytes); SendSyncRequestWithUserBuffer
  (0x22) its buffer and size. The core gate is left first; **no library lock is held while a handler runs**.
  ConnectToNamedPort knows `sm:` only (any other name: `NOT_FOUND`).
- **Message forms** (`src/ipc/codec_cmif.c`, `codec_tipc.c`; golden bytes in `t_ipc`): CMIF request (4, 6),
  control (5, 7: 0 ConvertCurrentObjectToDomain, 2 / 4 CloneCurrentObject(Ex), 3 QueryPointerBufferSize = 0x8000),
  close (2; TIPC 15), domain messages (1 send, 2 close object; ids written after the data), TIPC (type >= 16, command
  = type - 16, no SFCI header). The bytes written are those of every port's ipc.c; the first 0x100 bytes of the
  buffer are zeroed before the response.
- **Limits** (`NXRT_IPC_MAX_*`): 8 descriptors of each kind, 8 copy and 8 move handles, 8 domain input objects, 8
  new objects, 0x200 data bytes. A request over a limit answers `OUT_OF_RESOURCE` without calling the handler; a raw
  area past the buffer is cut to it; a response larger than the buffer is cut to it (data last) and logged. A domain
  has ids 1..255; a new object when it is full is not added and the response result is `OUT_OF_RESOURCE`. Each is counted in `NxrtStats.ipc_limit_errors` (`t_ipc/t_limits`, `t_domain_300`).
- **Lifetime.** A session is a kernel object holding one reference on its service (or sharing a domain).
  `NxrtService.refs` counts sessions + domain slots (a new service starts at 0, as before). The last reference runs
  `on_close`, or for a provider object the provider's `release`. A close message releases at once; **a session
  handle closed without one releases too** (new: the old copies kept the service), after the kernel lock is
  dropped (queued, `nxrt_ipc_drain`). Clones share the domain; the domain goes with its last session and releases
  every slot. Library-made provider objects are freed at their release; port services are never freed (port code
  may keep the pointer). A close message racing a request on the same session is not supported (the guest SDK
  serialises a session).
- **Reset.** `nxrt_reset` closes every session **without** running `on_close` or `release` (no hook under the
  lock; the reset hooks already dropped per-boot state); providers get their own `reset` call from
  `nxrt_teardown`, after the reset hooks and before `nxrt_reset` (`t_ipc/t_reset_sessions`, `t_provider`).
- **Registry order** (`t_registry_order`): (1) `NxrtConfig.services[]`, (2) the linker section `NXRT_SERVICE()`
  (ELF `nxrt_services`), (3) the library's `sm:`, (4) providers in registration order (`nxrt_ipc_add_provider`, at
  most 4, kept for the process; `nxrt_shutdown` drops them), (5) the logging stub (ok, 0x40 zero bytes; counted in
  `ipc_stubbed`), or with the `IPC_STRICT` knob a fatal error (`t_strict`).
- **Served by** (`t_served_by_shadow`; dup_check): the first lookup of each name (per process, up to 256
  names) logs `[sm] GetService <name> -> port table | port section | core/rt | provider <name> | stub`. A name the port
  answers from (1) or (2) is also offered to each provider once (`open`, then `release` at once): a provider that serves
  it gets `[sm] WARN <name>: the <port table|port section> shadows provider <p> ...` (the port copy wins). Log only;
  providers must keep `open` free of other effects.
- **Providers.** `open(name)` gives an object id (0: not served); `request(ctx, s, req, resp)` answers on
  `s->object`; new objects come back as `nxrt_provider_object(s, id, name)` through `nxrt_ipc_return_object`.
- **The game's RomFS** (`bridge/romfs.c`): `nxrt_bridge_romfs_open(folder, ...)` lays sys-host's image over the
  folder with the applied mods as layers; `nxrt_bridge_gamedata_open(data_root, settings_prefix, ...)` does the same over the base source sys-host
  picks (env `NXGLUE_GAMEDATA`, `gamedata.src`, `romfs/`; sys-host CONTRACTS 4.15). Mod tallies come from
  `syshost_romfs_file_replaced` [t_bridge_romfs]. `nxrt_bridge_gamedata_open_top(..., top, top_name, ...)` puts one more folder above the mods as layer 0 (a caller's run-scoped folder, e.g. core/port's warp
  files; not a mod: no tally) [t_bridge_romfs/t_gamedata_top_layer].
- **The bridge** (`bridge/`, `libnxglue_rt_bridge.a`, layer rt-bridge; `nxglue_rt_bridge.h`):
  `nxrt_bridge_hos_init(cfg)` after `nxrt_init` creates the one sys-host instance and registers it as a provider.
  Requests are copied field by field into `SyshostReq` and back (`t_bridge/t_field_copy`); a sys-host error is
  logged and answered ok with no data (as the ports' adapters). New objects are named by their Horizon interface
  (audren:u 0 IAudioRenderer, else IAudioDevice; audout:u IAudioOut); `before_request(ctx, inst, object, cmd)` is
  the port's place to apply a menu value sys-host reads at that call. The port's profile values for sys-host,
  `services` (NULL: none; else `syshost_services_select`, e.g. "acc,nfp", sys-host CONTRACTS 4.17) and `nfp` (1:
  `syshost_nfp_setup` enable, 4.6), are given once right after the create; sys-host's own settings (environment, then
  nxglue.profile `[hos]`) still win (`t_bridge` boot). The host table on the kernel: `g2h` identity,
  `guest_alloc` from `nxrt_hle_alloc` (aligned; `guest_free` does nothing: a reset gives it back), events (id = slot
  + 1; both handles made, as the ports did, so guest handle numbers stay), shared memory, `tmem_resolve`
  (`SYSHOST_OK` / `SYSHOST_E_NOT_FOUND`), `block_begin / end`, `thread_name`. sys-host's timer threads may signal at
  any time, a teardown included: the bridge's table lock is taken before the kernel's, and a teardown releases this
  boot's events (`t_events_across_reboots`). input-host has no IPC side (`input.c` is empty).
- **The audio side** (`bridge/audio.c`): `nxrt_bridge_audio_init(cfg)` after `nxrt_init` and before
  `nxrt_bridge_hos_init` makes the one audio-host instance on the kernel; sys-host forwards the audio services to it.
  The output is the port's (`cfg.out`) or, with the audio-port config (fields after `work_buffer`, read by `size`), audio-host's library output made by the bridge on `cfg.backend` (`out` and `backend` together:
  `NXRT_E_ARG`). The port gives values only: `data_root` (the calibration cache) and three getters on `port_ctx`
  (`audio_device`, `volume_percent`, `reverb`). The bridge applies the device and Volume at create and at
  `nxrt_bridge_audio_apply()` (the port calls it once its settings are read, `NXRT_BOOT_LOADED`), the Volume and the
  reverb switch before each `IAudioRenderer` cmd 4 / 10 (before the port's `before_request`), and serves the Audio
  output row: `nxrt_bridge_audio_select(name)`, `nxrt_bridge_audio_devices(names, cap)`; `nxrt_bridge_audio_output()`
  is the made output (NULL otherwise). `t_bridge_audio/t_audio_port_config`, `t_audio_short_config`.

## 8. Reboot and quit

- **Boot** (`nxrt_boot(root)`; `t_loader/t_boot`): `on_boot(BEFORE_LOAD)`; the game code library (if the profile
  names one; failure is fatal with its reason); `nxrt_load(root/exefs)`; `on_boot(LOADED)`; the start memory map;
  `on_boot(KERNEL_READY)`; `main.npdm` (main thread priority and stack size, system resource size; its program id
  is compared with `profile.title_id`, a mismatch is logged); the entry: `profile.entry_symbol`, else the SDK start
  function in its 4- then 5-argument form; the main thread with `args[0]` = its handle and the rest from
  `NxrtHost.entry_args`; `on_boot(MAIN_STARTED)`. It returns at once; the caller runs its event loop.
- **Stop protocol** (`nxrt_stop_threads(idle)`): set `nxrt_unwind_flag` and the preempt word's bit 1 (kept until
  `nxrt_reset`; `t_reboot/t_reboot_spinwait`, `t_reboot_spinwait_gates`); wake every waiter every 2 ms; each thread
  ends at its next safe point; `idle` is called between rounds; threads still running are listed every 3 s; then
  all are joined. **If the host reports `quitting`, the stop returns false at once** and nothing is reset
  (`t_reboot/t_quit_during_stop`).
- **Teardown** (`nxrt_teardown`): stop; the reset hooks in table order; the providers' `reset`; `nxrt_reset`;
  `reset_guest`.
- **`nxrt_reset`**: closes every handle and frees every object, thread and module record. Objects host code made
  (`nxrt_event_create`, `nxrt_shmem_create`) turn *dead*: signal and clear do nothing (counted in
  `NxrtStats.dead_signals`), `nxrt_shmem_addr` is 0; the pointer stays valid until its release call. What survives:
  the configuration, the knobs, the counters, the loaded game code library, the mods list.
- **Quit**: the library never ends the process. ExitProcess calls `quit("ExitProcess")`; if that returns, the
  calling thread ends. `nxrt_main` leaves its loop when the core reports a quit.
- 100 rounds of 30 threads in every kind of wait: `t_reboot/t_reboot_100`.

## 9. Extension tables

- **SVC overrides** `NxrtConfig.svc_overrides[] = {imm, fn(x, pc) -> handled}`: consulted before the library's
  handler for the numbers the table names (one mask test otherwise); `false` falls through (`t_svc`).
- **Services** `NxrtConfig.services[] = {name, fn}` and the section form `NXRT_SERVICE("name", fn) { ... }`: a
  game-only service, or an override of a library or provider one (section 7 order).
- **Providers** `nxrt_ipc_add_provider` (section 7).
- **Reset hooks** `NxrtConfig.resets[]`: called by `nxrt_teardown` after the threads stopped, in order; then the
  providers' `reset`.
- **Events** `NxrtHost.on_boot(stage)`, `on_thread_start(thread)` (on the new host thread, before guest code).
- **Host allocator** `NxrtHost.hle_alloc`: a lifter runtime that already allocates from the HLE heap (guest-lifter's
  dispatch.c `hle_alloc`) gives it here, so one allocator owns the region; the binder provides
  `nxrt_guestlifter_hle_alloc`.
- **Host functions** stay the lifter dispatcher's mechanism (`HLE_FUNC`, section `hle_impls`).
- **SDK rows**: `nxrt_sdk_register(rows, n, env)` takes a -host library's SDK table converted to
  `NxrtSdkRow {name_hash, name, family, tier, flags, sig, fn}` (core sees no module header; `core/rt/bridge` converts
  sys-host's `syshost_sdk_table` at `nxrt_bridge_hos_init`; audio-host's table registers the same way when that module exists, a port without the bridge
  converts in its binder). The arrays and `env` are kept, not copied. A row is found by `nxrt_sdk_hash` (FNV-1a 64) of
  its mangled name through a hash index (`nxrt_sdk_find`); at most 8 tables and 8192 rows; a name registered twice
  keeps the first (one log line). `t_sdk/t_sdk_hash_and_find`, `t_bridge/t_sdk_rows`.
- **Bind plan**: a game code library generated with SDK rows (tools/sdkbind, guest-lifter CONTRACTS section r8) exports
  `NxrtSdkPlan nxglue_sdk_plan` (`NXRT_SDK_PLAN_SYMBOL`, format `NXRT_SDK_PLAN_ABI 1`): per entry the name hash, the
  sig hash, the tier, the layout variant and the family (no names), and a slot the runtime fills. `nxrt_load` binds the
  plan after placing the modules and before relocating them: each entry's slot gets the registered row's `fn` and
  `env`; an entry whose row is missing, or has another tier or sig, refuses the load (`NXRT_E_NOT_FOUND`, the log line
  names the regen and `sdk_bind = off`; nothing stays half bound). Another plan format: `NXRT_E_FORMAT`. **No plan =
  no change** (`sdk_bind = off`). `t_sdk/t_sdk_bind_plan`, `t_sdk_bind_refuses`.
- **Import order** is unchanged: the port's host implementation (`NxrtHost.host_symbol`, its `hle_impls`), then the
  guest definition, then zero for a weak name, then the logging stub. A bound SDK function is the guest definition
  whose lifted body is the generated thunk (gen.py `--hle`), so imports of it reach the row through the module's own
  code and a port's `HLE_FUNC` of the same name still wins.
- **Knobs**: `SDKBIND_SKIP=<family,...|all>` sets the slots' `skip` (a dual build, gen.py `--hle-keep`, then runs the
  lifted body: `t_sdk/t_sdk_skip_knob`); only a slot whose `twin` is 1 (the plan of a dual build, sdkbind `--keep`, sets it) is
  skipped, a player build logs that its rows stay bound (`t_sdk_skip_knob`); `SDKBIND_LOG=1` logs each bound row.
  `SDKDIFF=<family,...|all>` (mode F, dual builds only; `SDKDIFF_EVERY=<n>` compares every nth call, default 1;
  `SDKDIFF_FUZZ=<n>` adds n synthetic inputs per row) sets a twin slot's `skip` to `NXRT_SDK_DIFF | fuzz << 16 | every`:
  the dual thunk (tools/sdkbind `sdkdiff_rt.c`) runs the row on a shadow of guest memory and the lifted twin on the
  real one, keeps the twin's result and compares (`t_sdk_diff_knob`). `SDKBIND_SKIP` wins over `SDKDIFF`. No layout
  change: `skip` keeps its offset and size; 0 and 1 keep their meaning.
- **Binders** (`binders/`, header-only, compiled in the port, outside the ABI): `nxglue_rt_guestlifter.h` maps
  guest-lifter's hooks (`rt_svc`, `rt_ticks`, `rt_unwind_point`, `kernel_gate_reenter`, `kernel_preempt_point`,
  `kernel_current_cpu`, `loader_find_symbol`, `loader_symbol_at`; one port file defines `NXRT_GUESTLIFTER_DEFINE`)
  and gives `nxrt_guestlifter_cpu_ops()` (Cpu: TLS in `tpidrro`, entry via `guest_call`, alternate signal stack per
  thread) and `NXRT_GUESTLIFTER_PREEMPT_WORD` (`g_fnprof`). `compat/{rt,kernel,ipc,gamelib,hle}.h` keep the old
  names; `g_klock`, `kernel_signal`, `handle_get`, `kernel_new_handle` are left out on purpose (those lines are
  edited). A port's own leftovers of the old rt.h go in `rt_port.h` (included when present: generated by mk/nxglue-port.mk,
  core/port CONTRACTS 2.3, or the port's own file); the `plat_*` names are `compat/nxglue_platform_names.h`. `make
  binders-check` compiles the binder, the compat surface and guest-lifter's dispatch.c / fnprof.c (clang -Werror).
- **A32 binder** `nxglue_rt_guestlifter32.h` (guest-lifter arch = a32, `-DGUESTLIFTER_A32=1`; one port file defines
  `NXRT_GUESTLIFTER32_DEFINE`): the context is `NxrtGl32Ctx` {Cpu32 the A32 register file, Cpu its AArch64-shaped
  view}. Hooks as above plus `kernel_current_cpu32`; `rt_svc` takes the view guest-lifter's `src/a32/svc32.c`
  `rt32_svc` filled (the one table of the 32-bit SVC ABI: register pairs, moved arguments, r1:r2 results) to
  `nxrt_svc`. `nxrt_guestlifter32_cpu_ops()`: AAPCS32 start (r0-r3, a fifth argument on the 8-byte aligned stack),
  TLS in `tpidruro`, entry via `guest_call32`, describe from r11/r13/r14. `nxrt_guestlifter32_host_symbol` /
  `_stub_symbol`: imports through src/a32's HLE32 table. `compat/rt.h` and `compat/gamelib.h` give the A32 preset
  numbers and 32-bit tables under `GUESTLIFTER_A32`. `binders-check` also compiles it and every src/a32 file;
  `make binders-run32` runs a thread and SVCs through it against the library.
- **hid binder** `nxglue_rt_hid.h` (one port file, after `hle.h` and
  `kernel.h`): every input-host guest SDK row (input-host CONTRACTS 7: Npad state / style / hold / ShowControllerSupport
  / vibration, `hid.sixaxis`, `hid.sixaxis.ctl`, `hid.sevensixaxis`, touch, mouse, keyboard) as an `HLE_FUNC`, guest
  memory and the soft write tracking from `nxrt_bridge_sys_host()` (identity before the bridge exists), and the rows'
  `InputhostGuestHost`: one guest system event per npad id (No1..No8, Handheld) attached through the guest's
  `AttachReadableHandleToSystemEvent` on the calling thread, released at a reboot with `inputhost_guest_npad_reset`.
  The port calls `nxrt_hid_attach(ih)` once its instance exists. Generic per-poll work (player 1, before each connected
  state fill): `nxrt_hid_pad_obj()` (the controller object), the write watch over it (`ENV(NXRT_HID_WATCH_ENV)`, default
  name `NXRT_HID_WATCH_PAD`), and the movie hook's `nxrt_hid_press_plus()`. The one game-unique hook is
  `NXRT_HID_ON_STATE(c, npad_id, id_addr)` (warps, traces), run first. Groups a port leaves to the lifted SDK:
  `NXRT_HID_NO_SIXAXIS`, `_NO_TOUCH`, `_NO_MOUSE_KEYBOARD`, `_NO_VIBRATION_SEND`. Other files include it with
  `NXRT_HID_PROTOTYPES_ONLY`. `binders-check` compiles it (`binders/tests/compile_hid.c`).
- **hooks binder** `nxglue_rt_hooks.h` (shapes game-hooks + catchup, port rebuild 12-07; after the compat `rt.h`):
  `NxrtHookSite` + `nxrt_hook_sites` (hook rows by symbol or offset, first words checked, build tag, all-or-none),
  `nxrt_guest_call`, `nxrt_guest_peek`; and the catch-up clock driver `NxrtCatchup` + `nxrt_catchup_install` (from
  `hooks.on_boot` at `NXRT_BOOT_KERNEL_READY`): the game's fixed logic tick (one row per build; fn / orig are the
  driver's) runs `gfxhost_catchup_steps()` times per loop with its argument registers and lr restored, period = the
  game's present interval x 1/60 s; one tick while gfx-host's `gfxhost_catchup_allowed` says no (render skip, frame
  skip, bench uncap) or `active(c)` / the default (the pad not masked) says inactive; `before_extra(c, k)` before extra
  tick k; `game_clock(c, max_steps, orig)` instead for a game with its own accumulator (the tick is never repeated;
  max_steps 1 while inactive or refused, else the limit). Knob `<P>_CATCHUP` = off | on | <max steps> through
  `nxglue_port_env` (default on: `max_steps`, 0 = `GFXHOST_CATCHUP_MAX_STEPS`); one `[catchup]` line per 5 s. It reads
  the port entry, gfx-host, input-host and sys-host headers. Tests: `make binders-hooks` (t_hooks.c, t_hooks32.c).

## 10. Fibers

User-mode contexts that guest code switches between by hand (the SDK's nn::os fibers). Only with `NXRT_F_FIBERS`;
built for aarch64 and x86-64 on ELF and Mach-O (elsewhere, and in a process with a user-space shadow stack on, every
call answers `NXRT_E_UNSUPPORTED`, logged once). `t_fiber`; the flag-off answers: `t_svc/t_fibers_stub`.

- **A fiber** has its own guest context (`ctx_init` with `entry`, `sp = stack_top & ~15`, `args[0] = arg`, the
  creator's TLS and owner) and its own host stack: `fiber_host_stack_bytes` (default 1 MB, at least 256 KB, rounded
  to pages) reserved, not committed, with a no-access guard of max(64 KB, one page) below it. A game whose fibers
  recurse deeper sets a larger profile value. **Overflow** into the guard is a fault, never silent corruption. The
  library sets no signal handler: the host's SIGSEGV / SIGBUS handler (on an alternate signal stack) calls
  `nxrt_fiber_fault_note(fault_addr)` (async-signal-safe), which for an address in the running fiber's guard writes
  `[fiber] host stack overflow: fiber key ... (host stack ... bytes ...)` to stderr and answers true; any other address
  answers false and writes nothing. The host then reports and ends the process as for any fault (`t_fiber_guard`:
  the report, the 1 MB default, a larger profile value that holds the same recursion).
  There is no fixed table (`t_fiber_many`, 600). `NxrtStats.fibers_live` counts them.
- **Keys.** `nxrt_fiber_init(key, entry, arg, stack_top, &f)`: key is the guest object (the FiberType address).
  Again on a live key: the same fiber starts over (`NXRT_E_STATE` while it runs). `nxrt_fiber_create` = key 0
  (never found). `nxrt_fiber_find(key)`, `nxrt_fiber_key(f)` (`t_fiber_result`).
- **Switch** `nxrt_fiber_switch(to)`, from a guest thread (else `NXRT_E_STATE`): saves the running context (the
  thread's own, or a fiber) and resumes `to`; NULL resumes the calling thread's own context; `to` = the running
  one does nothing. `to` running on any thread, or finished: `NXRT_E_STATE`, nothing changes. It returns when
  something switches back. No library lock is held across the switch, and only the host's callee-saved registers
  move (no signal mask, no system call).
- **Thread state.** Before entering `to`, `ctx_inherit(to, from)` copies what belongs to the thread and not to one
  fiber: the thread pointers, the owner, the FP mode and status; it clears the exclusive monitor (the guest-lifter
  binder does exactly this). The host FP control register is not saved or loaded (the FP mode goes on). While a fiber
  runs, `nxrt_current_ctx()` and the dumps give the fiber's context, `nxrt_fiber_current()` the fiber (NULL on the
  thread's own context), `nxrt_thread_current()` the thread (`t_fiber_ping_pong`).
- **Another thread.** A suspended fiber may be resumed by any guest thread; it then carries that thread's state
  (`t_fiber_other_thread`). A fiber is marked not running only once its registers are saved.
- **The function returns**: the fiber is finished; `ctx_result` (x0 / r0; NULL op: 0) names the next fiber by key,
  0 = the current thread's own context. An unknown key, or a running / finished fiber, is fatal (`t_fiber_result`).
- **ExitThread or a reboot on a fiber**: the thread goes back to its own host stack first and unwinds from there;
  the fiber it was on is finished (`t_fiber_exit_thread`; 20 reboots with threads waiting, looping and hopping on
  fibers: `t_fiber_reboot`). `nxrt_reset` frees every fiber.
- **Destroy** `nxrt_fiber_destroy(f)`: `NXRT_E_STATE` while it runs; a finished or suspended one goes.
- **Host functions.** The library has none; `binders/nxglue_rt_guestlifter_fibers.h` gives guest-lifter ports
  InitializeFiber / FinalizeFiber / SwitchToFiber (NULL: the thread's own context) / GetCurrentFiber on these calls.
- **Sanitizers.** ASan and TSan builds tell the sanitizer about each switch (`make test-asan`, `make test-tsan`).
- **Windows** (windows-android plan W3, D7): Win32 fibers behind the same calls, so the OS keeps the thread's stack
  bounds right for the vectored fault handler and stack probes. A guest thread becomes a Win32 fiber at its first
  switch away from its own context and stops being one when it ends; each fiber owns one Win32 fiber (its host stack
  reserved at `fiber_host_stack_bytes`, committed as it grows, the OS guard page below), made again when
  InitializeFiber starts it over (no host stack: `NXRT_E_NOMEM`, and a restarted fiber stays finished). The FP mode is
  not switched (no `FIBER_FLAG_FLOAT_SWITCH`), as elsewhere. The overflow note: the host's vectored handler passes the
  stack overflow / access violation address to `nxrt_fiber_fault_note`. Same tests under Wine (G0 row `wine-unit`).


## 11. Tests and the trace format

- `make -C core/rt test`: the unit tests on a fake CPU (`nxglue_rt_testing.h`; t_stress 10 s per case), the bridge
  tests (a fake sys-host), the fault variants, `abi-check`, `rules-check`, `binders-check`. `make test-asan` (ASan +
  UBSan), `make test-debug` (lock-order asserts), `make test-tsan` (ThreadSanitizer), `make test-stress` (60 s per
  case), `make tests-build B=... CC=<cross> STATIC=-static` (binaries for a board run), `make bench` (bench_svc).
- `make -C core/rt test-wine` (G0 row `wine-unit`, windows-android plan W3): the unit
  tests in `WINE_TESTS` built for x86_64-windows-gnu with the tree's zig and run under Wine (`tools/wine-unit.sh`,
  the pinned portable Wine in `~/nxglue-deps/wine`, a scratch prefix). On Windows `tests/th.h` runs each case in a
  child process of the same executable (no fork). Wine is a black-box runner: never a G1 verdict. Windows host
  notes the suite pinned down: the jump back to a thread's start never unwinds (`_setjmp(buf, NULL)`,
  `t_exit_over_raw_frame`); timed waits take wall-clock deadlines (winpthreads ignores the condattr clock); short
  sleeps use a high-resolution waitable timer; host thread stacks come from the executable's stack reserve (logged
  once when below `host_stack_bytes`); suspend records the Win64 callee-saved set (xmm6-xmm15 too).
- **Trace record** (`TRACE_SVC=<path>`; `TRACE_SVC=1` is the old one log line per SVC): `include/nxglue_rt_trace.h`,
  version 1, or 2 when SDK records may follow (`nxrt_trace_sdk_records`, set by the recorder knob of step S2; a run
  without it still writes version 1, so older readers keep reading it). A header (title id, layout, guest bits, profile flags, start time), then records in the order they
  finish: SVC (thread id, number, pc, x0-x7 in and out, time) and IPC (session handle, SVC result, service name, the
  raw request and response bytes, at most 0x100 each). The IPC record of a SendSyncRequest comes before its SVC
  record. Version 2 adds the SDK record (`NXRT_TRACE_SDK` 3, `NxrtTraceSdk`): the row's name hash and sig, x0-x7,
  the low halves of v0-v7, the result, then the input and the output bytes. **Traces hold game addresses and message
  bytes: never commit one.**
- **`tools/trace_replay`** (`make tools`): reads versions 1 and 2; `dump` (SDK records too); mode F (SDK rows
  against their records) is step S2; **A** replays, single threaded on one guest thread of a library
  booted with the trace's layout, the deterministic classes (memory SVCs 0x01-0x06, 0x2C, 0x2D; handle life cycle
  0x08, 0x15, 0x16, 0x1F (as `sm:`), 0x45; GetInfo except id 11; every IPC message, answered by a replay provider
  with what the record holds) and compares the result registers and the response bytes; SVCs of host threads
  (thread 0) and everything else are skipped and counted. **B** compares two traces per guest thread, threads
  matched by order of first appearance: the SVC number sequence and the IPC (service, type / command) sequence,
  handles, addresses and times masked; it lists each thread's first difference. Exit 0 / 1 (differences) / 2.
  `t_trace`: a synthetic run reproduces in A, a seeded change is reported, two runs are equal in B, one more SVC
  is not; `t_trace_sdk_record`: a version-2 file round-trips an SDK record, A and B skip it.
- **bench_svc** (`tests/bench_svc.c`): ns per call of GetSystemTick, ArbitrateUnlock and SignalProcessWideKey with
  no waiter, WaitSynchronization timeout 0, SendSyncRequest to an empty service; the HLE call row needs a port.

## 12. Mods: the nxmod bridge (`bridge/nxmod.h`, NXMOD_API 1)

In `bridge/nxmod.c` (tests `bridge/tests/t_nxmod.c`). No heap: every table is static and
bounded by the header's limits. Ranges are checked and copied under the runtime's map lock (`nxrt__mem_copy`,
kernel/mem.c, bridge only), so an unmap cannot pull a range away mid-copy. The mod list itself is sys-host's (`syshost_mods.h`, sys-host
CONTRACTS 4.12); the plain rt archive stays module-free (layering rule 5): only the bridge links sys-host.
- **Binding** (`nxmod_init` after `nxrt_load`): the scan's mods are bound to the loaded modules and main's build id;
  a mod's `[[hook]]` outside the lifted hook set (the generated library's manifest hash differs) gets `NEEDS_REGEN`
  and its other parts still load. Built-in mods (`nxmod_register_builtin`, in-process code only) share the id
  namespace and the permission rules; the player can switch them off.
- **Guest memory** (`nxmod_mem_read` / `_write`): identity map (6); every range is checked against the runtime's
  region list (mapped, type, the permission SetMemoryPermission recorded) and copied; the calls never fault. Writes
  need the `mem_write` grant (tier `full`) and are refused on code regions always (`NXMOD_E_RANGE`).
- **Address expressions** (`nxmod_addr`, manifest `at` / `{u32 <expr>}`): `<module>+0x<hex>` (main, rtld,
  subsdk0..9, sdk; offset from the load base), then at most 4 `->+0x<hex>` steps (a guest pointer: 8 bytes on A64,
  4 on A32 / ILP32); absolute addresses refused; every step range-checked; any expression requires the mod's `build`
  to match (else the mod is `WRONG_BUILD` at the scan).
- **Watches** (`nxmod_mem_watch`, `[[watch]]`): polled once a frame in `nxmod_frame` against the last copy (no page
  protection, nothing on the guest's hot path); at most 64 watches and 64 KiB in all; a watch whose range unmaps is
  dropped with one log line. Watches run only with `NXGLUE_DEBUG_TEST=mod_mem_watch` on (OFF by default;
  `NxmodConfig.features` NXMOD_F_MEM_WATCH or sys-host's `syshost_mods_features`): off, `nxmod_mem_watch` answers
  `NXMOD_E_UNSUPPORTED`, a mod's `[[watch]]` / `[[hud]]` parts are skipped (one log line) and `nxmod_frame` returns at
  its first test, so the cost is one branch a frame. Data watches re-evaluate their expression each poll (a pointer
  chain not set up yet waits; the first look is the baseline). HUD lines go through the port binder's
  `NxmodHost.hud_text` (gfx-host `gfxhost_hud_text`, gfx-host CONTRACTS §1.34; layer 7 reserved for mods, hidden
  while the menu is open); toasts through the binder's `NxmodHost.toast`, which posts to the shared `HostNoticeSink`
  (host_notice.h v1, key `mod.<id>`, rate-limited per key); the bridge does not include gfx-host's header.
- **Errors**: `NXMOD_OK` 0 and the `NXMOD_E_*` set of the header; a mod failing at run time (a bad address, a watch
  out of range) is switched off for the session with one toast and one log line (`FAILED`); nothing a mod does
  aborts the game.
- **Hooks**: `nxmod_hook` answers `NXMOD_E_UNSUPPORTED` (no hook slot table yet; the closed data action set is
  docs/MODDING.md s5).
- **Reserved** names: `nxmod_texture_*`, `nxmod_shader_*`.

### 12.1 The library's mods list (`nxglue_rt_bridge.h`, bridge/mods.c)

The bridge makes sys-host's data mods list (`syshost_mods_scan`, sys-host CONTRACTS 4.12) for the port, so no port
calls `syshost_mods_*` or builds the Mods page.
- **Opt-in**: `nxrt_bridge_mods_init(&NxrtModsConfig)` (typed values: `settings_prefix`, NULL = the hos bridge's;
  `state_dir`, the folder of mods-state.ini, the player's settings file's folder, NULL = the data root). Without it
  every call answers NULL / 0 and nothing touches the disk; this is no default change for ports that do not opt in.
  After the list is made the call answers `NXRT_E_STATE`.
- **Scan** (once, on the first `nxrt_bridge_mods` / `_dir` / `_layers` / `_page` after the opt-in, under one mutex):
  folder `<data root>/` `NXRT_MODS_DIR`, the profile's title id, main's build id (`nxrt_build`, else module "main"),
  `NXMOD_API`, tier `SYSHOST_MODS_PROFILE`; the `[mods]` summary line and one line per mod not OK / OFF on stderr. A
  failed scan logs once and is not retried; the list lives for the process.
- **Mods page**: `nxrt_bridge_mods_page()` = `syshost_mods_settings(list, folder)`, built once; the library default
  window (core/port CONTRACTS 2.1, the window) adds it to the menu; a port with its own menu adds the same list.
- Tests: `bridge/tests/t_bridge_mods.c` (fake scan: opt-in, facts, defaults, page once, failed scan).
- The core/port default settings opt every port in (shape entry-defaults d, core/port CONTRACTS 2.1 `settings`).

### 12.2 The movie binder's player input (`nxglue_rt_bridge.h` `NxrtMovieInput`, bridge/movie_input.c), shape entry-defaults e

One registration so `binders/nxglue_rt_movie.h` (layer rt-binders) gets the player's input without calling core/port.
- `nxrt_bridge_movie_input_set(&NxrtMovieInput)`: `buttons` (held now, guest HID bits: 0 A, 1 B, 10 Plus), `press_plus`
  (the skip's Plus press for the game), `movie_audio` (0 off), each with `ctx`; size-gated (a shorter struct reads its
  tail as NULL; size < 4 = `NXRT_E_ARG`); the values are copied; a later call replaces them, NULL clears. Set on the
  main thread before the game's first movie; `nxrt_bridge_movie_input()` (NULL until set) is read from any thread.
- The binder sets `SyshostMovieHost.buttons` / `.press_plus` / `.movie_audio` always and answers each from the port's
  `NXRT_MOVIE_BUTTONS()` / `NXRT_MOVIE_PRESS_PLUS()` / `NXRT_MOVIE_AUDIO()` when defined (overrides), else from the
  registration read at each call; nothing registered = no buttons (no skip), no press, movie audio on.
- The core/port default window registers player 1 of its input-host instance, `inputhost_inject(Plus, 10 frames)` and
  sys-host's `[audio] movie_audio` row (core/port CONTRACTS 2.1, the window).
- Tests: `binders/tests/t_movie.c` (`make binders-movie`: the registration, then the port macros over it).

## 13. Built-in cheats (`nxglue_cheats.h`)

Owner 11-22 (menu-shared-pages (c)). Our own hand-written cheats and difficulty-style rows, per game, from a table in
the port repo (format: top-level CONTRACTS section 5, "Cheats table"). Off unless the port ships a table.
- **Load.** `nxrt_cheats_load(path, port)` (or `nxrt_cheats_parse(text, len, port, name)` for a table the port holds
  in memory) once at start, before the settings aggregator reads the list and before the first tick; it is not
  thread-safe against the list or the tick, and neither is `nxrt_cheats_unload`. Results: `NXRT_CHEATS_OK`;
  `NXRT_CHEATS_NONE` (path NULL, empty or `none`, the file does not exist, or a table with no rows: no list, no log
  line for an absent file); `<0` a bad table, a size over 64 KiB, more than 64 rows or 8 build lines, a read error,
  or a port struct too short: one log line names the file, line and column, and nothing is loaded (no half table).
  The profile key the port reads the path from is `[rt] cheats` (default `<data>/cheats.tsv`; `none` = off).
  **The same text again** (the port entry parses at settings init, before the main is loaded,
  and again at kernel ready): when a table is loaded and the text is byte-identical (and the new port has no callback
  the loaded one lacked), the rows, the list pointer, the item pointers and the stored values stay; the new port struct
  (build ID, main base, ctx, callbacks) is taken, the gate is evaluated again and the list's generation moves. Any
  other text replaces the table (a fresh parse: defaults). `nxrt_cheats_unload` then a parse is always fresh.
- **The list.** `nxrt_cheats_list()`: one `SetdescList` (settings_desc.h v1), owner `port`, section `cheats` (or the
  table's `#section` name), one
  item per row in table order (`id` = the row's handle = its index, `key` = the row id, `page` = the table's page,
  audience player, no env name). toggle = BOOL, enum = ENUM (choice text forms: the label in lower case, every other
  character `_`), range = INT (step 1), action = ACTION (NO_PERSIST). `persist no` rows are NO_PERSIST. The port's
  aggregator persists, reads the ini and hands the list to the menu like any other list; `nxrt_cheats_note()` is the
  footer text for the page ("" or `Cheats need game build <first 16 hex digits of the table's first build>`); while
  the gate is shut each address row's `player_help` (the menu's description panel) is that note, else NULL.
- **Values.** `nxrt_cheat_get(handle)` is the value in effect: the stored value, or 0 for an address row while the
  gate is shut or an unknown handle. Relaxed atomic loads: any thread, one load at a hook site
  (`nxrt_cheat_handle(id)` once, then the handle). `set` stores, range-checked (`SETDESC_E_RANGE`); a `call` row
  calls the port's `apply(ctx, id, v)` on every successful set, the ini load included; an action calls
  `apply(ctx, id, 1)` and stores nothing.
- **The build-ID gate.** A table names the builds it was made for (`#build_id` lines, at least 8 bytes each). The
  gate is open when one of them equals the running main module's ID over the shorter of the two lengths (at least 8
  bytes; `NxrtModule.build_id` is 8). Address rows are `write` rows and `hook` rows marked `addr` (a fixed hook site).
  With the gate shut they show locked (`available 1, locked 1`), a menu set is `SETDESC_E_LOCKED`, an ini or
  environment value is kept but not in effect, and they are never written; one log line says how many rows are off.
  `call` rows and plain `hook` rows keep working. A table with no build line has its address rows always shut.
- **Writes.** `nxrt_cheats_tick()` once per game frame on the game thread (the port's frame hook). It returns after
  one load when no write row is on or the gate is shut; else it returns when `in_play` (if given) is not 1, and
  otherwise writes every write row that is on: `<base> + off`, little-endian, the row's width; `<base>` is
  `main_base` (`module.main`) or the port's `anchor(name)` (0: that row is skipped this frame); the value is the
  literal or the port's `value(name)` (f32: the literal as written, a `value` converted to float). The library does
  not check the address: anchors and offsets are the port's (build-ID gated) knowledge.
  **Off values**: a write row with an off value (`...:<on>:<off>`) that is set from on to off (any origin) has its
  off value written once, at the first tick after that with the gate open, `in_play` 1 and its base non-0 (it stays due
  until then; set on again before that tick: no off write). A row without one is left as the game has it.
  A row switched off and on between two ticks writes only its on value.
- **No names.** The library holds no game, port or address data; rows, anchors and values are the port's.
- **Row lock**: `nxrt_cheat_lock(handle, note)` locks one row for this table load: the menu shows
  it locked with `note` (static; NULL: a generic note) as its description panel text, `nxrt_cheat_get` answers 0, a write
  row stops writing; the stored (ini) value is kept. A parse of the same text keeps the lock; other text drops it. For a
  library driver that reads a row and finds no site in the running build (core/port 6.7). Tested: `t_cheats` `t_lock`.

- Tests: `tests/t_cheats.c` (format, list, writes under in_play, the gate, the errors, the file load, `#section`,
  off values, the same text again).

### 13.1 Write rows: several targets, `expect` (ports-as-data M2a)
A `write:` apply column holds up to `NXRT_CHEATS_MAX_TARGETS` (4) targets split by `;`, each
`<module.main|anchor.NAME>+OFF:<type>:<on>[:<off>[:expect]]`; every target or none has an off value. `expect` (needs a
literal off value): before the row's first write each such target must read its off value (f32: within 1e-5 relative),
else the row is locked for this table load ("Not available: this game build's data differs", one log line). Tested:
`t_hookrows` (t_values).

### 13.2 Preset rows (play-tables 12-15)
An enum row whose `apply` is `preset:<choice>=<row>:<value>+<row>:<value>|<choice>=...` (e.g. a difficulty preset):
setting it from the menu, the environment or the port (not the ini load or the default: the targets keep their own
saved values) sets each target row of that choice through the same set path (range and lock checks; a locked target
stays as it is). Targets are toggle / enum / range rows of the same table, anywhere in it, not the row itself, not
another preset, not an action; each value must be a choice of an enum target or inside a range target's bounds; a
choice not listed sets nothing (e.g. `Custom`). At most 128 targets per table. A bad preset refuses the table (one line
naming the row). Tested: `t_cheats` t_preset.

## 16. Hook rows as data (`nxglue_hookrows.h`; ports-as-data S1)
A port's `runtime/hooks.tsv` (core/port CONTRACTS 6.9): tab-separated rows `build site expect kind arg name`; `#` lines
are comments. build: 16+ hex digits of the main's build id, or `*`. site: a guest symbol, or `[module+]0x<off>` (main
by default). expect: `-` or up to 4 hex words, comma-separated (the site's first instructions). Kinds:
- `catchup_tick` (arg `-`): the catch-up driver's tick (the binder's `nxrt_catchup_install`); one row per build.
- `skip_if <values row id>`: the site returns at once while the row is on (`nxrt_cheat_get`).
- `write_while <keys>`: before the site's body, while `when=` holds (`drs_off`: gfx-host `gfxhost_game_drs_off`; or a
  values row id), walk `from=x<n>` (default x0) through `chain=` (u64 loads at each offset), skip unless `test=` bits
  are set, then write `field=<type>@<off>` = `set=` on the one object or on each of `count=` entries (`array=@<off>`,
  `stride=`, at most `max=`), only where the field reads strictly inside `range=` when given.
At most `NXRT_HOOKROWS_MAX_ROWS` (32) rows and 16 KiB; a bad row refuses the table (one line naming line and column).
The rows resolve once at install into a trampoline context (one of the binder's 64); nothing is parsed at call time.
Each skip_if / write_while row is its own hook table (a failing row leaves the others in), put in once per process.
- `ortho_widen <keys>` (ports-as-data S3): before the site (a game's orthographic projection update) runs, walk
  `from=x<n>` / `chain=` as above to the projection; `tb=@<off>` is its {top, bottom} and `lr=@<off>` its {left, right}
  (f32 pairs). A 16:9 one (width / height within 1.76..1.80) gets left / right widened about their centre to the
  window's shape (core/port CONTRACTS 6.10 `nxglue_wide_aspect`) when that is wider by more than 0.01 and below 4.1;
  the bounds stay written (the game reads them again). `caller=0x<main off>` (optional) names the return address of the
  game's main camera's call: the player knob `<P>_WIDE_ORTHO` = `caller` widens only that call, `off` puts no hook in,
  anything else (default) widens every 16:9 one. Up to 8 `[wide] <name>: ...` lines per process.
Tested: `t_hookrows` (parse, refusals, build gate, the write walk, skip_if's values row, ortho_widen).

- `scale_arg <values row id> arg=<x0..x7|w0..w7> [min=<n>] [max=<n>]` (play-tables 12-15; CONTRACTS 16.2): before the
  site's body the argument register is scaled by the values row's value as a percent (`nxrt_hookrow_scale`).

### 16.1 The game render size kinds (ports-as-data S2, owner 12-13 plan)
Three more kinds hand the game's own render size to gfx-host's Resolution pick (`gfxhost_game_size_pick`, gfx-host
CONTRACTS §1.29) and write the picked size back. core/rt does not link gfx-host: core/port binds the pick and its
generation (`nxrt_game_size_bind`, kernel ready, before `NxgluePortLink.hooks_install`); unbound, or with no ladder, the
game's own size stays. A site of `-` (expect `-`) is the **patch form**: no hook site; the port's `game_patches.tsv` C rows
call the library (`nxrt_game_size_*`, exported from the app, the running build's first row of the kind).
- `field_writer w=<int type>@<off> h=<int type>@<off> [unit=<n>]`: the game writes its scene size (in `unit` pixels) to
  two fields. Hook form (`from=x<n> chain=<off>,..` as write_while, the registers read before the body): after the
  site's body the fields are read (a value of 0 or over 16384 px: not a size, left alone), picked and written back;
  when they still hold the last output (the body wrote nothing), the last request is picked again. Patch form:
  `nxrt_game_size_field(obj, &w, &h)` picks the request in place and remembers `obj`; `live`: the game tick (core/port
  6.5's gate, every 30 presented frames) re-picks the last request when the pick's generation moved and writes the fields
  of `obj`. All field_writer rows of a port share one request / output (one scene size). One log line per change:
  `[config] game size: <name> WxH -> wxh`.
- `scale_at_patch base=<W>x<H> [min=<f>] [floor=<f>]` (site `-`): the fraction f = picked height / base height, clamped
  to [min (default 0.25), 1], computed once per boot (restart-class games). `nxrt_game_size_scale(v)` = round(v x f), at
  least 1 (f >= 1 or v <= 0 as int32: v); `nxrt_game_size_cap_f32(bits)` = min(the float, f) (NaN capped); 
  `nxrt_game_size_floor_f32()` = min(f, floor) as float bits.
- `level_table base=<W>x<H> axis=<w|h> size=<a>-<b> entries=<n> holds=<size|level> ...` (site = the table in the game's
  data, expect = its first words): at install (every boot) the `entries` int32 are checked (holds=size: entry i =
  a - b x i; holds=level: `was=` values), then, while the pick on `axis` is below the base: P = the first level at or
  below the pick (at most `max=`); holds=size entries `write=<i>..<j>` below P take size(P); holds=level entries take
  min(was + P, max). A mismatch or a table outside its module: one line, the game's own sizes.
Hot path: field_writer's hook form runs on the game's size writer (per frame in some games): the registers copied, one
chain walk and one pick call, as the port C it replaced. Tested: `t_hookrows` t_size (a fake pick: refusals, the hook
form's chain and request memory, the patch form + live window, the fraction helpers, both table shapes).

### 16.2 Multiplier rows (`scale_arg`; play-tables 12-15)
For damage / gain multipliers with no port C: the values row is usually an enum of percents (`50=Half,100=Normal,
200=Double`). Value <= 0 or 100: the register is left as it is (one load per call: the hot-path cost). Else
v x pct / 100, rounded to nearest; `min=` / `max=` clamp only a result that moved past them, never past the game's own
value (min=1 keeps a hit a hit); a `w` register is the low 32 bits as int32, saturated and written back zero-extended
(the CPU's own 32-bit write). A32: `x0..x3` / `w0..w3` are r0-r3. A site is needed (no patch form). Integer arguments
only; a float argument or a field is a later kind. Tested: `t_hookrows` t_scale.

## 17. The al:: engine helpers (`binders/nxglue_rt_al.h`; ports-as-data S5)
A header-only binder for games on the EPD `al` engine lineage, included after `nxglue_rt_hooks.h` in the port's link
(empty in the game code library unit, `GAMELIB_ABI`; layer rt-hooks). A64 only: on an A32 guest every helper answers
0 / false. Guest memory through `nxrt_guest_peek` (never faults); guest calls through `nxrt_guest_call`.
- `nxrt_al_ready`, `nxrt_al_is_nerve(c, user, nerve)`, `nxrt_al_set_nerve(c, user, nerve)`,
  `nxrt_al_is_active_demo(c, scene)`: the game's own `al::isNerve`, `al::setNerve` and `isActiveDemo` (`al::`, else the
  `rs::` wrapper), found once by the engine's symbol names (one `[al]` line names any that are missing; then false).
- `nxrt_al_scene_playing(c, scene, play_nerve)`: the arrival probe of these games: the play nerve and no active demo.
- `nxrt_al_nerve_ref(fn, nth, max_insns)`: the nth nerve object the function loads into x1 (`adrp x1; add x1, x1, #imm`,
  = `nxrt_guest_adrp_ref(fn, 1, ...)`); `nxrt_al_nerve_after_call(fn, callee, max_insns)`: the first one after the
  function's `bl callee`.
- `nxrt_al_nerve_execute_of(exe)`: a state's nerve execute thunk (`ldr x0, [x1]; b exe`) within 256 KiB of its exe
  function; `nxrt_al_nerve_site(row, exe_sym, build_tag)`: an optional hook row (by main offset) on it (the thunk is
  reached only through the nerve's vtable, so a dispatch-table hook sees every call); false with one `[al]` line.
Tested: `binders-hooks` (`t_hooks` t_al: the thunk search, the nerve after a call, missing engine functions),
`binders-check` (compile, A64 and A32).

## 14. The run-ident line without the kernel (`nxglue_ident.h`)

A header and two calls.

- **What.** The `[run-ident] v1` line (the executable's and each mapped
  non-system library's resolved path and GNU build id, the libraries' "nxglue" ELF notes, the port commit of the FDO
  package note, the title id and game code library id) for a port that has no core/rt kernel (an outside renderer's
  port, e.g. another console's front end): `nxrt_ident_line(title_id, gamelib_id, log, ctx)` writes it once per
  process to `log(ctx, line)` (NULL: stderr); `nxrt_ident_format(buf, cap, title_id, gamelib_id)` formats it into a
  buffer every call (cut short to cap, still ending in `\n`). `gamelib_id` NULL or empty is `-`.
- **One line per process.** The kernel's own line at its first boot goes through the same call (`src/ident.c`, the
  kernel's title id, game code id and host log), so a process writes one line whichever side calls first; a later
  call returns 0 and writes nothing.
- **Linking.** The line lives in `src/ident_line.c` (system headers, pthread and `nxglue_rt.h`'s version string only;
  no kernel symbol): a port links `libnxglue_rt.a` and pulls in that one object. The line's text is unchanged
  (`scripts/run-ident-check.sh` reads both forms alike).
- **Windows** (plan W3): the same line from the loaded PE images: `exe=` the executable's path (UTF-8), `exe_bid=` and
  each `lib=...#` the 16 signature bytes of the image's CodeView record (the link's `--build-id`; file order, hex),
  the "nxglue" / FDO notes from the images' `.note.*` sections; modules under the Windows folder are left out.
- Tests: `tests/t_ident.c` (the kernel's line, once; then the standalone call writes nothing and the format names the
  given ids); `tests/t_ident_alone.c` linked with `ident_line.o` alone (proves no kernel symbol: the ids, a library
  note, `port=-` without an FDO note, the exe path, the cut-short line, once per process; on Windows also the
  32-digit `exe_bid`).

## 15. The neutral kernel: a second personality (NXGLUE_RT_ABI 8; proposal core-rt/20261210-rt-kernel-neutral)

What a kernel personality other than NX (another console's SVC set, in its own library: sys-host) builds on, so it has
no thread, wait or handle code of its own. Additive: the NX SVC table and every NX path behave as before; nothing here
runs unless a library calls it. Guest results are the `NXRT_R_*` codes; the personality maps them to its own. Test:
`tests/t_kobj.c` (a fake personality with an event, a semaphore and a mutex kind, run through `nxrt_svc` on fake-CPU
guest threads). All NX suites run unchanged.

- **Object kinds** (`NxrtKobjKind`, `nxrt_kobj_*`). `nxrt_kobj_kind_register` (copied; ids from 1; at most
  `NXRT_KOBJ_MAX_KINDS` 16 per process; kept across reboots, forgotten by `nxrt_shutdown`). `nxrt_kobj_create(kind,
  bytes, &handle)`: a zeroed 16-aligned payload behind a kernel object header, with one handle. The object lives in the
  one handle table (section 5 numbering) and is reference-counted like every object: handles (`nxrt_kobj_handle_new`
  adds one), `nxrt_kobj_get` / `nxrt_kobj_put`. CloseHandle (NX 0x16), `nxrt_handle_close` and a reboot close its
  handles. **`destroy` runs once, at the last reference, under the kernel lock** (`t_kind_lifetime`: two handles and a
  get; a reboot). Hooks (`ready`, `acquire`, `destroy`, and `nxrt_kobj_update`'s fn) run under the kernel lock and must
  not call the library.
- **Signal state.** Each object has the kernel's signaled flag. `nxrt_kobj_update(obj, fn, arg)` runs fn under the
  kernel lock and stores its result as the flag; true wakes every waiter (as an NX signal does). `nxrt_kobj_signal` /
  `nxrt_kobj_clear`. `ready(obj, t)` (NULL: the flag) says whether t may take it now (a mutex its owner takes again,
  `t_mutex_kind`). `acquire(obj, t)` is called when a wait of t is satisfied by the object and returns the new flag
  (auto-reset event: false; semaphore: count left > 0); NULL leaves the flag (manual reset, as NX events).
- **Wait-N** (`nxrt_wait_handles(handles, count, flags, timeout_ns, &index)`; the same loop as WaitSynchronization,
  waitsync.c). Any handle: library kinds, threads, NX events, sessions. Wait-any: the lowest ready index, acquired.
  `NXRT_WAIT_ALL`: OK only when every object is ready at the same time; all are acquired in that one step under the
  kernel lock, `*index` = -1; a wait-all that times out takes nothing (`t_wait_all_order`, `t_wait_all_reverse`).
  Timeouts, cancel (CancelSynchronization, a stop) and the zero-timeout poll back-off are section 5's rules. A bad
  handle: `INVALID_HANDLE`, `*index` = its position. Not a guest thread: `INVALID_STATE`. count 0: wait-all OK at once,
  wait-any waits out the timeout (`t_wait_errors`, `t_wait_cancel`). Called from an SVC handler, the core gate is taken
  back by `nxrt_svc` on the way out; elsewhere the caller calls `nxrt_gate_reenter`.
- **Guest threads from a start context** (`NxrtThreadSpec`: entry, stack_top, args[0..5), prio, core). The CPU's
  `ctx_init` gets the spec's arguments; TLS from the layout's TLS region (one 0x200 slot each). Created with one handle;
  `nxrt_guest_thread_start` (a second start: `INVALID_STATE`); `nxrt_guest_thread_exit` (noreturn) or the entry's return
  ends it and signals its object. core: 0..gate_cores-1 pinned to that gate, -2 core 0, -1 no gate (section 5).
  `nxrt_guest_thread_info` (id, TLS, prio, core, started, finished), `nxrt_guest_thread_set_prio`, `nxrt_guest_sleep`
  (SleepThread's rules). Lifetime as CreateThread's (`t_thread_from_context`). NX StartThread (0x09) and SleepThread
  (0x0B) run the same code.
- **The personality** (`NxrtPersonality`, `nxrt_personality_set`; core/port `NxgluePort.kernel`, core/port 6.8). Set
  once, after `nxrt_init` and before the first guest thread (else `E_STATE`); copied; the SVC table is kept. With it,
  `nxrt_svc` keeps its entry and exit duties (stop point, preemption, SVC count, trace record, core gate) and the port's
  `svc_overrides` still come first; the number then goes to `fns[imm]` (a NULL entry or imm >= nfns: `unknown`; NULL:
  fatal) instead of the NX table (`t_personality_table`). NX path cost: one predictable flag test per SVC. Not set: the
  NX table, as before (`t_personality_after_thread`).
- **Gate values per personality.** `gate_cores` (1..8; 1 = one gate, the appcore only) and `gate_give_up_ms` (0: the
  profile's `NxrtGame` values) replace the profile's for the process. `nxrt_gate_info` reports the values in force
  and whether gates are on (`t_one_gate`: one gate, two pinned threads never run guest code at once, no give-up).
