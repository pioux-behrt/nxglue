// SPDX-License-Identifier: MIT
// NXGLUE_PERF_HOLD auto: which systems count as desktop Linux (gfxhost__perf_hold_desktop over fake roots; no D-Bus).
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "perf_hold.h"

static int fails;
static char base[256];

static void put(const char *root, const char *rel, const char *text) {
    char p[512];
    snprintf(p, sizeof p, "%s%s", root, rel);
    for (char *s = p + strlen(root) + 1; (s = strchr(s, '/')); s++) { *s = 0; mkdir(p, 0755); *s = '/'; }
    FILE *f = fopen(p, "w");
    if (!f) { printf("FAIL cannot write %s\n", p); fails++; return; }
    if (text) fputs(text, f);
    fclose(f);
}
static void root_dir(char *out, size_t n, const char *name) {
    snprintf(out, n, "%s/%s", base, name);
    mkdir(out, 0755);
}
static void expect(const char *root, int session, int want, const char *why_want) {
    char why[64];
    int got = gfxhost__perf_hold_desktop(root, session, why, sizeof why);
    if (got != want || strcmp(why, why_want)) {
        printf("FAIL %s session=%d: got %d (%s), want %d (%s)\n", root, session, got, why, want, why_want);
        fails++;
    }
}

int main(void) {
    const char *t = getenv("TMPDIR");
    snprintf(base, sizeof base, "%s/t_perfhold.XXXXXX", t && *t ? t : "/tmp");
    if (!mkdtemp(base)) { printf("FAIL mkdtemp\n"); return 1; }
    char r[300];

    root_dir(r, sizeof r, "fedora");
    put(r, "/etc/os-release", "NAME=\"Fedora Linux\"\nID=fedora\n");
    put(r, "/sys/class/power_supply/AC/type", "Mains\n");
    put(r, "/sys/class/power_supply/hidpp_battery_0/type", "Battery\n");      // (a mouse: scope Device, ignored)
    put(r, "/sys/class/power_supply/hidpp_battery_0/scope", "Device\n");
    put(r, "/sys/class/power_supply/hidpp_battery_0/status", "Discharging\n");
    expect(r, 1, 1, "desktop Linux");
    expect(r, 0, 0, "no session D-Bus");

    root_dir(r, sizeof r, "laptop");
    put(r, "/etc/os-release", "ID=fedora\n");
    put(r, "/sys/class/power_supply/BAT0/type", "Battery\n");
    put(r, "/sys/class/power_supply/BAT0/status", "Discharging\n");
    expect(r, 1, 0, "on battery");
    put(r, "/sys/class/power_supply/BAT0/status", "Charging\n");
    expect(r, 1, 1, "desktop Linux");

    root_dir(r, sizeof r, "rocknix");
    put(r, "/etc/os-release", "OS_NAME=\"ROCKNIX\"\n");
    expect(r, 1, 0, "ROCKNIX (/storage)");
    root_dir(r, sizeof r, "rocknix2");
    put(r, "/storage/.keep", "");
    expect(r, 1, 0, "ROCKNIX (/storage)");

    root_dir(r, sizeof r, "batocera");
    put(r, "/etc/os-release", "NAME=Batocera.linux\nID=buildroot\n");
    expect(r, 1, 0, "Batocera");
    root_dir(r, sizeof r, "batocera2");
    put(r, "/userdata/.keep", "");
    expect(r, 1, 0, "Batocera");

    root_dir(r, sizeof r, "deck");
    put(r, "/sys/class/dmi/id/board_vendor", "Valve\n");
    expect(r, 1, 0, "Steam Deck / SteamOS");

    char cmd[320];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", base);
    if (system(cmd) != 0) printf("note: could not remove %s\n", base);
    printf(fails ? "FAIL\n" : "PASS t_core_perfhold\n");
    return fails != 0;
}
