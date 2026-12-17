// The input-host side of the bridge: empty in the first cut. input-host has no IPC side (no HID service in the
// library); the ports answer nn::hid with symbol-level hooks. Their front end moves here when sys-host gets its
// hid module. SPDX-License-Identifier: MIT
#include "inputhost.h"
#include "nxglue_rt_bridge.h"

