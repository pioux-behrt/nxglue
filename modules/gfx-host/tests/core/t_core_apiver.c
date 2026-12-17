// SPDX-License-Identifier: MIT
// The API version resolution (apiver.c): the two profile values over the defaults (53.207; 55 only when asked).
#include <stdio.h>
#include <string.h>
#include "gfxhost_next.h"

void gfxhost__apiver_resolve(const char *emaj, const char *emin, uint32_t *maj, uint32_t *min, char *src, size_t srclen);

static int fails;
static void chk(const char *what, int ok) { if (!ok) { printf("FAIL %s\n", what); fails++; } }

int main(void) {
    char src[200];
    uint32_t maj, min;
    gfxhost__apiver_resolve(NULL, NULL, &maj, &min, src, sizeof src);
    chk("default 53.207", maj == 53 && min == 207 && strstr(src, "default"));
    gfxhost__apiver_resolve("55", NULL, &maj, &min, src, sizeof src);
    chk("profile major 55: 55.207", maj == 55 && min == 207 && strstr(src, "major profile"));
    gfxhost__apiver_resolve("55", "15", &maj, &min, src, sizeof src);
    chk("profile 55.15", maj == 55 && min == 15);
    gfxhost__apiver_resolve(NULL, "312", &maj, &min, src, sizeof src);
    chk("profile minor 312: 53.312", maj == 53 && min == 312 && strstr(src, "minor profile"));
    gfxhost__apiver_resolve("54", "313", &maj, &min, src, sizeof src);
    chk("any major but 55 is 53", maj == 53 && min == 313);
    gfxhost__apiver_resolve("0", "0", &maj, &min, src, sizeof src);
    chk("0 is not set", maj == 53 && min == 207);
    printf(fails ? "FAIL\n" : "PASS t_core_apiver\n");
    return fails != 0;
}
