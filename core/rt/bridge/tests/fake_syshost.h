// A fake sys-host for the bridge tests: the calls of syshost.h the bridge uses, with recorded state.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include "syshost.h"
#include "syshost_sdk.h"

typedef struct FakeHos {
    SyshostHost host;                // the table the bridge gave syshost_create
    SyshostConfig cfg;
    int creates, destroys, resets, opens, requests;
    int released[64];                // per object id
    uint32_t next_obj;
    SyshostReq last_req;             // (data points into last_data)
    uint8_t last_data[0x200];
    uint32_t events[16], nevents;    // ids from host.event_create
    bool (*fault_note)(uint64_t);    // syshost_plat_set_fault_note
    char services[64];               // the last syshost_services_select list (ABI 5)
    int selects, nfp_setups, nfp_enable;
} FakeHos;
extern FakeHos fake_hos;
extern SyshostSync fake_sync;   // the last syshost_set_sync table (bridge/sync.c)
extern int fake_sync_sets;
