# Symptoms: bring-up crashes of a guest-lifter port

Search this page for the log line. Each entry gives what it means, where to look, and the usual fix. Entries are added
when a failure is understood, not when it is first seen. Start every crash with

    python3 tools/crash_report.py <run.log> --profile <port>/guestlifter.profile [--so <port>_game.so] [--gen <gen dir>]

(python with capstone + lz4, the same as gen.py). It names the faulting lifted function (module + offset, the C
definition), the guest loads/stores that match the fault address, the last host call, and the guest call chain by
lifted function. The runtime's own chain names each address by the nearest export, which in a stripped module is
often an unrelated symbol far away (`std::complex operator/ +0x85320c`): read the tool's `in f_<addr>+off` instead.

The crash header (src/dispatch.c): `*** <signal> accessing <addr>`, `host pc <p> (f_<guest fn>+<host bytes>)`, the
host backtrace, `guest: sp= lr= pc=` (+ `last host call: <HLE name>` when pc is an HLE slot), x0-x30, `guest call
chain:`. `host pc ... f_X+0x1ee` is an offset in host machine code, not a guest offset. The x registers are the
values stored at the last guest call or dispatch, not the faulting function's live locals (regs = lazy keeps those in
C locals).

## Crashes in lifted code

### `*** signal 11 accessing 0x0` .. `0xffff` (a small address)

**Means:** a null object plus a field offset (`accessing 0x38` = field 0x38 of a null pointer).
**Look at:** crash_report's "guest loads/stores ... that match the fault address" (for 0x38 the `[xN, #0x38]`
accesses in the function); the last host call (an HLE function that returned 0 or a null out-pointer); the lines just
before the crash (an init that has not run yet: a constructor racing a worker thread).
**Seen:** one port's streamed file `StaticInit` on the ROM worker before the constructor filled its chunk table
(`RequestFillUnusedChunk`, accessing 0); another `accessing 0x38`: a glyph lookup returned null for a
char the shared font did not cover (the `ldrb w8, [x0, #0x38]` after the call); a third `accessing 0x178` in
`SetZeroToAllThreadsTlsSafe` at sdk init (TLS slots not set up).
**Fix:** make the host side return what the game expects (HLE result, out-pointer, init order) rather than patching
the game code.

### `*** signal 11 accessing <addr near guest sp>`

**Means:** a guest stack overflow or a thread created with a stack the host allocated too small.
**Look at:** `[kernel] CreateThread ... stack=` for that thread, the fault address against `guest: sp=`.
**Fix:** the stack size the game asked for, or the host stack the kernel library maps.

### `*** signal 11 accessing <addr in a module's text/rodata>` (a write)

**Means:** the game writes to memory the loader mapped read-only, or uses a pointer to code as data.
**Look at:** crash_report's hints (`xN points into <module>+off`); the loader's relocation counts (`[loader] ...
relocations`). A missing relocation kind (RELR, GNU_HASH symbol counts) leaves in-place words unrelocated.

### `FATAL: no function at <pc> (lr=...)`

**Means:** the dispatcher was asked for a guest address with no lifted function: a branch target the generator did
not see as a function start.
**Look at:** crash_report prints `<pc> = <module>+off in f_X+off`. Inside another function: a computed tail call or a
jump-table target; in no function: missing EH data (check `analyze.py` on the module: `functions: N by source`), a
callback only reached through data the loader did not relocate, or code generated at run time.
**Fix:** discovery in guestlifter (analyze.py / gen.py boundaries) for a general cause; a port-side seed only when
it is truly game-specific.

### `FATAL: undefined instruction / trap at <pc>`

**Means:** the lifter emitted `rt_udf` for this instruction (`/* <reason> */` in the generated C), or the guest code
really contains a `udf`.
**Look at:** the generated C at that address (crash_report: `generated C:`), gen's `unsupported` count. A trap inside
module header words (`ldst multiple` at +0x14) is data lifted as code (the MOD0 header seeds; profile
`mod0_seeds = skip`).

### `FATAL: brk #<n> at <pc>`

**Means:** the game's own abort or assert (nn::diag / the engine's assert).
**Look at:** the guest call chain: the caller of the abort function decides; usually a host result the game did not
accept (a Result code, a size, a missing file). The last host call names the HLE function when the pc is a slot.

## Crashes outside lifted code

### `host pc` not in an `f_` function, `last host call: <name>`

**Means:** the crash is in the runtime or a host library, inside or just after the named HLE call.
**Look at:** crash_report's host frames from the fault on; the HLE implementation of `<name>` in the port or library.

### `SIGBUS` right after installing a build

**Means:** the binary or game library was overwritten in place (`cp -f`) while it ran.
**Fix:** install by rename or into a new directory.

### A 5 GB log of repeated crash headers

**Means:** an abort inside the crash handler re-entered it. Fixed in dispatch.c (`signal(SIGABRT, SIG_DFL)` before
`abort()`); a port with its own handler needs the same.

## Generator (gen.py) failures

### `ValueError: unsupported encoding 0x..` from analyze.py

**Means:** the module's `.eh_frame_hdr` uses an encoding the old reader did not decode, or MOD0 points at something
that is not an EH header. Since prop/main/ehframe-robust analyze.py decodes every DW_EH_PE form, walks `.eh_frame`
when the header is missing, and warns (`analyze: ... skipped N record(s)`) instead of raising. An A32 module's MOD0
EH range holds `.ARM.exidx` pairs: the A64 reader warns and finds 0 there; arch = a32 does not use it.

### `sdk: --guest-syms: 0 of N functions named`

**Means:** the module has no DT_HASH (SDK 20: DT_GNU_HASH only); the symbol count read 0. nso.py reads the
DT_GNU_HASH count (a port's relr-gnuhash proposal, 11-17).

## A32 ports

The A32 header prints r0-r15. crash_report parses the registers, the last host call and the chain, but its module
offsets and guest disassembly use the A64 loader: treat them as rough.
