# guestlifter.profile: this port's values for the library's mk/guestlifter.mk (guest-lifter CONTRACTS.md section 3).
# bateau (Mener en bateau / Dreamboat): Kirby's Return to Dream Land Deluxe 1.0.0 (01006B601380E000). glgen (C++).
# subsdk0 (movie / NVDEC middleware) is not lifted: its imports from main go to the library movie HLE.
prefix      = BATEAU
modules     = sdk@0x7004000000 main@0x7000000000
exefs       = extracted/exefs
hle         = runtime/hle_symbols.txt
hle_modules = sdk main
# Kirby's Return to Dream Land Deluxe 1.0.0 needs no instruction patches
patches     = none
regs        = lazy
vlocal      = auto
simd        = auto
gencold     = 3000
# adr_table on: musl vfprintf (sdk+0x581860) has an ADR jump-table base that off splits into an entry (old port run4)
adr_table   = on
jt_window   = 48
mod0_seeds  = skip
preempt     = entry
