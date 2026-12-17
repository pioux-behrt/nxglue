# guestlifter.profile for estoc (Cut and Thrust, Skyward Sword HD 1.0.0, build d824d4b1bbd45d03; guest-lifter CONTRACTS section 3). glgen reads it; no Python.
# owner 11-30 glgen defaults: library-main glgen via the SDK, --cuts stable (glgen default), fp_exact relaxed, REGS=lazy. subsdk0 (glslc) and subsdk1 (nn::movie) are not lifted at M1.
prefix      = ESTOC
modules     = sdk@0x7040000000 main@0x7000000000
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
