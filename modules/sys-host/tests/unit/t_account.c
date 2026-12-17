// tests/unit/t_account.c: the account applets' answers (include/syshost_account.h). SPDX-License-Identifier: MIT
#include "../th.h"
#include "syshost_account.h"

static const uint8_t want[16] = {0x4c, 0x41, 0x52, 0x65, 0x63, 0x6f, 0x6d, 0x70, 0x01, 0, 0, 0, 0, 0, 0, 0x01};
static char last[128];
static int lines;
static void logf_(void *user, const char *line) {
    (void)user;
    lines++;
    snprintf(last, sizeof last, "%s", line);
}

static void t_local_user(void) {
    uint8_t u[16];
    memset(u, 0xee, sizeof u);
    syshost_account_local_user(u);
    CHECK(!memcmp(u, want, 16));
    syshost_account_local_user(NULL);   // (ignored)
}
static void t_selector(void) {
    uint8_t u[16];
    memset(u, 0, sizeof u);
    lines = 0;
    CHECK_EQ(syshost_account_applet(SYSHOST_ACCOUNT_USER_SELECTOR, u, logf_, NULL), 0u);
    CHECK(!memcmp(u, want, 16));
    CHECK_EQ(lines, 1);
    CHECK(strstr(last, "user selector") != NULL);
    CHECK_EQ(syshost_account_applet(SYSHOST_ACCOUNT_USER_SELECTOR, NULL, NULL, NULL), 0u);  // (no uid, quiet)
}
static void t_creator(void) {
    uint8_t u[16];
    memset(u, 0xee, sizeof u);
    CHECK_EQ(syshost_account_applet(SYSHOST_ACCOUNT_USER_CREATOR, u, NULL, NULL), 0u);
    CHECK_EQ(u[0], 0xee);   // (untouched)
}
static void t_unknown(void) {
    uint8_t u[16];
    memset(u, 0xee, sizeof u);
    lines = 0;
    CHECK_EQ(syshost_account_applet(99, u, logf_, NULL), SYSHOST_ACCOUNT_E_UNKNOWN);
    CHECK_EQ(u[0], 0xee);
    CHECK_EQ(lines, 1);
}
static void t_names(void) {
    CHECK(strstr(SYSHOST_ACCOUNT_SYM_SHOW_USER_SELECTOR, "ShowUserSelector") != NULL);
    CHECK(strstr(SYSHOST_ACCOUNT_SYM_SHOW_USER_CREATOR, "ShowUserCreator") != NULL);
}
static const th_case cases[] = {
    TH_CASE(t_local_user, "syshost_account.h"),
    TH_CASE(t_selector, "syshost_account.h"),
    TH_CASE(t_creator, "syshost_account.h"),
    TH_CASE(t_unknown, "syshost_account.h"),
    TH_CASE(t_names, "syshost_account.h"),
};
TH_MAIN(cases)
