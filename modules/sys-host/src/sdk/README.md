# src/sdk: SDK API rows (CONTRACTS 4.9)

One file per SDK namespace (`util.c`, later `os.c`, `fs.c` ...). Each row is written by hand beside its implementation
with `SYSHOST_SDK_FN(family, tier, "mangled name", "sig", fn)`: only functions sys-host implements get a row; never an
extracted or generated name list, never an address. `table.c` joins the files' rows (`syshost_sdk_table`) and lists the
families. `tests/unit/t_sdk_table.c` checks every row (no duplicates, the sig grammar, and the c++filt lint: the
demangled parameter list must give the sig).

nn::audio rows do not go here: they live in modules/audio-host's own table.
