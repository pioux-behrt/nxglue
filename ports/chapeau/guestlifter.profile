# guestlifter.profile: this port's values for the library's mk/guestlifter.mk (guest-lifter CONTRACTS.md section 3).
# The generator is glgen (C++, nxglue tools/guest-lifter); `make guestlifter-info` prints what it runs.
prefix      = HATTRICK
modules     = main@0x7000000000 subsdk0@0x7003000000 sdk@0x7004000000
exefs       = extracted/exefs
hle         = runtime/hle_symbols.txt
hle_modules = main sdk
hle_keep    = runtime/hle_keep.txt
# Odyssey 1.0.0 main: heap lock + wide screen (tools/game_patches.tsv)
patches     = tools/game_patches.tsv
regs        = lazy
vlocal      = auto
simd        = auto
gencold     = 3000
coldmode    = optnone
preempt     = entry
# PORT-BASELINE (row 38, 12-05): vlocal auto (x86 vl3 on, arm64 unchanged) and the cold-giant rule gencold 3000 (never 0),
# as the other A64 ports.
