# guestlifter.profile: this port's values for the library's mk/guestlifter.mk (guest-lifter CONTRACTS.md section 3).
# papier (Sur le papier / Paper Trail): Paper Mario: The Thousand-Year Door 1.0.1 (0100ECD018EBE000). Generator glgen (C++).
# subsdk0 (movie middleware) is not lifted: its imports from main go to the library movie HLE.
prefix      = PAPIER
modules     = sdk@0x7004000000 main@0x7000000000
exefs       = extracted/exefs
hle         = runtime/hle_symbols.txt
hle_modules = sdk main
# the script engine's native-call bridges (br x30 returns), the sound update's startup race, the scene-size writers
patches     = tools/game_patches.tsv
regs        = lazy
vlocal      = auto
simd        = auto
gencold     = 3000
# adr_table on: musl vfprintf (sdk+0x581860) has an ADR jump-table base that off splits into an entry (run4)
adr_table   = on
jt_window   = 48
mod0_seeds  = skip
# loop_edge: gfx::ParallelManager runs 3 render workers (prio 45) that poll a job cursor in call-free loops; loop back
# edges must be core-gate preemption points or a higher-priority thread never gets the core (M0 plan 5d)
preempt     = loop_edge
