# guestlifter.profile for flan (Petrified Jelly: Luigi's Mansion 3 1.4.0, 0100DCA0064A6000; guest-lifter CONTRACTS section 3). glgen
# reads it; no Python. subsdk0 is a second copy of nnSdk ("nnSdkEn"): main's SDK imports bind to it (rtld order main,
# subsdk0, sdk), so it is lifted and hooked like sdk. sdk is its module_alias (byte for byte except 22 rodata bytes; make
# gen checks it): mapped as data, not lifted, its init skipped. subsdk1 (nn::movie / NvMM) is not lifted: sys-host movie HLE.
prefix      = FLAN
modules     = main@0x7000000000 subsdk0@0x7003000000 sdk@0x7004000000
exefs       = extracted/exefs
hle         = runtime/hle_symbols.txt
hle_modules = main subsdk0 sdk
patches     = tools/game_patches.tsv
regs        = lazy
vlocal      = auto
simd        = auto
gencold     = 3000
adr_table   = on
jt_window   = 48
mod0_seeds  = skip
preempt     = entry
module_alias = sdk=subsdk0
