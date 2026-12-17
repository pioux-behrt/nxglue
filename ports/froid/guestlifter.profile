# guestlifter.profile for banana (froid, Banana Split): 0100C1F0051B6000 1.0.2, main build f48bd40d89b529c1 (guest-lifter
# CONTRACTS section 3). glgen reads it; no Python. Values as the old port (library defaults except the ones below).
prefix      = BANANA
modules     = sdk@0x7008000000 main@0x7000000000 subsdk0@0x7007000000
exefs       = extracted/exefs
hle         = runtime/hle_symbols.txt
hle_modules = sdk main
hle_keep    = runtime/hle_keep.txt
patches     = none
regs        = lazy
vlocal      = auto
simd        = auto
gencold     = 3000
adr_table   = on
jt_window   = 48
mod0_seeds  = skip
preempt     = entry
# Retail names: guest_syms = on (the default), extracted at gen time from the user's NSO; no name table is committed.
