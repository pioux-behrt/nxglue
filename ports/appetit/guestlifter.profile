# guestlifter.profile for appetit (Big Appetite, Kirby and the Forgotten Land base v0, build d9ba7db72ffafecd, SDK 11.4.0; guest-lifter CONTRACTS section 3). glgen reads it; no Python.
# owner 11-30 glgen defaults: library-main glgen via the SDK, --cuts stable (glgen default), fp_exact relaxed, REGS=lazy. subsdk0 (nn::movie 11.4.0) is not lifted (HLE).
prefix      = APPETIT
modules     = sdk@0x7004000000 main@0x7000000000
exefs       = extracted/exefs
hle         = runtime/hle_symbols.txt
hle_modules = sdk main
patches     = tools/game_patches.tsv
regs        = lazy
vlocal      = auto
simd        = auto
gencold     = 3000
preempt     = entry
fp_exact    = relaxed
adr_table   = on
