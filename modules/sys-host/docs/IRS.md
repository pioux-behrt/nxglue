# IR camera seam (sys-host)

API: `include/syshost_irs.h`. Contract: CONTRACTS 4.10. The library carries bytes between the guest and a port's
stand-in; it never decodes a camera state.

## Default
No provider: every npad has no IR camera (`SYSHOST_IRS_UNSUPPORTED`), processor runs succeed, states are empty. This is
what a controller without a camera gives, and it is right for every port that does nothing.

## Port side
1. Optional IPC object: `SyshostIrsConfig c = { sizeof c, profile.irs }; syshost_irs_setup(inst, &c);` (default 0; the
   environment `NXGLUE_DEBUG_TEST=irs` wins). Off, `syshost_service_open(inst, "irs")` answers 0 and the port's own irs answers
   stay.
2. A stand-in registers a provider: `SyshostIrProvider p = { sizeof p, ctx, status, mode, state };
   syshost_irs_set_provider(inst, -1, &p);`. `mode` is the "the game entered / left a camera mode" signal (kind
   `SYSHOST_IRS_NONE` = stopped): show or hide an overlay, turn an input action group on or off there.
3. A port that hooks the guest's own IR getters (a decoded result, not the IPC packet) calls
   `syshost_irs_notify_mode(inst, npad, SYSHOST_IRS_HAND, cfg, n)` from its run / stop hook and
   `syshost_irs_poll` / `syshost_irs_states` from its getter hook, copying the records into the guest's buffer. The
   record layout is the port's business.
