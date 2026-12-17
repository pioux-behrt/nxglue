// shared/plat/nxplat_proc_posix.h: nxplat_proc.h on Linux, Android, macOS (was sys-host plat/linux.c + setup_run.c).
// SPDX-License-Identifier: MIT
#pragma once
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <string.h>
#include <sys/random.h>   // (getentropy: glibc, bionic, macOS)
#include <stdio.h>
#include <sys/stat.h>   // (mkfifo)
#include <sys/wait.h>
#include <unistd.h>
#if NXPLAT_LINUX || NXPLAT_ANDROID
#include <sys/prctl.h>
#endif
#if NXPLAT_MACOS
#include <mach-o/dyld.h>
#endif
extern char **environ;
NXPLAT_FN int nxplat_pid(void) { return (int)getpid(); }
NXPLAT_FN int nxplat_random(void *p, size_t n) { return getentropy(p, n); }
NXPLAT_FN bool nxplat_self_exe(char *buf, size_t size) {
#if NXPLAT_MACOS
    uint32_t n = (uint32_t)size;
    return _NSGetExecutablePath(buf, &n) == 0;
#else
    ssize_t n = readlink("/proc/self/exe", buf, size - 1);
    if (n <= 0) return false;
    buf[n] = 0;
    return true;
#endif
}
// (from /proc/self/cmdline, NUL-separated; one static copy)
NXPLAT_FN char **nxplat_self_argv(void) {
    static char buf[32768];
    static char *argv[256];
    int fd = open("/proc/self/cmdline", O_RDONLY);
    if (fd < 0) return NULL;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return NULL;
    buf[n] = 0;
    int k = 0;
    for (char *p = buf; p < buf + n && k < 255; p += strlen(p) + 1) argv[k++] = p;
    argv[k] = NULL;
    return argv;
}
NXPLAT_FN void nxplat_exec(char *const argv[]) {
    if (argv) { execv(argv[0], argv); return; }
    char path[4096];
    char **av = nxplat_self_argv();
    if (av && nxplat_self_exe(path, sizeof path)) execv(path, av);
}
// Two ways, as before the move: posix_spawn for a plain child (log + own group), fork + execv when the child needs the
// parent-death signal or closed descriptors.
NXPLAT_FN NxplatProc nxplat_spawn(const char *const argv[], const NxplatSpawn *o) {
    const char *log = o->log_path ? o->log_path : "/dev/null";
    int lflags = O_WRONLY | O_CREAT | (o->append_log ? O_APPEND : O_TRUNC);
    if (o->no_cfg) *o->no_cfg = 0;
    if (!o->die_with_parent && !o->close_fds && !o->stdin_null) {
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        if (!o->inherit_out) posix_spawn_file_actions_addopen(&fa, 1, log, lflags, 0644);
        if (!o->inherit_out && !o->keep_stderr) posix_spawn_file_actions_adddup2(&fa, 1, 2);
        posix_spawnattr_t at;
        posix_spawnattr_init(&at);
        if (o->new_group) { posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP); posix_spawnattr_setpgroup(&at, 0); }
        pid_t pid;
        int rc = posix_spawn(&pid, argv[0], &fa, &at, (char *const *)argv, environ);
        posix_spawnattr_destroy(&at);
        posix_spawn_file_actions_destroy(&fa);
        return rc ? 0 : (NxplatProc)pid;
    }
    pid_t pid = fork();
    if (pid == 0) {
        if (o->new_group) setpgid(0, 0);
#if NXPLAT_LINUX || NXPLAT_ANDROID
        if (o->die_with_parent) prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif
        int lf = o->inherit_out ? -1 : open(log, lflags, 0644);
        if (lf >= 0) { dup2(lf, 1); if (!o->keep_stderr) dup2(lf, 2); if (lf > 2) close(lf); }
        if (o->stdin_null) {
            int nul = open("/dev/null", O_RDONLY);
            if (nul >= 0) { dup2(nul, 0); if (nul > 2) close(nul); }
        }
        if (o->close_fds) for (int fd = 3; fd < 1024; fd++) close(fd);
        execv(argv[0], (char *const *)argv);
        _exit(4);
    }
    if (pid < 0) return 0;
    if (o->new_group) setpgid(pid, pid);
    return (NxplatProc)pid;
}
NXPLAT_FN int nxplat_proc_wait(NxplatProc p, bool block, NxplatExit *e) {
    int st = 0;
    pid_t r;
    while ((r = waitpid((pid_t)p, &st, block ? 0 : WNOHANG)) < 0 && errno == EINTR) {}
    if (r == 0) return 0;
    if (r < 0) return -1;
    if (e) {
        e->signal = WIFSIGNALED(st) ? WTERMSIG(st) : 0;
        e->code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + e->signal;
    }
    return 1;
}
// (a negative pid: the child's group, which it leads when started with new_group; else just the child)
NXPLAT_FN void nxplat_proc_stop(NxplatProc p, bool hard) {
    if (kill(-(pid_t)p, hard ? SIGKILL : SIGTERM) != 0) kill((pid_t)p, hard ? SIGKILL : SIGTERM);
}
NXPLAT_FN int nxplat_pipe_wait(intptr_t fd, int timeout_ms) {
    struct pollfd q = {(int)fd, POLLIN, 0};
    int r = poll(&q, 1, timeout_ms);
    return r > 0 ? 1 : r == 0 ? 0 : (errno == EINTR ? 0 : -1);
}
NXPLAT_FN long nxplat_pipe_read(intptr_t fd, void *buf, size_t n) { return (long)read((int)fd, buf, n); }
NXPLAT_FN void nxplat_pipe_close(intptr_t fd) { if (fd >= 0) close((int)fd); }
// A FIFO opened for reading without blocking. Linux (and Android) poll reports no hang-up on a FIFO that no writer has
// opened yet, so the wait times out until the child opens it; once its last writer closes, it reads as ended.
NXPLAT_FN intptr_t nxplat_pipe_named(const char *dir, char *name, size_t n) {
    static unsigned seq;
    for (int tries = 0; tries < 16; tries++) {
        snprintf(name, n, "%s/.progress-%d-%u", dir && *dir ? dir : "/tmp", (int)getpid(), seq++);
        if (mkfifo(name, 0600) != 0) {
            if (errno == EEXIST) continue;
            return -1;
        }
        int fd = open(name, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) { unlink(name); return -1; }
        return fd;
    }
    return -1;
}
NXPLAT_FN void nxplat_pipe_unname(const char *name) { if (name && *name) unlink(name); }
