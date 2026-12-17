// tools/settings_dump.c: prints the library's settings table (src/core/settings.c k_rows, through
// inputhost_setting_info) as src/settings/settings.tsv, in the one settings format of the module tables
// (sys-host docs/SETTINGS-FORMAT.md). `make settings-check` compares it with the file and runs the shared generator's
// check (names read in settings.c, S_* enum order); `make settings-update` rewrites the file. The dump is the strong
// check (types, defaults, ranges, choices, audience); the generator checks the format and the reader.
// SPDX-License-Identifier: MIT
#include <ctype.h>
#include <stdio.h>
#include "inputhost.h"

int main(void) {
    static const char *const types[] = {"?", "bool", "int", "float", "choice", "control", "string"};
    printf("# input-host settings (CONTRACTS 1.6), in the shared column layout of sys-host docs/SETTINGS-FORMAT.md (17 tab-separated columns, format 1.1):\n");
    printf("# name\tenv\tvk\ttype\tport\tdefault\trange\taudience\tkey\tpage\tapply\tlabel\tchoices\tdescription\tplayer_help\tcost\tsection\n");
    printf("# name = the ini key; env = NXGLUE_<NAME in upper case>, or for a test control its developer list key (NXGLUE_DEBUG_<FAMILY>:<id>); port 0 = environment-only (never in the ini);\n"
           "# audience / apply = the library's own menu hints; key, page (controls:<order>) and label = the standard menu rows\n"
           "# (inputhost_menu_rows, src/core/menu.c; other rows: the port's). Generated from src/core/settings.c by\n"
           "# tools/settings_dump.c (make settings-update); checked by make settings-check.\n");
    InputhostMenuRow rows[INPUTHOST_MENU_MAX_ROWS];
    int nrows = 0;
    for (int i = 0; i < INPUTHOST_MENU_MAX_ROWS; i++) rows[i].size = sizeof rows[i];
    if (inputhost_menu_rows_all(NULL, INPUTHOST_MENU_ALL, rows, INPUTHOST_MENU_MAX_ROWS, &nrows) != INPUTHOST_OK) return 1;
    for (int i = 0; i < inputhost_setting_count(); i++) {
        const InputhostMenuRow *mr = NULL;
        for (int k = 0; k < nrows; k++) if (rows[k].setting == i) mr = &rows[k];
        InputhostSettingInfo s = {sizeof s};
        if (inputhost_setting_info(i, &s) != INPUTHOST_OK) return 1;
        char env[64];
        size_t n = 0;
        for (const char *p = s.alias ? s.alias : s.name; *p && n + 1 < sizeof env; p++) env[n++] = (char)toupper((unsigned char)*p);
        env[n] = 0;
        char full[96];   // (a test control: its developer list key; a player row: NXGLUE_<NAME>)
        if (s.env_only && s.alias) snprintf(full, sizeof full, "%s", s.alias); else snprintf(full, sizeof full, "NXGLUE_%s", env);
        static const char *const aud[] = {"player", "advanced", "debug"};
        int menu = !s.env_only && s.audience <= INPUTHOST_AUD_DEBUG;
        printf("%s\t%s\t0\t%s\t%d\t%s\t", s.name, full, types[s.type <= 6 ? s.type : 0], s.env_only ? 0 : 1, s.def ? s.def : "");
        if (s.type == INPUTHOST_SET_INT || s.type == INPUTHOST_SET_FLOAT) printf("%g..%g", s.min, s.max);
        else printf("-");
        printf("\t%s\t", menu ? aud[s.audience] : "-");
        if (menu && mr) printf("%s\tcontrols:%u\t", mr->name, mr->order);
        else printf("-\t-\t");
        printf("%s\t%s\t", menu ? (s.live ? "live" : "restart") : "-", menu && mr ? mr->label : "-");
        if (s.choice_count && s.type == INPUTHOST_SET_CHOICE) {
            for (uint32_t c = 0; c < s.choice_count; c++) printf("%s%s", c ? ";" : "", s.choices[c]);
        } else printf("-");
        printf("\t%s\t-\t-\t-\n", s.desc ? s.desc : "");   // (format 1.1 columns: none yet)
    }
    return 0;
}
