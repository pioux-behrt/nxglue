# guestlifter.profile for grelot (Attacher le grelot / Fur Ball): Super Mario 3D World + Bowser's Fury 1.2.0, build
# 891687f016a18f17 (guest-lifter CONTRACTS section 3). glgen reads it; no Python. No guest symbol names (the 1.2.0 main
# has no symbol table). adr_table, jt_window, adr_window, mod0_seeds: library defaults (adr_table = off split musl
# vfprintf at its table base, 11-21).
prefix      = FURBALL
modules     = sdk@0x7004000000 main@0x7000000000 subsdk0@0x7003000000
exefs       = extracted/exefs
hle         = runtime/hle_symbols.txt
hle_modules = sdk main
patches     = tools/game_patches.tsv
regs        = lazy
vlocal      = auto
simd        = auto
gencold     = 3000
preempt     = entry
guest_syms  = off
