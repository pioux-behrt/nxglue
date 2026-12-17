// tests/core/t_core_ao.c: the ambient occlusion profile value's keys (ao_par.c): defaults, every key, the ranges,
// the ray-traced AO keys rt=on|off and rays (1..16), keys not understood, far <= near. No GPU, no game data.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include <string.h>
#include "ao_par.h"

static void t_defaults(void) {
    AoPar p;
    ao_par_defaults(&p);
    CHECK(p.fov == 60.0f && p.radius == 1.0f && p.slices == 2 && p.steps == 3 && p.rays == 4);
    CHECK(p.rt == 0 && p.depth == 0);
    CHECK(ao_par_parse(&p, NULL, NULL, 0) == 0 && p.farp == 1000.0f);
}

static void t_rt_keys(void) {
    AoPar p;
    ao_par_defaults(&p);
    char bad[48];
    CHECK(ao_par_parse(&p, "rt=on,radius=150,rays=4", bad, sizeof bad) == 0);
    CHECK(p.rt == 1 && p.radius == 150.0f && p.rays == 4);
    CHECK(ao_par_parse(&p, "rt=off,rays=7.9", bad, sizeof bad) == 0);
    CHECK(p.rt == 0 && p.rays == 7);
    CHECK(ao_par_parse(&p, "rays=99", bad, sizeof bad) == 0 && p.rays == 16);
    // out of range / not on|off: the key is not understood, the value stays
    CHECK(ao_par_parse(&p, "rays=0,rt=yes", bad, sizeof bad) == 2);
    CHECK(p.rays == 16 && p.rt == 0 && !strcmp(bad, "rays=0"));
}

static void t_xegtao_keys(void) {
    AoPar p;
    ao_par_defaults(&p);
    CHECK(ao_par_parse(&p, "fov=70,near=0.5,far=2000,depth=rev,power=1.5,strength=3,slices=9,steps=2.5,falloff=0.5", NULL, 0) == 0);
    CHECK(p.fov == 70.0f && p.nearp == 0.5f && p.farp == 2000.0f && p.depth == 2 && p.power == 1.5f);
    CHECK(p.strength == 1.0f && p.slices == 8 && p.steps == 2 && p.falloff == 0.5f);
    CHECK(ao_par_parse(&p, "depth=std", NULL, 0) == 0 && p.depth == 1);
    CHECK(ao_par_parse(&p, "fov=200", NULL, 0) == 1 && p.fov == 70.0f);
}

static void t_far_fix(void) {
    AoPar p;
    ao_par_defaults(&p);
    CHECK(ao_par_parse(&p, "near=5,far=1", NULL, 0) == 0);
    CHECK(p.nearp == 5.0f && p.farp == 50000.0f);
}

static const th_case cases[] = {
    TH_CASE(t_defaults, "AO profile value"),
    TH_CASE(t_rt_keys, "AO profile value: rt, rays"),
    TH_CASE(t_xegtao_keys, "AO profile value"),
    TH_CASE(t_far_fix, "AO profile value"),
};
TH_MAIN(cases)
