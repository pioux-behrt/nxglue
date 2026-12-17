// ao_par.c: the ambient occlusion profile value's keys (ao_par.h). No Vulkan: tests/core/t_core_ao.c.
// SPDX-License-Identifier: MIT
#include "ao_par.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void ao_par_defaults(AoPar *p) {
    *p = (AoPar){.fov = 60.0f, .nearp = 0.1f, .farp = 1000.0f, .radius = 1.0f, .power = 2.2f, .strength = 1.0f, .slices = 2,
                 .steps = 3, .falloff = 0.615f, .rays = 4, .depth = 0, .rt = 0};
}

int ao_par_parse(AoPar *p, const char *s, char *bad, size_t badn) {
    int nbad = 0;
    if (bad && badn) bad[0] = 0;
    while (s && *s) {
        char k[16] = {0}, v[32] = {0};
        int n = 0;
        if (sscanf(s, "%15[^=,]=%31[^,]%n", k, v, &n) < 2 || !n) break;
        float f = strtof(v, NULL);
        if (!strcmp(k, "fov") && f > 1 && f < 179) p->fov = f;
        else if (!strcmp(k, "near") && f > 0) p->nearp = f;
        else if (!strcmp(k, "far") && f > 0) p->farp = f;
        else if (!strcmp(k, "depth")) p->depth = !strcmp(v, "rev") ? 2 : !strcmp(v, "std") ? 1 : 0;
        else if (!strcmp(k, "radius") && f > 0) p->radius = f;
        else if (!strcmp(k, "power") && f > 0) p->power = f;
        else if (!strcmp(k, "strength") && f >= 0) p->strength = f > 1 ? 1 : f;
        else if (!strcmp(k, "slices") && f >= 1) p->slices = f > 8 ? 8 : floorf(f);
        else if (!strcmp(k, "steps") && f >= 1) p->steps = f > 8 ? 8 : floorf(f);
        else if (!strcmp(k, "falloff") && f > 0) p->falloff = f > 1 ? 1 : f;
        else if (!strcmp(k, "rt") && (!strcmp(v, "on") || !strcmp(v, "off"))) p->rt = !strcmp(v, "on");
        else if (!strcmp(k, "rays") && f >= 1) p->rays = f > 16 ? 16 : floorf(f);
        else {
            if (!nbad++ && bad && badn) snprintf(bad, badn, "%s=%s", k, v);
        }
        s += n;
        while (*s == ',') s++;
    }
    if (!(p->farp > p->nearp)) p->farp = p->nearp * 10000.0f;
    return nbad;
}
