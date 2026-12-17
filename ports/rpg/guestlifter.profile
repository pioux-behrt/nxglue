# guestlifter.profile for rpg (Itsa RPG, Super Mario RPG 1.0.1, build 97f9664cfb272154, Unity IL2CPP; guest-lifter CONTRACTS section 3). glgen reads it; no Python.
# owner 11-30 glgen defaults: library-main glgen via the SDK, --cuts stable (glgen default), fp_exact relaxed, REGS=lazy.
# main ends at 0x7004dba000 (text+ro+data+bss), so sdk sits at 0x7008000000. subsdk0 (nn::movie) is not lifted: sys-host movie. rtld is not loaded.
prefix      = RPG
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
