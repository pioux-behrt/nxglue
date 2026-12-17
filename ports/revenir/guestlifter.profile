# guestlifter.profile for revenir (Comeback, Donkey Kong Country Returns HD 1.0.0, build 8ac516e8a5d2564b, SDK 18.3, Unity 6 IL2CPP; guest-lifter CONTRACTS section 3). glgen reads it; no Python.
# owner 11-30 glgen defaults: library-main glgen via the SDK, --cuts stable (glgen default), fp_exact relaxed, REGS=lazy.
# main ends at 0x70057fd000 (text+ro+data+bss 0x57fd000), so sdk sits at 0x7008000000. subsdk0 (nn::movie) is not lifted: sys-host movie. rtld is not loaded.
prefix      = REVENIR
modules     = sdk@0x7008000000 main@0x7000000000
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
