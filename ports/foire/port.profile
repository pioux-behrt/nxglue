# ports/foire/port.profile: a planned port (owner 12-14). Data only: no code, not built, no ship.tsv row.
# Values come from the header of the player's own dump (title id, title version, executable name); the names are ours.
# name proposed 12-14; needs Wii Remotes (padscore) for several attractions
[port]
status = planned
name = Fun Fair
name_fr = Faire la foire
prefix = FOIRE
guest = cafe
title_id = 0005000010102000
exe = Lunch.rpx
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
sound = snd_core
gamepad = essential
