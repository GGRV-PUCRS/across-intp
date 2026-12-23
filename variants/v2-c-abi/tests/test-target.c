/*
 * test-target.c -- unit tests for target parsing and override propagation.
 *
 * Covers:
 *   - intp_parse_pid_list("1,2,3") -> 3 PIDs, correct values
 *   - intp_find_pids_by_comm(<own comm>) includes our own pid
 *   - nic_speed_bps_override flows through netp_resolve_speed
 *   - a target that does not exist, or that /proc hides, is refused (D34)
 *   - a process that a list names twice counts once (D34)
 *   - a cgroup is the processes of its whole subtree (D34)
 *   - the names of network interfaces and block devices (D34)
 */

#include "backend.h"
#include "intp.h"
#include "sandbox.h"

#include <errno.h>
#include <net/if.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define ASSERT(cond)                                                    \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr,                                             \
                    "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            return 1;                                                   \
        }                                                               \
    } while (0)

static int test_parse_pid_list(void)
{
    pid_t pids[INTP_MAX_PIDS];
    int n = intp_parse_pid_list("1,2,3", pids, INTP_MAX_PIDS);
    ASSERT(n == 3);
    ASSERT(pids[0] == 1);
    ASSERT(pids[1] == 2);
    ASSERT(pids[2] == 3);

    /* The output of pgrep, one per line, and a trailing comma. */
    ASSERT(intp_parse_pid_list("4\n5\n", pids, 8) == 2 && pids[1] == 5);
    ASSERT(intp_parse_pid_list("7,", pids, 8) == 1);

    /* A bad item refuses the list; this used to measure the 42 alone. */
    ASSERT(intp_parse_pid_list("42,abc", pids, 8) == 0);
    ASSERT(intp_parse_pid_list("42abc", pids, 8) == 0);
    ASSERT(intp_parse_pid_list("42.5", pids, 8) == 0);

    /* Zero/negative PIDs are rejected. */
    n = intp_parse_pid_list("0,1", pids, INTP_MAX_PIDS);
    ASSERT(n == 0);
    return 0;
}

/* Read /proc/self/comm so the test does not depend on "bash" being present. */
static int read_self_comm(char *buf, size_t buf_size)
{
    FILE *f = fopen("/proc/self/comm", "r");
    if (!f) return -1;
    if (!fgets(buf, (int)buf_size, f)) { fclose(f); return -1; }
    fclose(f);
    size_t n = strlen(buf);
    while (n && (buf[n-1] == '\n' || buf[n-1] == '\r')) buf[--n] = '\0';
    return 0;
}

static int test_find_pids_by_comm(void)
{
    char comm[64];
    if (read_self_comm(comm, sizeof(comm)) != 0 || !comm[0]) {
        printf("  SKIP find_pids_by_comm: /proc/self/comm unreadable\n");
        return 0;
    }
    pid_t pids[INTP_MAX_PIDS];
    int n = intp_find_pids_by_comm(comm, pids, INTP_MAX_PIDS);
    ASSERT(n >= 1);
    int found = 0;
    pid_t me = getpid();
    for (int i = 0; i < n; i++)
        if (pids[i] == me) { found = 1; break; }
    ASSERT(found);
    return 0;
}

static int test_nic_speed_override(void)
{
    intp_target_t tgt;
    memset(&tgt, 0, sizeof(tgt));
    tgt.nic_speed_bps_override = 10000000000L;   /* 10 Gb/s */
    intp_target_set(&tgt);

    int assumed = -1;
    long bps = netp_resolve_speed("eth0", &assumed);
    ASSERT(bps == 10000000000L);
    ASSERT(assumed == 0);

    /* Clearing the override should fall through to detection (and when the
     * named iface does not exist, to the DEFAULT_BPS assumed path). */
    memset(&tgt, 0, sizeof(tgt));
    intp_target_set(&tgt);
    assumed = -1;
    bps = netp_resolve_speed("__no_such_iface__", &assumed);
    ASSERT(bps > 0);
    ASSERT(assumed == 1);
    return 0;
}

/* The ID of a process that ended. */
static pid_t gone_pid(void)
{
    pid_t pid = fork();
    if (pid == 0) _exit(0);
    if (pid > 0) waitpid(pid, NULL, 0);
    return pid;
}

static int test_missing_target(void)
{
    static intp_target_t t;
    char  path[1024];
    pid_t ids[3] = { gone_pid(), getpid(), getppid() };
    ASSERT(ids[0] > 0);

    /* In a list, only the processes that exist are kept. */
    ASSERT(intp_target_set_processes(&t, ids, 1) == -ESRCH);
    ASSERT(intp_target_set_processes(&t, ids, 3) == 0);
    ASSERT(t.n_pids == 2 && t.pids[0] == getpid() && t.pids[1] == getppid());

    ASSERT(intp_target_set_cgroup(&t, "/nonexistent") == -ENOENT);
    ASSERT(intp_target_set_cgroup(&t, "/") == -ENOENT);     /* not a cgroup */
    memset(path, 'x', sizeof(path) - 1);
    path[0] = '/';
    path[sizeof(path) - 1] = '\0';
    ASSERT(intp_target_set_cgroup(&t, path) == -ENAMETOOLONG);
    return 0;
}

static pthread_barrier_t named;

static void *thread_id(void *arg)
{
    *(pid_t *)arg = (pid_t)syscall(SYS_gettid);
    pthread_barrier_wait(&named);           /* the ID is known */
    pthread_barrier_wait(&named);           /* the test is over */
    return NULL;
}

/* The same process three times, once by the ID of a thread. */
static int test_process_counts_once(void)
{
    static intp_target_t t;
    pid_t ids[3] = { getpid(), 0, getpid() };
    pthread_t th;
    pthread_barrier_init(&named, NULL, 2);
    ASSERT(pthread_create(&th, NULL, thread_id, &ids[1]) == 0);
    pthread_barrier_wait(&named);
    int rc = intp_target_set_processes(&t, ids, 3);
    pthread_barrier_wait(&named);
    pthread_join(th, NULL);
    pthread_barrier_destroy(&named);
    ASSERT(ids[1] != getpid());
    ASSERT(rc == 0 && t.n_pids == 1 && t.pids[0] == getpid());
    return 0;
}

/* ---- on simulated files ------------------------------------------------- */

/* The processes first, first + 1, ... in /proc and in the file of a cgroup. */
static void put_processes(const char *path, pid_t first, int n)
{
    FILE *f = fopen(path, "w");
    if (!f) abort();
    for (int i = 0; i < n; i++) {
        char p[64], text[96];
        fprintf(f, "%d\n", (int)first + i);
        snprintf(p, sizeof(p), "/proc/%d", (int)first + i);
        sandbox_mkdir(p);
        strcat(p, "/status");
        snprintf(text, sizeof(text), "Name:\tw\nTgid:\t%d\n", (int)first + i);
        sandbox_write(p, text);
    }
    fclose(f);
}

/* A parent slice and the cgroup of a container list no process of their own;
 * the whole host was measured then. */
static int test_cgroup(void)
{
    static intp_target_t t;
    ASSERT(sandbox_dir("/proc") == 0);
    sandbox_mkdir("/tmp/cg/a/b");
    put_processes("/tmp/cg/cgroup.procs", 0, 0);
    put_processes("/tmp/cg/a/cgroup.procs", 0, 0);
    put_processes("/tmp/cg/a/b/cgroup.procs", 0, 0);
    ASSERT(intp_target_set_cgroup(&t, "/tmp/cg") == -ESRCH);

    /* 300 processes: only the first 256 were measured. */
    put_processes("/tmp/cg/a/cgroup.procs", 1000, 20);
    put_processes("/tmp/cg/a/b/cgroup.procs", 2000, 280);
    ASSERT(intp_target_set_cgroup(&t, "/tmp/cg") == 0);
    ASSERT(t.n_pids == 300 && strcmp(t.cgroup_path, "/tmp/cg") == 0);

    put_processes("/tmp/cg/a/b/cgroup.procs", 2000, INTP_MAX_PIDS);
    ASSERT(intp_target_set_cgroup(&t, "/tmp/cg") == -E2BIG);
    return 0;
}

/* With the hidepid option, /proc lists only the processes of the user. */
static int test_hidden(void)
{
    static intp_target_t t;
    pid_t ids[2] = { getpid(), 0 };
    ASSERT(sandbox_dir("/proc") == 0);
    ASSERT(intp_target_set_processes(&t, ids, 1) == -EACCES);
    return 0;
}

static int test_names(void)
{
    char buf[IF_NAMESIZE];
    ASSERT(intp_iface_name("lo", buf) == buf && strcmp(buf, "lo") == 0);
    ASSERT(intp_iface_name("no-such-iface", buf) == NULL);
    ASSERT(intp_iface_name("lo-with-a-name-too-long", buf) == NULL);
    ASSERT(intp_iface_name("", buf) == NULL);

    ASSERT(sandbox_dir("/dev") == 0 && sandbox_dir("/sys/class") == 0);
    sandbox_mkdir("/sys/class/block/sda");
    sandbox_mkdir("/sys/class/block/dm-0");
    sandbox_mkdir("/sys/class/block/cciss!c0d0");
    sandbox_mkdir("/dev/mapper");
    sandbox_mkdir("/dev/cciss");
    sandbox_write("/dev/sda", "");
    sandbox_write("/dev/dm-0", "");
    sandbox_write("/dev/null", "");
    sandbox_write("/dev/cciss/c0d0", "");
    ASSERT(symlink("../dm-0", "/dev/mapper/vg-lv") == 0);
    ASSERT(strcmp(intp_disk_name("sda"), "sda") == 0);
    ASSERT(strcmp(intp_disk_name("/dev/sda"), "sda") == 0);
    ASSERT(strcmp(intp_disk_name("/dev/mapper/vg-lv"), "dm-0") == 0);
    ASSERT(strcmp(intp_disk_name("/dev/cciss/c0d0"), "cciss/c0d0") == 0);
    ASSERT(intp_disk_name("sdb") == NULL && intp_disk_name("/dev/sdb") == NULL);
    ASSERT(intp_disk_name("/dev/null") == NULL);
    ASSERT(intp_disk_name(".") == NULL && intp_disk_name("") == NULL);
    return 0;
}

int main(void)
{
    static const struct { const char *name; int (*fn)(void); } sim[] = {
        { "cgroup", test_cgroup },
        { "hidden process", test_hidden },
        { "names", test_names },
    };
    int skipped = 0;
    if (test_parse_pid_list()       != 0) return 1;
    if (test_find_pids_by_comm()    != 0) return 1;
    if (test_nic_speed_override()   != 0) return 1;
    if (test_missing_target()       != 0) return 1;
    if (test_process_counts_once()  != 0) return 1;
    for (int i = 0; i < 3; i++) {
        int rc = sandbox_run(sim[i].fn);
        if (rc == SANDBOX_SKIP) {
            skipped++;
        } else if (rc != 0) {
            fprintf(stderr, "FAIL test-target: %s\n", sim[i].name);
            return 1;
        }
    }
    printf("test-target: OK (pid-list, comm match, nic-speed override, missing "
           "target, repeated process%s)\n",
           skipped ? "; SKIP the simulated ones: no unprivileged namespaces"
                   : ", cgroup, hidden process, names");
    return 0;
}
