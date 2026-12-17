// tests/abi/abi_check.c: the public layouts audio-host's embedders copy field by field or memcpy (make abi-check).
// The request / response / buffer shapes are the framework's: an embedder static-asserts its own against these.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include "audiohost.h"
#include "audiohost_core.h"
#define AT(T, f, off) _Static_assert(offsetof(T, f) == (off), #T "." #f)
// the CTR engine's plain structs (CONTRACTS 4.1)
AT(AudiohostCtrBuffer, length, 4); AT(AudiohostCtrBuffer, id, 12); AT(AudiohostCtrBuffer, has_adpcm, 16); AT(AudiohostCtrBuffer, adpcm_yn, 18);
_Static_assert(sizeof(AudiohostCtrBuffer) == 24, "AudiohostCtrBuffer");
AT(AudiohostCtrStatus, position, 4); AT(AudiohostCtrStatus, last_buffer_id, 10); _Static_assert(sizeof(AudiohostCtrStatus) == 12, "AudiohostCtrStatus");
AT(AudiohostCtrAux, early_mode, 8); AT(AudiohostCtrAux, dry_gain, 48); AT(AudiohostCtrAux, delay_ms, 52); AT(AudiohostCtrAux, lowpass, 80);
_Static_assert(sizeof(AudiohostCtrAux) == 84, "AudiohostCtrAux");
#if UINTPTR_MAX == 0xffffffffffffffffu
AT(AudiohostReq, data, 16); AT(AudiohostReq, data_size, 24); AT(AudiohostReq, pid, 32); AT(AudiohostReq, copy_handles, 40);
AT(AudiohostReq, ncopy, 104); AT(AudiohostReq, x, 112); AT(AudiohostReq, nx, 624);
_Static_assert(sizeof(AudiohostReq) == 640, "AudiohostReq");
AT(AudiohostResp, data, 8); AT(AudiohostResp, data_size, 520); AT(AudiohostResp, objects, 596); AT(AudiohostResp, nobjects, 628);
_Static_assert(sizeof(AudiohostResp) == 632, "AudiohostResp");
AT(AudiohostOutTable, ctx, 8); AT(AudiohostOutTable, close, 48); _Static_assert(sizeof(AudiohostOutTable) == 56, "AudiohostOutTable");
AT(AudiohostConfig, host, 8); AT(AudiohostConfig, out, 32); AT(AudiohostConfig, clock, 40); AT(AudiohostConfig, work_buffer, 48);
AT(AudiohostHost, setting, 64);
AT(AudiohostCtrConfig, mem, 8); AT(AudiohostCtrConfig, aux, 24); AT(AudiohostCtrConfig, log, 32); _Static_assert(sizeof(AudiohostCtrConfig) == 40, "AudiohostCtrConfig");
#endif
int main(void) {
    printf("abi-check: NXGLUE_ABI %d; LP64 layouts pinned\n", NXGLUE_ABI);
    return 0;
}
