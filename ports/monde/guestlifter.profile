# guestlifter.profile for monde (Wanderlust, Breath of the Wild 1.9.0, build cd57b23fa4bbad65, nnSdk 20.5.22; guest-lifter CONTRACTS section 3). glgen reads it; no Python.
# owner 11-30 glgen defaults: library-main glgen via the SDK, --cuts stable (glgen default), fp_exact relaxed, REGS=lazy.
# main image 0x1db21d8 + bss 0.9 MB fits below the sdk at 0x7004000000. subsdk0 (nn::movie, multimedia.nss) is not lifted: sys-host movie.
prefix      = MONDE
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
