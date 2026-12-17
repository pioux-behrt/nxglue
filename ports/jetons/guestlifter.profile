# guest-lifter profile (CONTRACTS.md section 3; arch = a32 is r4, the src/a32 runtime r5 draft): the AArch32 frontend guestlifter/a32/gen32.py
# lifts the four modules at the bases runtime/rt.h loads them at. The values are the ones the old `make gen` rule used.
arch        = a32
prefix      = SCARED
modules     = sdk@0x04000000 main@0x00400000 subsdk0@0x05000000 subsdk1@0x06000000
exefs       = extracted/exefs
hle         = lib:include/guestlifter/rt/a32/hle32_symbols.txt
hle_modules = sdk main subsdk0 subsdk1
regs        = mem
gencold     = 3000
guest_syms  = on
patches     = none
