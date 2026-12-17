// core/port: the command line (D6). The same table for every port: --play (ignored: the game always starts), --list-settings,
// --set <section.key=value> (the settings layer reads argv itself), --prepare-shaders <x> (not in this build), --dump
// <dir> (the setup uses that folder's game files), --data-root <dir>, --build-romfs (ports with prepare_game), and one
// positional game folder (resolved against the start folder when it exists). Unknown options are ignored.
// Launcher flags (row 30, the same for every port): --fullscreen / --windowed (the last one wins; the entry maps it
// onto the video.fullscreen setting as a --set), --build-dir <dir> (the game folder, same as the positional one),
// --build-only (make the game files ready, then exit), --help / -h.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "port_int.h"

static bool resolve(const char *path, char *out, size_t n) {
#ifdef _WIN32
    return _fullpath(out, path, n) != NULL;
#else
    char tmp[4096];
    if (!realpath(path, tmp) || strlen(tmp) >= n) return false;
    memcpy(out, tmp, strlen(tmp) + 1);
    return true;
#endif
}

// --dump / --data-root: absolute before the data root becomes the working directory (12-10 game list run: the run lost
// the dump's folder). An existing path: realpath (symlinks resolved); else the start folder + the path (a data root
// that does not exist yet). Also the game list's paths (app.c).
const char *nxglue_port__abs_path(const char *path, char *out, size_t n) {
    if (!path || !*path || !out || !n) return path;
    if (resolve(path, out, n)) return out;
#ifndef _WIN32
    char cwd[4096];
    if (path[0] != '/' && getcwd(cwd, sizeof cwd) && (size_t)snprintf(out, n, "%s/%s", cwd, path) < n) return out;
#endif
    return path;
}

void nxglue_port_parse_args(const NxgluePort *p, int argc, char **argv, NxgluePortArgs *out, char *root_buf, size_t n) {
    memset(out, 0, sizeof *out);
    (void)p;
    out->root = "extracted";   // (in the data root)
    out->fullscreen = -1;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--play")) continue;
        else if (!strcmp(a, "--fullscreen")) out->fullscreen = 1;
        else if (!strcmp(a, "--windowed")) out->fullscreen = 0;
        else if (!strcmp(a, "--build-only")) out->build_only = true;
        else if (!strcmp(a, "--help") || !strcmp(a, "-h")) out->help = true;
        else if (!strcmp(a, "--build-dir") && i + 1 < argc) { i++; out->root = resolve(argv[i], root_buf, n) ? root_buf : argv[i]; }
        else if (!strcmp(a, "--list-settings")) out->list_settings = true;
        else if (!strcmp(a, "--build-romfs")) out->build_romfs = true;
        else if (!strcmp(a, "--set") && i + 1 < argc) i++;
        else if (!strcmp(a, "--prepare-shaders") && i + 1 < argc) out->prepare = argv[++i];
        else if (!strcmp(a, "--dump") && i + 1 < argc) { static char d[4096]; out->dump = nxglue_port__abs_path(argv[++i], d, sizeof d); }
        else if (!strcmp(a, "--data-root") && i + 1 < argc) { static char r[4096]; out->data_root = nxglue_port__abs_path(argv[++i], r, sizeof r); }
        else if (a[0] != '-') out->root = resolve(a, root_buf, n) ? root_buf : a;
    }
}

const char nxglue_port_usage[] =
    "usage: %s [options] [game folder]\n"
    "  --play               start the game (the default)\n"
    "  --fullscreen         start fullscreen (this run: the video.fullscreen setting)\n"
    "  --windowed           start in a window (this run)\n"
    "  --dump <dir>         the setup takes the game files from this folder\n"
    "  --data-root <dir>    keep saves, settings, caches and game files here (default: next to the program;\n"
    "                       NXGLUE_DATA_XDG=1 for ~/.local/share)\n"
    "  --build-dir <dir>    the game folder (exefs/, romfs/, the game code); default <data root>/extracted\n"
    "  --build-only         make the game files ready (the setup when needed), then exit\n"
    "  --set <key=value>    a setting for this run (--list-settings shows them)\n"
    "  --list-settings      print the settings and exit\n"
    "  --help, -h           this text\n";
