// A stand-in for a port's rt_port.h (compile test only): what the old rt.h declared that is the port's own.
// SPDX-License-Identifier: MIT
#pragma once
#define NXRT_COMPAT_ENV_NAMED ct_env_named
void rt_request_reboot(int kind);
extern void (*rt_rumble_stop_hook)(bool fatal);
extern void (*rt_quit_hook)(void);
