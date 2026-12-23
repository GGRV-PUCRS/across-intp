/*
 * sandbox.h -- user, mount and network namespaces of a test's own, where it
 * can put files in place of those of /proc and /sys, and add network
 * interfaces, without root. Every case runs in a child of its own, because
 * the detection and the backends keep what they read first.
 */

#ifndef INTP_TEST_SANDBOX_H
#define INTP_TEST_SANDBOX_H

#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define SANDBOX_SKIP 77

static inline int sandbox_write(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    int rc = fputs(text, f) < 0 ? -1 : 0;
    return fclose(f) == 0 ? rc : -1;
}

/* An empty tmpfs on the directory `path`. */
static inline int sandbox_dir(const char *path)
{
    return mount("none", path, "tmpfs", 0, NULL);
}

/* `text` in place of what the file `path` has. */
static inline int sandbox_file(const char *path, const char *text)
{
    char tmp[] = "/tmp/file-XXXXXX";
    int fd = mkstemp(tmp);
    if (fd < 0) return -1;
    close(fd);
    if (sandbox_write(tmp, text) != 0) return -1;
    return mount(tmp, path, NULL, MS_BIND, NULL);
}

/* mkdir -p */
static inline void sandbox_mkdir(const char *path)
{
    char p[512];
    snprintf(p, sizeof(p), "%s", path);
    for (char *s = p + 1; (s = strchr(s, '/')) != NULL; s++) {
        *s = '\0';
        mkdir(p, 0755);
        *s = '/';
    }
    mkdir(p, 0755);
}

/* A process that only waits, and that ends with the case. `flags` are the
 * namespaces that it has of its own, as for unshare(2). */
static inline pid_t sandbox_process(int flags)
{
    int  ready[2];
    char c = 1;
    if (pipe(ready) != 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        c = unshare(flags) == 0;
        if (write(ready[1], &c, 1) == 1)
            for (;;) pause();
        _exit(1);
    }
    if (pid > 0 && (read(ready[0], &c, 1) != 1 || !c)) pid = -1;
    close(ready[0]);
    close(ready[1]);
    return pid;
}

/* 0, or -1 where the host does not allow it (a container, or Ubuntu's
 * restriction of unprivileged user namespaces). /tmp is private too. */
static inline int sandbox_enter(void)
{
    char uid[64], gid[64];
    snprintf(uid, sizeof(uid), "0 %u 1", (unsigned)getuid());
    snprintf(gid, sizeof(gid), "0 %u 1", (unsigned)getgid());
    if (unshare(CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWNET) != 0) return -1;
    if (sandbox_write("/proc/self/setgroups", "deny") != 0 ||
        sandbox_write("/proc/self/uid_map", uid) != 0 ||
        sandbox_write("/proc/self/gid_map", gid) != 0)
        return -1;
    if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) != 0) return -1;
    return sandbox_dir("/tmp");
}

/* Run one case in a sandbox. Returns what it returned, or SANDBOX_SKIP. */
static inline int sandbox_run(int (*fn)(void))
{
    int status;
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) return 1;
    if (pid == 0) {
        int rc = sandbox_enter() == 0 ? fn() : SANDBOX_SKIP;
        fflush(NULL);
        _exit(rc);
    }
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) return 1;
    return WEXITSTATUS(status);
}

#endif /* INTP_TEST_SANDBOX_H */
