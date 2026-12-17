# guestlifter.profile: this port's values for the library's mk/guestlifter.mk (guest-lifter CONTRACTS.md section 3).
# The generator is glgen (C++, nxglue tools/guest-lifter); `make guestlifter-info` prints what it runs.
prefix      = FLOWER
modules     = main@0x7000000000 subsdk0@0x7003000000 sdk@0x7004000000
exefs       = extracted/exefs
hle         = runtime/hle_symbols.txt
hle_modules = main sdk
# Wonder 1.2.1 needs no instruction patches
patches     = none
regs        = lazy
# vlocal: x86 vl3 on (PORT-BASELINE item 2, 12-05; was 0 with no recorded reason)
vlocal      = auto
simd        = auto
gencold     = 3000
coldmode    = optnone
preempt     = entry
