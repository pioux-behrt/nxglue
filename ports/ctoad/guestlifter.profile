# guestlifter.profile for ctoad (Valiant Fungus): Captain Toad: Treasure Tracker 1.4.0, build 8f75c9b8b7ff69d9
# (guest-lifter CONTRACTS section 3). glgen reads it; no Python. The old port's lifter choices, unchanged
# (v021-int 267d7b0 behaviour pinned). Retail names: guest_syms default (on), extracted at gen time from the NSO; no
# name table is committed. No instruction patches in this game.
prefix      = SHROOM
modules     = sdk@0x7004000000 main@0x7000000000 subsdk0@0x7003000000
exefs       = extracted/exefs
hle         = runtime/hle_symbols.txt
hle_modules = sdk main
patches     = none
regs        = lazy
vlocal      = auto
simd        = auto
gencold     = 3000
adr_table   = off
jt_window   = 16
mod0_seeds  = keep
preempt     = entry
