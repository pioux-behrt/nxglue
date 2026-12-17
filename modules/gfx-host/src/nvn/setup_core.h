// gfx-host internal: the setup screen's pure part (include/gfxhost_setup.h, CONTRACTS §1.21). The state from a check,
// the input to actions, the screen's text rows and the test script. No Vulkan, no window, no clock, no threads: the
// run loop (setup.c) owns those, tests/core/t_core_setup.c drives this part alone.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "gfxhost_setup.h"

#define SETUP_ROWS 30
#define SETUP_COLS 60                   // (the text box takes 64)

typedef struct {
    int nrows, ncols, highlight;        // highlight: the cursor's row, -1 none
    char rows[SETUP_ROWS][SETUP_COLS + 1];
} SetupText;

// what the player asked for (setup_core_input)
enum { SETUP_ACT_NONE = 0, SETUP_ACT_RETRY, SETUP_ACT_QUIT, SETUP_ACT_PATHS };

typedef struct {
    // the port's facts (copied strings)
    char game[48], title_id[20], version[24], data_dir[512], log_path[512];
    char layout[GFXHOST_SETUP_LAYOUT_LINES][SETUP_COLS + 1];
    int nlayout;
    uint64_t romfs_bytes;
    bool has_build;
    // now
    uint32_t state;                     // GFXHOST_SETUP_*
    GfxhostSetupCheck check;            // the last check
    int cursor;                         // index into the state's actions
    bool paths;                         // the paths view is up
    uint32_t prev_buttons;              // (edges)
    int prev_dir;                       // the left stick's last direction (-1 up, 1 down, 0)
    // the build
    uint32_t done, total;
    int32_t permille;                   // the bar, 0..1000; < 0: done / total
    char step[64], tail[SETUP_COLS + 1], why[256];
    uint64_t build_ms;                  // elapsed, set by the loop
} SetupCore;

void setup_core_init(SetupCore *c, const GfxhostSetupPort *p);
// The state a check gives: MISSING (any dump bit), then NEED_BUILD / NO_BUILDER (code not OK), else READY
uint32_t setup_core_classify(bool has_build, const GfxhostSetupCheck *k);
// A new state (the cursor goes to the first action; the paths view stays as it was)
void setup_core_enter(SetupCore *c, uint32_t state);
// This poll's input -> one action (SETUP_ACT_*); moves the cursor and toggles the paths view itself (PATHS is
// returned when it toggled). Edges only: a button held over several polls acts once.
int setup_core_input(SetupCore *c, uint32_t buttons, int32_t ly, uint32_t keys);
// The screen as rows of text (at most SETUP_COLS each); returns nrows
int setup_core_text(const SetupCore *c, SetupText *out);
// The state's name for logs: "ready", "missing", "need-build", "building", "failed", "no-builder", "quit"
const char *setup_core_state_name(uint32_t state);
// "3.1 GB" (decimal, one decimal place) for bytes; under 0.95 GB "120 MB" (at least "1 MB"; 0: "0.0 GB")
void setup_core_gb(uint64_t bytes, char *out, int n);
// Word-wraps s into lines of at most width (a path breaks at '/' when it can, else hard): returns the line count (<= max)
int setup_core_wrap(const char *s, int width, char out[][SETUP_COLS + 1], int max);

// ---- the test script, NXGLUE_DEBUG_SCRIPT=setup_script="<ms>:<action>,...": at <ms> after the screen came up, the action as a
// key press: up, down, select, retry, paths, back, quit (or a pad button: a, b, l3r3)
#define SETUP_SCRIPT_MAX 32
typedef struct { uint32_t ms; uint32_t keys; uint32_t buttons; } SetupScriptStep;
// returns the step count, or -1 for a malformed script (nothing taken)
int setup_script_parse(const char *s, SetupScriptStep *out, int max);
