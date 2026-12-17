# guestlifter.profile: this port's values for the library's mk/guestlifter.mk (guest-lifter CONTRACTS.md section 3).
# The Legend of Zelda: Echoes of Wisdom 1.1.0 (01008CF01BAAC000, SDK 20.5.1). Two modules: main and sdk. subsdk0 (glslc)
# and subsdk1 (nn::movie) are not lifted or loaded (main's glslc imports: the library rows; the library movie HLE).
prefix      = OMBRES
modules     = sdk@0x7004000000 main@0x7000000000
exefs       = extracted/exefs
hle         = runtime/hle_symbols.txt
hle_modules = sdk main
# frame mode limit loads, the tilt-shift object, the 16:9 aspect sites and the on-screen spots (see the file)
patches     = tools/game_patches.tsv
regs        = lazy
vlocal      = auto
simd        = auto
gencold     = 3000
adr_table   = on
jt_window   = 48
mod0_seeds  = skip
preempt     = entry
