# ports/laine/port.profile: a planned port (owner 12-14). Data only: no code, not built, no ship.tsv row.
# Values come from the header of the player's own dump (title id, title version, executable name); the names are ours.
# third Wii U port (owner 12-02)
[port]
status = planned
name = Fabric Lizard
name_fr = Pure laine
prefix = LAINE
guest = cafe
title_id = 0005000010184D00
exe = pj023.rpx
# dump forms the loader is planned to take: a .wua archive, or a decrypted folder with code/ content/ meta/
dump = wua folder

[builds]
# version = the title version of the newest executable in the dump (the update where there is one)
version = 32

[hos]
personality = cafe

[guest-lifter]
# decided for every Wii U port: plain byte swap on each access; exact FP through typed singles
arch = ppc
endian = swap
fp_exact = exact
regs = lazy

[cafe]
# from the executable's import table: sound library generation; how much the game needs the GamePad screen
sound = sndcore2
gamepad = low
