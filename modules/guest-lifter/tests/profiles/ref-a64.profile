# Reference a64 profile (tests): the first port's values at v0.2.1, its LH0 proof profile (an old tree, byte for byte).
prefix      = REFA64
modules     = sdk@0x7004000000 main@0x7000000000 subsdk0@0x7003000000
exefs       = extracted/exefs
hle         = runtime/hle/hle_symbols.txt
hle_modules = sdk main
patches     = tools/game_patches.py
regs        = lazy
vlocal      = auto
simd        = auto
gencold     = 3000
# v0.2.1 behaviour (the LH1 proof); a port takes the union features at its cut-over (LH2)
adr_table   = off
jt_window   = 16
adr_window  = 12
mod0_seeds  = keep
