// tests/unit/t_version.c: version and ABI queries, result names (CONTRACTS 1.1). SPDX-License-Identifier: MIT
#include "../th.h"
#include "syshost.h"

static void t_version_string(void) {
    const char *v = syshost_version_string();
    CHECK(v && strncmp(v, "sys-host ", 9) == 0);
    char want[32];
    snprintf(want, sizeof want, " abi %u (", (unsigned)NXGLUE_ABI);
    CHECK(strstr(v, want) != NULL);
    CHECK(v[strlen(v) - 1] == ')');
}
static void t_result_names(void) {
    CHECK_STR(syshost_result_name(SYSHOST_OK), "SYSHOST_OK");
    CHECK_STR(syshost_result_name(SYSHOST_E_INVALID), "SYSHOST_E_INVALID");
    CHECK_STR(syshost_result_name(SYSHOST_E_ABI), "SYSHOST_E_ABI");
    CHECK_STR(syshost_result_name(SYSHOST_E_NO_MEMORY), "SYSHOST_E_NO_MEMORY");
    CHECK_STR(syshost_result_name(SYSHOST_E_UNIMPLEMENTED), "SYSHOST_E_UNIMPLEMENTED");
    CHECK_STR(syshost_result_name(SYSHOST_E_NOT_FOUND), "SYSHOST_E_NOT_FOUND");
    CHECK_STR(syshost_result_name(12345), "?");
}
static const th_case cases[] = {
    TH_CASE(t_version_string, "CONTRACTS 1.1"),
    TH_CASE(t_result_names, "CONTRACTS 1.3"),
};
TH_MAIN(cases)
