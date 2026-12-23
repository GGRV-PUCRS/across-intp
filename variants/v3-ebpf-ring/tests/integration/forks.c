/*
 * forks.c -- a target that starts processes in the ways in which a profiler can
 * lose them (D35). It waits for SIGUSR1, so that the profiler attaches first,
 * then works for a second or two, and prints the CPU seconds that all of its
 * processes used.
 *
 *   threads  a process that starts after 20000 threads have come and gone
 *   leader   a process whose first thread ends before the one that works
 *   exec     a process in which another thread than the first calls exec()
 *   short    processes of 0.3 ms, one after another
 */

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static char *self;

static double cpu_sec(int who)
{
    struct rusage r;
    getrusage(who, &r);
    return (double)(r.ru_utime.tv_sec + r.ru_stime.tv_sec)
         + (double)(r.ru_utime.tv_usec + r.ru_stime.tv_usec) / 1e6;
}

static double now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* Not by the CPU time: to ask for it makes the kernel count what a process has
 * used so far, and the short ones would not be lost. */
static void work(double sec)
{
    double end = now_sec() + sec;
    while (now_sec() < end) continue;
}

static void *do_nothing(void *arg) { return arg; }

static void *do_work(void *arg)
{
    usleep(1000);
    work(1);
    return arg;
}

static void *do_exec(void *arg)
{
    execl(self, self, "work", (char *)NULL);
    _exit(1);
    return arg;
}

/* What the new process does. */
static void child(const char *mode)
{
    pthread_t t;
    if (strcmp(mode, "leader") == 0) {
        if (pthread_create(&t, NULL, do_work, NULL) != 0) _exit(1);
        pthread_exit(NULL);
    } else if (strcmp(mode, "exec") == 0) {
        if (pthread_create(&t, NULL, do_exec, NULL) != 0) _exit(1);
        for (;;) pause();
    }
    work(strcmp(mode, "short") == 0 ? 0.0003 : 1);
    _exit(0);
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    int n = strcmp(mode, "short") == 0 ? 3000 : 1, sig;
    sigset_t set;
    self = argv[0];
    if (strcmp(mode, "work") == 0) {        /* what "exec" runs */
        work(1);
        return 0;
    }
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    sigprocmask(SIG_BLOCK, &set, NULL);
    sigwait(&set, &sig);

    for (int i = 0; strcmp(mode, "threads") == 0 && i < 20000; i++) {
        pthread_t t;
        if (pthread_create(&t, NULL, do_nothing, NULL) != 0) return 1;
        pthread_join(t, NULL);
    }
    for (int i = 0; i < n; i++) {
        pid_t pid = fork();
        if (pid < 0) return 1;
        if (pid == 0) child(mode);
        waitpid(pid, NULL, 0);
    }
    while (wait(NULL) > 0) continue;
    printf("%.3f\n", cpu_sec(RUSAGE_SELF) + cpu_sec(RUSAGE_CHILDREN));
    return 0;
}
