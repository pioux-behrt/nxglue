# Reference a32 profile (tests): an AArch32 game's values, as its gen rule used them before guest-lifter
arch = a32
prefix = REFA32
modules = sdk@0x04000000 main@0x00400000 subsdk0@0x05000000 subsdk1@0x06000000
hle = runtime/a32/hle32_symbols.txt
hle_modules = sdk main subsdk0 subsdk1
gencold = 3000
