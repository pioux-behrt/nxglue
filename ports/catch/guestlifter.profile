# guestlifter.profile for catch (Catch Phrase, Eevee 1.0.0, build 0a3f0d21e67dad80; guest-lifter CONTRACTS section 3). glgen reads it; no Python.
# owner 11-30: library-main glgen via the SDK, --cuts stable (glgen default), fp_exact relaxed, REGS=lazy; subsdk0 (glslc) and subsdk1 (nn::movie) are not lifted.
prefix      = CATCH
modules     = sdk@0x7004000000 main@0x7000000000
exefs       = extracted/exefs
hle         = runtime/hle_symbols.txt
hle_modules = sdk main
patches     = tools/game_patches.tsv
regs        = lazy
vlocal      = auto
simd        = auto
gencold     = 3000
preempt     = entry
fp_exact    = relaxed
adr_table   = on
