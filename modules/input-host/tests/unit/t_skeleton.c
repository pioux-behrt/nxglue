// tests/unit/t_skeleton.c: the M0 skeleton's calls (CONTRACTS r0 sections 1-2). The first M1 behaviour is marked as
// an expected failure.
// SPDX-License-Identifier: MIT
#include "../th.h"

#include "inputhost.h"


static void t_version_string(void) {
    const char *v = inputhost_version_string();
    CHECK(v);
    char want[64];
    snprintf(want, sizeof want, "input-host %d.%d.%d abi %u (", INPUTHOST_VERSION_MAJOR, INPUTHOST_VERSION_MINOR,
             INPUTHOST_VERSION_PATCH, NXGLUE_ABI);
    CHECKF(!strncmp(v, want, strlen(want)), "version string \"%s\" does not start with \"%s\"", v, want);
    CHECK(v[strlen(v) - 1] == ')');
}

static void t_create_rejects_bad_args(void) {
    InputhostInstance *ih = (InputhostInstance *)1;
    CHECK_EQ(inputhost_create(NULL, &ih), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    CHECK(ih == NULL);
    InputhostHost h = {.size = sizeof h, .abi = NXGLUE_ABI};
    InputhostConfig c = {.size = sizeof c, .abi = NXGLUE_ABI + 1, .host = &h, .max_players = 1};
    CHECK_EQ(inputhost_create(&c, &ih), (uint64_t)(int64_t)INPUTHOST_E_ABI);
    c.abi = NXGLUE_ABI, c.max_players = 9;
    CHECK_EQ(inputhost_create(&c, &ih), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    c.max_players = 1, c.size = 4;
    CHECK_EQ(inputhost_create(&c, &ih), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
}

static void t_has_macro(void) {
    InputhostPlayerState s = {.size = offsetof(InputhostPlayerState, seq)};
    CHECK(INPUTHOST_HAS(&s, InputhostPlayerState, builtin));
    CHECK(!INPUTHOST_HAS(&s, InputhostPlayerState, seq));
}

static void t_create_and_player_state(void) {   // M1: one player, the keyboard connected, neutral state
    InputhostHost h = {.size = sizeof h, .abi = NXGLUE_ABI};
    InputhostConfig c = {.size = sizeof c, .abi = NXGLUE_ABI, .host = &h, .max_players = 1};
    InputhostInstance *ih = NULL;
    CHECK_EQ(inputhost_create(&c, &ih), INPUTHOST_OK);
    InputhostPlayerState s = {.size = sizeof s};
    CHECK_EQ(inputhost_player_state(ih, 0, &s), INPUTHOST_OK);
    CHECK_EQ(s.connected, 1);
    CHECK_EQ(inputhost_player_state(ih, 1, &s), (uint64_t)(int64_t)INPUTHOST_E_NO_PLAYER);
    inputhost_destroy(ih);
}

static const th_case cases[] = {
    TH_CASE(t_version_string, "CONTRACTS r0 1.1"),
    TH_CASE(t_create_rejects_bad_args, "CONTRACTS r0 1.2"),
    TH_CASE(t_has_macro, "CONTRACTS r0 1.2"),
    TH_CASE(t_create_and_player_state, "CONTRACTS r1 3 #2"),
};
TH_MAIN(cases)
