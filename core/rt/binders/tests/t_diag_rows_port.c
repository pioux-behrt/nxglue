// The port's own copy of one diag body for t_diag_rows.c: a strong hle_<name> beats the entry's weak one.
// SPDX-License-Identifier: MIT
#include "hle.h"
extern int t_port_abort_calls;
void hle__ZN2nn4diag6detail9AbortImplEPKcS3_S3_i(Cpu *c);
void hle__ZN2nn4diag6detail9AbortImplEPKcS3_S3_i(Cpu *c) { (void)c; t_port_abort_calls++; }
