# guestlifter.profile: this port's values for the library's mk/guestlifter.mk (guest-lifter CONTRACTS.md section 3).
# The generator is glgen (C++, nxglue tools/guest-lifter); `make guestlifter-info` prints what it runs.
prefix      = ENCHAINE
# sdk / subsdk0 sit above a 205 MB main
modules     = sdk@0x7010000000 main@0x7000000000 subsdk0@0x700E000000
exefs       = extracted/exefs
hle         = runtime/hle_symbols.txt
hle_modules = sdk main
# Astral Chain 1.0.1 needs no instruction patches
patches     = none
regs        = lazy
vlocal      = auto
simd        = auto
gencold     = 3000
# a LOOP_EDGE on every back edge: main / worker spin-waits must reach a preemption point (old port 55302b0)
preempt     = loop_edge
