/*
 * test-cgroup-counters.c -- the metrics that read the files of a cgroup:
 * what a value covers, and what happens when the counters start over or the
 * cgroup is created again.
 *
 * The target is a directory of the test with files in the format of the
 * kernel, all with the same count. Each metric reads 100 % at some number
 * of counts per second, so one loop checks them all.
 */

#include <sys/stat.h>

#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "backend.h"
#include "fake-files.h"
#include "intp-test.h"

static const char *const files[] = {
    "cpu.stat",    "io.stat",      "cpu.pressure", "memory.pressure",
    "io.pressure", "cgroup.procs", "cgroup.type",
};

#define N_FILES (sizeof(files) / sizeof(files[0]))

static char top[] = "/tmp/intp-cgroup-XXXXXX";
/* The path is as long as that of a target can be: in a cluster whose nodes are
 * containers, the names of these, of a pod and of a container are in it. */
static char cg[512], old[512];
#define FILE_LEN (sizeof(cg) + 32)
static unsigned long long count; /* in every file */
static int version1; /* cgroup v1 has the CPU time in a file of its own */

static void file_path(char *out, size_t size, const char *dir, size_t i)
{
    snprintf(out, size, "%s/%s", dir, files[i]);
}

static void write_files(const char *dir)
{
    for (size_t i = 0; i < N_FILES; i++) {
        char p[FILE_LEN];

        file_path(p, sizeof(p), dir, i);

        FILE *f = fopen(p, "w");

        if (!f) {
            INTP_EXPECT(0 && "cannot write a file of the test");
            return;
        }
        if (i == 0 && version1)
            fputs("nr_periods 0\nnr_throttled 0\n", f);
        else if (i == 0)
            fprintf(f,
                    "usage_usec %llu\nuser_usec 0\n"
                    "throttled_usec %llu\n",
                    count, count);
        else if (i == 1)
            fprintf(f, "8:0 rbytes=%llu wbytes=%llu rios=1 wios=1\n", count / 2,
                    count - count / 2);
        else if (i == 5)
            fprintf(f, "%d\n", (int)getpid());
        else if (i == 6)
            fputs("domain\n", f);
        else
            fprintf(f,
                    "some avg10=0.00 avg60=0.00 avg300=0.00 "
                    "total=%llu\nfull avg10=0.00 avg60=0.00 "
                    "avg300=0.00 total=0\n",
                    count);
        fclose(f);
    }
}

static void remove_files(const char *dir)
{
    for (size_t i = 0; i < N_FILES; i++) {
        char p[FILE_LEN];

        file_path(p, sizeof(p), dir, i);
        unlink(p);
    }
}

/* Fill cg with names of up to 200 characters, and make every directory of it
 * but the last one, which is the target. */
static void make_parents(void)
{
    size_t n = strlen(top);

    memcpy(cg, top, n);
    while (n < sizeof(cg) - 1) {
        size_t len = sizeof(cg) - 1 - n;

        len = len > 201 ? 201 : len;
        if (n > strlen(top)) INTP_EXPECT(mkdir(cg, 0755) == 0);
        cg[n] = '/';
        memset(cg + n + 1, 'a', len - 1);
        n += len;
    }
}

static void remove_parents(void)
{
    while (strlen(cg) > strlen(top)) {
        *strrchr(cg, '/') = '\0';
        INTP_EXPECT(rmdir(cg) == 0);
    }
}

static void make_cgroup(unsigned long long start)
{
    INTP_EXPECT(mkdir(cg, 0755) == 0);
    count = start;
    write_files(cg);
}

/* The target goes away, and another one comes in its place, as when a
 * service restarts. A file system may give a new directory the inode number
 * of one that was removed, which the kernel does not do for cgroups, so the
 * old one stays until then. */
static void take_away(void)
{
    INTP_EXPECT(rename(cg, old) == 0);
}

static void put_another(unsigned long long start)
{
    make_cgroup(start);
    remove_files(old);
    INTP_EXPECT(rmdir(old) == 0);
}

/* ---- the metrics -------------------------------------------------------- */

struct metric {
    const char *name;
    double full; /* counts per second that read 100 % */
    metric_t *m;
    bool other_share; /* its next sample has two values for 100 % */
};

static struct metric metrics[] = {
    {"blk", 5e6, NULL, false},      {"cpu", 0, NULL, false},
    {"schedlat", 1e6, NULL, false}, {"psi_mem", 1e6, NULL, false},
    {"psi_io", 1e6, NULL, false},   {"schedthr", 1e6, NULL, false},
};

#define N_METRICS (sizeof(metrics) / sizeof(metrics[0]))

static void open_metrics(void)
{
    target.cgroup_path = cg;
    target.disk_bw_max_bps_override = 5000000;
    intp_target_set(&target);

    metrics[1].full = 1e6 * procutil_online_cpus();
    for (size_t i = 0; i < N_METRICS; i++) {
        metric_t *m = metrics[i].m = metric(metrics[i].name);

        metric_select_backend(m);
        INTP_EXPECT_EQ(metric_init(m), 0);

        const char *id = m->active ? m->active->backend_id : "nothing";

        /* The backend that reads the directory, not another one. */
        if (strcmp(id, "cgroup") != 0 && strcmp(id, "cpu.stat") != 0 &&
            !strstr(id, "_cgroup"))
            INTP_FAIL_("%s is read by %s", metrics[i].name, id);
    }
}

static double read_one(const struct metric *m)
{
    metric_sample_t s;

    metric_read(m->m, &s);
    return s.status == METRIC_STATUS_UNAVAILABLE ? NAN : s.value;
}

/* When each metric last took its baseline, from right before to right after
 * the reading. */
static struct {
    double from, to;
} base[N_METRICS];

static void read_none(const char *why, int new_base)
{
    for (size_t m = 0; m < N_METRICS; m++) {
        double from = intp_now();
        double v = read_one(&metrics[m]);

        if (!isnan(v)) INTP_FAIL_("%s: %s reads %g", why, metrics[m].name, v);
        if (!new_base) continue;
        base[m].from = from;
        base[m].to = intp_now();
    }
}

/* Every metric shows `counts` over the time since its baseline, except one that
 * is now the share of something else. */
static void read_all(const char *why, unsigned long long counts)
{
    for (size_t m = 0; m < N_METRICS; m++) {
        double from = intp_now();
        double v = read_one(&metrics[m]);
        double to = intp_now();
        double all = (double)counts / metrics[m].full * 100.0;
        double lo = all / (to - base[m].from);
        double hi = all / (from - base[m].to);

        if (metrics[m].other_share
                ? !isnan(v)
                : isnan(v) || v < lo * 0.999 || v > hi * 1.001)
            INTP_FAIL_("%s: %s reads %g, not %g to %g", why, metrics[m].name, v,
                       lo, hi);
        metrics[m].other_share = false;
        base[m].from = from;
        base[m].to = to;
    }
}

static void share_of(double cpus)
{
    metrics[1].other_share = metrics[1].full != 1e6 * cpus;
    metrics[1].full = 1e6 * cpus;
}

/* cpu is a share of `cpus` from now on, as --cpu-norm=cgroup makes it. 0
 * removes the file. */
static void limit_cpu(double cpus)
{
    char p[FILE_LEN];
    FILE *f;

    snprintf(p, sizeof(p), "%s/cpu.max", cg);
    if (cpus <= 0) {
        unlink(p);
        return;
    }
    f = fopen(p, "w");
    INTP_EXPECT_NOT_NULL(f);
    if (!f) return;
    fprintf(f, "%.0f 100000\n", cpus * 100000);
    fclose(f);
    target.cpu_norm_cgroup = 1;
    intp_target_set(&target);
    share_of(cpus);
}

/* The CPUs that are online from now on. NULL: those of this machine. */
static void put_online(const char *list)
{
    if (list) put("/sys/devices/system/cpu/online", "%s\n", list);
    procutil_set_root(list ? root : "");
    share_of(procutil_online_cpus());
}

static void pass_ms(long ms)
{
    struct timespec t = {.tv_nsec = ms * 1000000};

    nanosleep(&t, NULL);
}

/* A cgroup v1 directory gives the CPU time in ns, and in another file. */
static void test_version1(void)
{
    unsigned long long before = count;
    double from = intp_now(), v, to;
    char p[FILE_LEN];
    FILE *f;

    snprintf(p, sizeof(p), "%s/cpuacct.usage", cg);
    version1 = 1;
    pass_ms(20);
    count += 1000;
    write_files(cg);
    f = fopen(p, "w");
    INTP_EXPECT_NOT_NULL(f);
    if (!f) return;
    fprintf(f, "%llu\n", count * 1000);
    fclose(f);
    v = read_one(&metrics[1]);
    to = intp_now();
    INTP_EXPECT(v >= (double)(count - before) / metrics[1].full * 100.0 /
                         (to - base[1].from) * 0.999);
    INTP_EXPECT(v <= (double)(count - before) / metrics[1].full * 100.0 /
                         (from - base[1].to) * 1.001);
    unlink(p);
}

/* A backend that follows threads says when all of them have ended, and one
 * that follows CPUs when these change, also without a cgroup. */
static int inits, cleanups, ended, broken;

static int thread_probe(void)
{
    return 0;
}

static int thread_init(void)
{
    inits++;
    ended = broken;
    return broken ? -1 : 0;
}

static void thread_cleanup(void)
{
    cleanups++;
}

static int thread_read(metric_sample_t *out, double sec)
{
    out->value = sec;
    out->status = METRIC_STATUS_OK;
    return ended ? METRIC_REOPEN : 0;
}

/* Of a cgroup without a CPU time that can be read, that of its processes or
 * of the host does not stand in for it. */
static void test_no_cpu_time(void)
{
    remove_files(cg);
    target.pids[0] = getpid();
    target.n_pids = 1;
    intp_target_set(&target);
    metric_cleanup(metrics[1].m);
    INTP_EXPECT(metric_select_backend(metrics[1].m) != 0);
    INTP_EXPECT(metrics[1].m->active == NULL);
    target.n_pids = 0;
    intp_target_set(&target);
    write_files(cg);
}

static void test_open_again(void)
{
    static backend_t b = {
        .backend_id = "thread",
        .probe = thread_probe,
        .init = thread_init,
        .read = thread_read,
        .cleanup = thread_cleanup,
    };
    metric_t m = {.metric_name = "test", .backends = {&b}, .n_backends = 1};
    metric_sample_t s;

    for (int of_cgroup = 0; of_cgroup < 2; of_cgroup++) {
        b.scope = of_cgroup ? "cgroup" : "system";
        ended = broken = 0;
        INTP_EXPECT_EQ(metric_select_backend(&m), 0);
        INTP_EXPECT_EQ(metric_init(&m), 0);
        INTP_EXPECT_EQ(m.base_cgroup != 0, of_cgroup);
        inits = cleanups = 0;
        (void)intp_was_reopened();
        metric_read(&m, &s);
        INTP_EXPECT(!isnan(s.value));
        INTP_EXPECT_EQ(inits, 0);
        INTP_EXPECT(!intp_was_reopened());
        pass_ms(20);
        ended = 1;
        metric_read(&m, &s);
        INTP_EXPECT(isnan(s.value) && s.status == METRIC_STATUS_UNAVAILABLE);
        INTP_EXPECT_EQ(inits, 1);
        INTP_EXPECT(intp_was_reopened() && !intp_was_reopened());
        metric_read(&m, &s);
        INTP_EXPECT_EQ(inits, 1);
        INTP_EXPECT(s.value < 0.02 && m.last == s.value);

        /* What cannot be opened is tried again at each sample. */
        ended = broken = 1;
        metric_read(&m, &s);
        INTP_EXPECT(isnan(s.value) && isnan(m.last));
        metric_read(&m, &s);
        INTP_EXPECT(isnan(s.value));
        INTP_EXPECT_EQ(inits, 3);
        INTP_EXPECT_EQ(cleanups, 3);
        broken = 0;
        metric_read(&m, &s);
        INTP_EXPECT(isnan(s.value));
        metric_read(&m, &s);
        INTP_EXPECT(!isnan(s.value));
        INTP_EXPECT_EQ(inits, 4);
    }
}

int main(void)
{
    INTP_TEST_BEGIN("test-cgroup-counters");

    if (!mkdtemp(top)) {
        INTP_EXPECT(0 && "mkdtemp failed");
        return INTP_TEST_END();
    }
    make_parents();
    snprintf(old, sizeof(old), "%s/old", top);
    make_cgroup(1000000);
    open_metrics();

    /* The first reading covers the time since the metric was opened. */
    for (size_t m = 0; m < N_METRICS; m++) (void)read_one(&metrics[m]);
    for (size_t m = 0; m < N_METRICS; m++) {
        base[m].from = intp_now();
        (void)read_one(&metrics[m]);
        base[m].to = intp_now();
    }

    pass_ms(20);
    count += 5000;
    write_files(cg);
    read_all("one interval", 5000);

    /* The value after a reading that failed covers its time too. */
    pass_ms(20);
    count += 5000;
    remove_files(cg);
    read_none("without its file", 0);
    pass_ms(20);
    count += 5000;
    write_files(cg);
    read_all("after a failed reading", 10000);

    /* The counters of the same cgroup start over, as when a controller is
     * turned off and on again. What they had counted is lost. */
    pass_ms(20);
    count = 3000;
    write_files(cg);
    read_none("counting from zero", 1);
    pass_ms(20);
    count += 4000;
    write_files(cg);
    read_all("after it counted from zero", 4000);

    /* The cgroup is another one. The count tells nothing when the new one
     * has already used more than the old one had. */
    pass_ms(20);
    take_away();
    put_another(9000000);
    read_none("in another cgroup", 1);
    pass_ms(20);
    count += 5000;
    write_files(cg);
    read_all("after another cgroup came", 5000);

    /* It is gone for a while. */
    take_away();
    read_none("without its cgroup", 0);
    pass_ms(20);
    put_another(40000000);
    read_none("back in another cgroup", 1);
    pass_ms(20);
    count += 5000;
    write_files(cg);
    read_all("after its cgroup came back", 5000);

    /* CPUs that go or come: no divisor is right for that sample. */
    static const char *const lists[] = {"0-3,8-1031", "0-2", NULL};

    INTP_EXPECT(mkdtemp(root) != NULL);
    for (size_t i = 0; i < 3; i++) {
        put_online(lists[i]);
        pass_ms(20);
        count += 1000;
        write_files(cg);
        read_all("with other CPUs", 1000);
        pass_ms(20);
        count += 1000;
        write_files(cg);
        read_all("with these CPUs", 1000);
    }
    remove_tree(root);

    /* The limit of the cgroup is the one that it has at the sample: a new
     * cgroup gets it after its directory, and it can change. */
    limit_cpu(0.5);
    pass_ms(20);
    count += 1000;
    write_files(cg);
    read_all("with a new limit", 1000);
    pass_ms(20);
    count += 1000;
    write_files(cg);
    read_all("with a limit", 1000);
    limit_cpu(0.25);
    pass_ms(20);
    count += 1000;
    write_files(cg);
    read_all("with a new, lower limit", 1000);
    pass_ms(20);
    count += 1000;
    write_files(cg);
    read_all("with a lower limit", 1000);

    test_version1();
    test_no_cpu_time();
    test_open_again();

    for (size_t m = 0; m < N_METRICS; m++) metric_cleanup(metrics[m].m);
    limit_cpu(0);

    remove_files(cg);
    INTP_EXPECT(rmdir(cg) == 0);
    remove_parents();
    return INTP_TEST_END();
}
