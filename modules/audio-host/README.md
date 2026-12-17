# audio-host

The Switch audio services for recompiled ports: the audio renderer (audren:u), audio out (audout:u) and the hardware
Opus decoder (hwopus), in three layers (core mixer and codec, output back ends, service front end). Moved out of sys-host
in AH2 with byte-identical output. Contract: `CONTRACTS.md`. Build: `make`, `make test`. MIT; libopus is BSD-3-Clause
(`THIRD_PARTY.md`).
