# amiibo (nfp:user / nfc:user)

sys-host can act as an NFC reader for games that use amiibo. It is **off by default**. A port turns it on with
its profile value `nfp=1`. With the reader off, the game sees a console with no NFC reader (the library answers
that itself while its services are on; no profile value is needed to boot a game that asks).
The API is in `include/syshost_nfp.h` and the contract is in CONTRACTS 4.6.

## For players

- Put your tag files in the `amiibo` folder next to the game (another folder: `NXGLUE_AMIIBO_DIR` or the port's ini).
  - **`.bin`**: a raw dump of your own amiibo (NTAG215, 532 / 540 / 572 bytes), as phone NFC apps save it.
  - **`.amiibo`**: a text file holding the amiibo's 16-hex-digit id (for example `0x0000000000000002`, made up).
    A second token of 14 hex digits sets the tag UID. Lines starting with `#` are comments.
- Keyless: sys-host reads only what a tag stores **in the clear**: the UID, the amiibo id (character, variant,
  type, model number, series) and the write counter. It never decrypts anything, and it needs no key file and never
  asks for one. The game's data on a real amiibo (its encrypted application area, your Mii, the nickname) is not
  read. A game that wants to store its own data on the amiibo gets an empty tag the first time, and what it writes
  goes into a sidecar file `<tag>.appdata` next to the dump. **The dump itself is never changed.**
- Putting a tag on the reader: the port's hotkey or menu row cycles through the folder (sorted by name; after the last
  file, no tag). `NXGLUE_AMIIBO=<file>` puts one on the reader at start (scripted runs).
- Tap (default): once the game has read the tag and stops scanning, the tag counts as lifted. Each press of the hotkey
  is one scan, like tapping a figure on the pad. `NXGLUE_AMIIBO_TAP=0` keeps the tag on until you take it off.
- Your dumps and key files are your own. They are never shipped, committed or downloaded.

## For ports

1. Profile value `nfp` (default 0). At start, after `syshost_create`:
   `SyshostNfpConfig c = { sizeof c, profile.nfp, ini_amiibo_dir_or_NULL }; syshost_nfp_setup(inst, &c);`
2. Route `nfp:user` and `nfc:user` through the same IPC adapter as `audren:u` (`syshost_service_open`, then
   `syshost_object_request`). A 0 from `syshost_service_open` means the reader and the library services are off: keep the port's own
   answers. With the services on and the reader off, the library answers "no reader" itself.
3. With the reader on, the port's symbol-level `nn::nfp` replacements (the "no reader" stubs in `hle/nfp.c`) must be
   off, so that the game's own SDK client talks to the service over IPC.
4. Events: the library calls `SyshostHost.event_create` / `event_signal` (activate, deactivate, availability).
5. Player controls: a hotkey calls `syshost_nfp_cycle` and shows the returned name (`ui_notice` or the HUD). A menu row
   can list `syshost_nfp_list` and call `syshost_nfp_place`. `syshost_nfp_status` gives the state for a HUD line.
6. Per-game hooks (a game that needs something extra around a scan) stay in the port.

## Limits (UNVERIFIED in a game until a G1 run)

- The command ids and layouts follow Ryujinx's nfp service. We have not checked that SDK 20.x adds no user command.
  Unknown ids answer success and are logged once (`[nfp] IUser cmd N: unknown`).
- RegisterInfo has a zero Mii and uses the file name as the nickname. A game that draws the owner's Mii shows a blank one.
- One reader (npad No1, handle 0). No Mifare (`nfc:mf:u`), no `nfp:sys` / `nfp:dbg`.
