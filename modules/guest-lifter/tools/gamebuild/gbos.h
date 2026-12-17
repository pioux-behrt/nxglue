// tools/gamebuild/gbos.h: gamebuild's OS file (windows-android plan P3). Every process, lock, signal and file-system
// call of tools/gamebuild/gamebuild.c that is not plain C11 goes through here; one back end per OS family is linked
// with it: gbos_posix.c (Linux, Android, macOS) or gbos_win.c (Windows, mingw-w64 / UCRT). The tool links no library
// (it ships alone in the builder kit), so this is its own small layer, not shared/plat. SPDX-License-Identifier: MIT
//
// Paths are UTF-8 with '/' separators on every OS (Windows accepts '/'). Descriptors are C runtime int fds on every
// OS (Windows: _open_osfhandle for the progress pipe), so read / write / close stay plain calls in gamebuild.c.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <signal.h>
#include <fcntl.h>
#ifndef O_BINARY
#define O_BINARY 0  // (POSIX: no text mode; Windows: open() must not translate line ends)
#endif

typedef intptr_t GbosProc;  // a child (POSIX: the runner's pid; Windows: the process handle); 0 = none

// ---- this process
double gbos_now(void);                                // monotonic seconds
void gbos_sleep_ms(int ms);
long gbos_pid(void);
void gbos_self_exe(const char *argv0, char *out, size_t n);   // this executable's full path
const char *gbos_host_triple(void);                   // the zig target of this machine ("" = unknown)
const char *gbos_exe(void);                           // executable suffix: "" or ".exe"
const char *gbos_zig_pack(void);                      // the packed compiler's file name in a builder kit of this OS
void gbos_user_data(char *out, size_t n);             // the per-user data folder (no nxglue/ part), "" = none
// stop requests (SIGTERM / SIGINT / SIGHUP, the parent's death; Windows: console close / Ctrl-C / Ctrl-Break) set
// *flag; a broken progress pipe is an error from write, never a signal
void gbos_on_stop(volatile sig_atomic_t *flag);

// ---- machine facts
int gbos_ncores(void);
long gbos_mem_available_mb(void);                     // -1 unknown (Linux: gamebuild reads /proc/meminfo itself)
long gbos_free_mb(const char *path);                  // free space for this user at path, -1 unknown

// ---- files
bool gbos_realpath(const char *p, char *out, size_t n);  // absolute, existing, '/' separators
bool gbos_is_abs(const char *p);
int gbos_mkdir(const char *p);                        // mkdir 0755: 0 made, -1 (errno; EEXIST when there)
bool gbos_rename(const char *from, const char *to);   // replaces a file at `to` (POSIX rename)
bool gbos_link(const char *from, const char *to);     // a hard link
bool gbos_fsync(int fd);
bool gbos_can_run(const char *p);                     // an executable file
bool gbos_can_write(const char *dir);
void gbos_touch(const char *p);                       // mtime = now
bool gbos_stamp(const char *p, char *out, size_t n);  // file identity "dev:ino:size:mtime" (false: no such file)
// files under dir, depth first, symlinks not followed: cb(path, size, mtime_s, is_dir) for each file, and for each
// folder after its content (is_dir true); a false return stops the walk
typedef bool (*GbosWalkFn)(const char *path, unsigned long long size, double mtime, bool is_dir, void *ctx);
void gbos_walk(const char *dir, GbosWalkFn cb, void *ctx);

// ---- locks (whole-file advisory, as flock: a held lock changes kind in place on POSIX; Windows: unlock, then lock)
int gbos_lock_open(const char *path);                 // the lock file's fd (made if missing, not inherited), -1
enum { GBOS_LOCK_SH = 1, GBOS_LOCK_EX = 2, GBOS_LOCK_NB = 4 };
int gbos_lock(int fd, int how);                       // 0 held, -1 (errno EWOULDBLOCK: busy)

// ---- the progress pipe (CONTRACTS gamebuild: --progress <name>): a named pipe the caller made (POSIX FIFO path,
// Windows \\.\pipe\...), or a plain file (tests). The fd for write(), -1 when it can't be opened.
int gbos_progress_open(const char *name);

// ---- child processes. Each child runs in its own group (POSIX: under the --child runner, this same binary; Windows:
// its own job object) and dies with the tool, its own children included.
int gbos_child_main(int argc, char **argv);           // gamebuild --child <ppid> <log> -- argv... (POSIX)
GbosProc gbos_spawn(const char *self, char *const *argv, const char *log, const char *const *env);  // env: name, value pairs
int gbos_poll(GbosProc p);                            // -1 running, else its exit code (128 + signal); released
void gbos_stop(GbosProc p, bool hard);                // ask (the runner ends the group: TERM, KILL after 2 s) / force
void gbos_reap(GbosProc p);                           // wait for it; released
void gbos_capture(char *const *argv, char *out, size_t n);   // argv[0]'s stdout (stderr discarded), "" on failure
// the packed compiler into <dir> (dir/zig/...): the command that unpacks it (argv into buf, NULL-terminated)
void gbos_unpack_argv(const char *archive, const char *dir, char **argv, int max);
