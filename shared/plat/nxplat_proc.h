// shared/plat/nxplat_proc.h: this process and child processes (nxplat.h). SPDX-License-Identifier: MIT
#pragma once
#include "nxplat.h"
typedef intptr_t NxplatProc;  // 0: none (POSIX: the pid; Windows: the process handle)
typedef struct {
    const char *log_path;      // stdout + stderr go here (NULL: discarded)
    bool append_log;           // else the log is truncated
    bool inherit_out;          // stdout + stderr stay this process's (log_path unused)
    bool keep_stderr;          // only stdout goes to the log; stderr stays this process's
    bool new_group;            // its own process group (POSIX; nxplat_proc_stop ends the group). Windows: always one job
    bool die_with_parent;      // stopped when this process dies (Linux PR_SET_PDEATHSIG; Windows: the job; else ignored)
    bool close_fds;            // the child keeps only stdin / stdout / stderr (+ the progress pipe)
    bool stdin_null;           // stdin from the null device (else inherited)
    unsigned long *no_cfg;     // Windows only: start with Control Flow Guard off; *no_cfg = 0 or the error (then started without)
} NxplatSpawn;
typedef struct { int code; int signal; } NxplatExit;  // signal != 0: ended by that signal (code 128 + signal)
NXPLAT_FN int nxplat_pid(void);
NXPLAT_FN int nxplat_random(void *p, size_t n);    // n <= 256 bytes of OS entropy; 0 ok
NXPLAT_FN bool nxplat_self_exe(char *buf, size_t size);        // the running executable's path
NXPLAT_FN char **nxplat_self_argv(void);                       // our own command line (NULL: not available)
NXPLAT_FN void nxplat_exec(char *const argv[]);                // replace this process (argv NULL: ourselves again); returns on failure
NXPLAT_FN NxplatProc nxplat_spawn(const char *const argv[], const NxplatSpawn *o);
NXPLAT_FN int nxplat_proc_wait(NxplatProc p, bool block, NxplatExit *e);  // 1 ended (*e set; handle released), 0 running, -1 error
NXPLAT_FN void nxplat_proc_stop(NxplatProc p, bool hard);     // ask (TERM) or force (KILL) the child (and its group)
// the progress pipe (winand P3): a named pipe this process reads and a child opens by name for writing (gamebuild
// --progress <name>). POSIX: a FIFO made in dir, made unique by pid and a counter; Windows: \\.\pipe\nxglue-<pid>-<n>
// (dir unused). The read end (-1 on failure), *name the name for the child. Before the child opens it, a wait times out
// (never "closed"); once the child has closed it, it reads as ended. nxplat_pipe_unname removes the name (POSIX) after close.
NXPLAT_FN intptr_t nxplat_pipe_named(const char *dir, char *name, size_t n);
NXPLAT_FN void nxplat_pipe_unname(const char *name);
// wait up to timeout_ms for data (1 readable or closed, 0 timeout, -1 error); read (bytes, 0 end, -1 error)
NXPLAT_FN int nxplat_pipe_wait(intptr_t fd, int timeout_ms);
NXPLAT_FN long nxplat_pipe_read(intptr_t fd, void *buf, size_t n);
NXPLAT_FN void nxplat_pipe_close(intptr_t fd);
#if NXPLAT_WIN
#include "nxplat_proc_win.h"
#else
#include "nxplat_proc_posix.h"
#endif
