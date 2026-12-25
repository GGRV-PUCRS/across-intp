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
 *   many     a process that starts while 9000 others wait
 *   relay    processes of 0.3 ms that each start the next one and end
 *   urgent   the same, and each takes the CPU away from whoever has it
 *
 * With "ended" it prints the ID of a process that has ended and that it does not
 * wait for. With "storm" it starts processes until it is stopped.
 */

#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define WAITING 9000
#define STACK   16384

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

static int do_wait(void *arg)
{
    (void)arg;
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    while (pause() < 0) continue;
    return 0;
}

/* No process is there to ask for the time of all of them. Before one that is
 * urgent starts the next one, it leaves the CPU to others for a moment. */
static int relay(int n, int urgent)
{
    const struct sched_param first = { .sched_priority = 1 };
    double *used = mmap(NULL, sizeof(*used), PROT_READ | PROT_WRITE,
                        MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (used == MAP_FAILED) return 1;
    if (urgent && sched_setscheduler(0, SCHED_FIFO, &first) != 0) return 1;
    while (n-- > 0) {
        work(0.0003);
        if (urgent) usleep(100);
        *used += cpu_sec(RUSAGE_SELF);
        pid_t pid = fork();
        if (pid != 0) _exit(pid < 0);
    }
    printf("%.3f\n", *used);
    return 0;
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
    const int urgent = strcmp(mode, "urgent") == 0;
    const int chain = urgent || strcmp(mode, "relay") == 0;
    int n = chain || strcmp(mode, "short") == 0 ? 3000 : 1;
    int waiting = 0, sig;
    sigset_t set;
    self = argv[0];
    if (strcmp(mode, "work") == 0) {        /* what "exec" runs */
        work(1);
        return 0;
    }
    if (strcmp(mode, "ended") == 0) {
        pid_t pid = fork();
        if (pid == 0) _exit(0);
        printf("%d\n", (int)pid);
        fflush(stdout);
        pause();
    }
    while (strcmp(mode, "storm") == 0) {
        if (fork() == 0) _exit(0);
        wait(NULL);
    }
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    sigprocmask(SIG_BLOCK, &set, NULL);
    sigwait(&set, &sig);
    if (chain) return relay(n, urgent);

    for (int i = 0; strcmp(mode, "threads") == 0 && i < 20000; i++) {
        pthread_t t;
        if (pthread_create(&t, NULL, do_nothing, NULL) != 0) return 1;
        pthread_join(t, NULL);
    }
    if (strcmp(mode, "many") == 0) {
        /* They share the memory of this one, so that they need little. */
        char *stacks = mmap(NULL, (size_t)WAITING * STACK, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (stacks == MAP_FAILED) return 1;
        setpgid(0, 0);
        while (waiting < WAITING &&
               clone(do_wait, stacks + (size_t)(waiting + 1) * STACK,
                     CLONE_VM | SIGCHLD, NULL) > 0)
            waiting++;
        signal(SIGTERM, SIG_IGN);           /* it is what ends the others */
        if (waiting < WAITING) fprintf(stderr, "only %d processes\n", waiting);
    }
    for (int i = 0; i < n; i++) {
        pid_t pid = fork();
        if (pid < 0) return 1;
        if (pid == 0) child(mode);
        waitpid(pid, NULL, 0);
    }
    if (waiting) kill(0, SIGTERM);
    while (wait(NULL) > 0) continue;
    printf("%.3f\n", cpu_sec(RUSAGE_SELF) + cpu_sec(RUSAGE_CHILDREN));
    return 0;
}
