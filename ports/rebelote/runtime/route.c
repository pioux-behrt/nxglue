// The course start line, from the game's own RomFS reads (core/port NxgluePortGamedata.romfs_file, the library's
// RomFS open observer). The game reads each course from its RomFS file Course/<world>-<course>.sarc as it starts it:
//   [scene] start: <id> at frame <f>        every start of a course file read (bench marker, route input waits)
// The same name goes to the warp front end (syshost_warp_scene_started). Cold path: one prefix compare per open.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>

#include "hle.h"
#include "syshost_warp.h"

#include "gfxhost_camera.h"   // (gfxhost_present_count)

#define COURSE_DIR "Course/"
#define COURSE_EXT ".sarc"

void route_note_file(const char *path) {
    if (!path || strncmp(path, COURSE_DIR, sizeof COURSE_DIR - 1)) return;
    const char *id = path + sizeof COURSE_DIR - 1, *end = strstr(id, COURSE_EXT);
    if (!end || end == id || end[sizeof COURSE_EXT - 1] || strchr(id, '/') || end - id >= 96) return;
    char scene[96];
    snprintf(scene, sizeof scene, "%.*s", (int)(end - id), id);
    LOG("[scene] start: %s at frame %llu\n", scene, (unsigned long long)gfxhost_present_count());
    if (syshost_warp_active()) syshost_warp_scene_started(scene);
}
