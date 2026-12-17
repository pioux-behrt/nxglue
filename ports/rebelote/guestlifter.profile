# guest-lifter profile (CONTRACTS.md section 3; arch = a32 is r4, the src/a32 runtime r5): the bundle's glgen (AArch32 frontend)
# lifts the two modules at the bases listed here (the port skeleton makes MAIN_BASE / SDK_BASE from this list; rtld is the library's).
arch        = a32
prefix      = REBELOTE
modules     = sdk@0x04000000 main@0x00400000
exefs       = extracted/exefs
hle         = lib:include/guestlifter/rt/a32/hle32_symbols.txt
hle_modules = sdk main
regs        = mem
gencold     = 3000
guest_syms  = on
patches     = none
