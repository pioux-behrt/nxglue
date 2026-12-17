# guestlifter.profile: this port's values for the library's mk/guestlifter.mk (guest-lifter CONTRACTS.md section 3).
# The generator is glgen (C++, nxglue tools/guest-lifter); `make guestlifter-info` prints what it runs.
prefix      = REVES
modules     = main@0x7000000000 subsdk0@0x7003000000 sdk@0x7004000000
exefs       = extracted/exefs
hle         = runtime/hle_symbols.txt
hle_modules = main sdk
# exception throws the lifted code cannot unwind, LAS issue #19, Text speed, the startup deadlock (see the file)
patches     = tools/game_patches.tsv
regs        = lazy
vlocal      = auto
simd        = auto
gencold     = 3000
coldmode    = optnone
preempt     = entry
