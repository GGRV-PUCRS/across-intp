/*
 * intp-helper -- userspace daemon for IntP v1.1 hardware metrics.
 *
 * Owns the uncore IMC perf events and the resctrl mon_group, polls them
 * once per second, and writes the latest values atomically to
 * /tmp/intp-hw-data. The SystemTap script reads that file from a procfs
 * read probe (process context, RCU-safe).
 *
 * See DESIGN.md for the architecture and the rationale (why a separate
 * process is needed for kernel >= 5.15).
 *
 * Build: make
 * Usage: intp-helper <comm-pattern>
 *        e.g. intp-helper stress-ng
 *
 * Defaults (override via env):
 *   INTP_HELPER_DRAM_BW_MBPS  nominal DRAM bandwidth in MB/s (default 281600)
 *   INTP_HELPER_L3_SIZE_KB    L3 cache size in KB (default 46080)
 *   INTP_HELPER_IMC_PMU_TYPE  single uncore_imc PMU type (shortcut for
 *                             FIRST = LAST = value)
 *   INTP_HELPER_IMC_PMU_TYPE_FIRST  first PMU type in the IMC range
 *                             (overrides INTP_HELPER_IMC_PMU_TYPE)
 *   INTP_HELPER_IMC_PMU_TYPE_LAST   last PMU type in the IMC range
 *                             (defaults to FIRST when FIRST is set)
 *                             With none of the three set, the range is 73..80.
 *                             bench/ forwards intp-detect.sh's
 *                             INTP_IMC_PMU_TYPE_{FIRST,LAST}, same as v0.2.
 *   INTP_HELPER_INTERVAL_S    polling interval in seconds (default 1)
 *   INTP_HELPER_DATA_FILE     output path (default /tmp/intp-hw-data)
 */

#define _GNU_SOURCE

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <linux/perf_event.h>

/* ---- defaults (Xeon Gold 5412U, Sapphire Rapids) ---------------------- */

#define DEFAULT_DRAM_BW_MBPS 281600u   /* 8x DDR5-4800 */
#define DEFAULT_L3_SIZE_KB    46080u   /* 45 MB */
#define DEFAULT_INTERVAL_S        1
#define DEFAULT_DATA_FILE     "/tmp/intp-hw-data"

/* SPR uncore IMC (Xeon Gold 5412U testbed): 8 channels exposed as PMU types
 * 73..80 (uncore_imc_0..7; 81..84 are free-running pseudo-PMUs, skip).
 * Fallback configs, for kernels without events/cas_count_* aliases (the
 * Skylake-SP encoding): 0x0304 = UNC_M_CAS_COUNT.RD, 0x0c04 = .WR.
 * Defaults only; the range is overridable via INTP_HELPER_IMC_PMU_TYPE*. */
#define DEFAULT_IMC_TYPE_FIRST  73u
#define DEFAULT_IMC_TYPE_LAST   80u
#define IMC_CONFIG_RD       0x0304u
#define IMC_CONFIG_WR       0x0c04u
#define IMC_CACHE_LINE_BYTES    64u
#define IMC_MAX_TYPES           64u
#define IMC_MAX_CPUS_PER_PMU    8u
#define IMC_MAX_EVENTS         (IMC_MAX_TYPES * 4u * IMC_MAX_CPUS_PER_PMU)

#define RESCTRL_ROOT     "/sys/fs/resctrl"

/* ---- globals (signal-handling only) ----------------------------------- */

static volatile sig_atomic_t shutdown_requested = 0;

static void on_signal(int sig) { (void)sig; shutdown_requested = 1; }

/* ---- log helpers ------------------------------------------------------ */

static void logf_(const char *level, const char *fmt, va_list ap) {
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	fprintf(stderr, "[%02d:%02d:%02d] %s: ", tm.tm_hour, tm.tm_min, tm.tm_sec, level);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
}

static void log_info(const char *fmt, ...) {
	va_list ap; va_start(ap, fmt); logf_("info", fmt, ap); va_end(ap);
}

static void log_warn(const char *fmt, ...) {
	va_list ap; va_start(ap, fmt); logf_("warn", fmt, ap); va_end(ap);
}

/* ---- env helpers ------------------------------------------------------ */

static unsigned long getenv_ul(const char *name, unsigned long fallback) {
	const char *s = getenv(name);
	if (!s || !*s) return fallback;
	char *end;
	errno = 0;
	unsigned long v = strtoul(s, &end, 0);
	if (errno || *end) {
		log_warn("ignoring invalid %s=%s", name, s);
		return fallback;
	}
	return v;
}

/* ---- file I/O helpers ------------------------------------------------- */

/* Read up to len-1 bytes from path; null-terminate. Returns bytes read,
 * or -1 on error (errno set). */
static ssize_t read_file(const char *path, char *buf, size_t len) {
	int fd = open(path, O_RDONLY);
	if (fd < 0) return -1;
	ssize_t n = read(fd, buf, len - 1);
	int saved = errno;
	close(fd);
	if (n < 0) { errno = saved; return -1; }
	buf[n] = '\0';
	return n;
}

/* Append a string to a file (used for resctrl tasks). */
static int append_file(const char *path, const char *data, size_t len) {
	int fd = open(path, O_WRONLY | O_APPEND);
	if (fd < 0) return -1;
	ssize_t n = write(fd, data, len);
	int saved = errno;
	close(fd);
	if (n != (ssize_t)len) { errno = saved; return -1; }
	return 0;
}

/* Atomic file replace: write to <path>.tmp.<pid>, then rename. */
static int atomic_replace(const char *path, const char *data, size_t len) {
	char tmp[512];
	snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) return -1;
	ssize_t n = write(fd, data, len);
	int saved = errno;
	if (close(fd) < 0 && n >= 0) { saved = errno; n = -1; }
	if (n != (ssize_t)len) { unlink(tmp); errno = saved; return -1; }
	if (rename(tmp, path) < 0) { saved = errno; unlink(tmp); errno = saved; return -1; }
	return 0;
}

/* ---- perf_event_open wrapper ------------------------------------------ */

static long perf_event_open(struct perf_event_attr *attr, pid_t pid, int cpu,
                            int group_fd, unsigned long flags) {
	return syscall(SYS_perf_event_open, attr, pid, cpu, group_fd, flags);
}

/* ---- IMC perf events -------------------------------------------------- */

/* The CAS_COUNT encoding comes from the kernel's events/cas_count_* aliases
 * of each PMU, resolved through its format/ directory, as in v2/v2.1
 * (DECISIONS.md D25). The fixed Skylake-SP encoding (event 0x04, umask
 * 0x03/0x0c) matches those aliases on SNB-EP through Skylake-SP only: on
 * Sapphire Rapids it counts one of the two DDR5 sub-channels, on Ice Lake-SP
 * it misses writes. It stays as the fallback for kernels without aliases.
 * Each event is opened on every CPU of the PMU's cpumask (one per socket or
 * die): a PMU opened on CPU 0 alone counts the first socket only. */

struct imc_alias {
	uint64_t config[3];      /* attr.config, attr.config1, attr.config2 */
	double   bytes_per_count; /* from events/<name>.scale x .unit, or 0 */
};

#define IMC_ALIAS_OK       0
#define IMC_ALIAS_ABSENT   1
#define IMC_ALIAS_BAD    (-1)

/* Read a small sysfs text file, surrounding whitespace stripped. Returns 0,
 * or -1 with errno ENOENT when absent, EINVAL when empty or too long. */
static int read_sysfs_text(const char *path, char *buf, size_t len) {
	FILE *f = fopen(path, "r");
	if (!f) return -1;
	size_t n = fread(buf, 1, len - 1, f);
	int more = fgetc(f) != EOF;
	fclose(f);
	buf[n] = '\0';
	while (n > 0 && isspace((unsigned char)buf[n - 1]))
		buf[--n] = '\0';
	size_t lead = strspn(buf, " \t\n");
	if (lead)
		memmove(buf, buf + lead, n - lead + 1);
	if (more || !buf[0]) {
		errno = EINVAL;
		return -1;
	}
	return 0;
}

static char *trim(char *s) {
	while (isspace((unsigned char)*s)) s++;
	size_t n = strlen(s);
	while (n > 0 && isspace((unsigned char)s[n - 1]))
		s[--n] = '\0';
	return s;
}

/* "0x"-prefixed hex or decimal; rejects signs, "?" and trailing text. */
static int parse_term_value(const char *s, uint64_t *v) {
	int base = 10;
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		base = 16;
		s += 2;
	}
	size_t len = strlen(s);
	if (len == 0 || strspn(s, base == 16 ? "0123456789abcdefABCDEF"
	                                     : "0123456789") != len)
		return -1;
	char *end;
	errno = 0;
	unsigned long long x = strtoull(s, &end, base);
	if (errno || *end) return -1;
	*v = (uint64_t)x;
	return 0;
}

static int config_word(const char *name, size_t len) {
	if (len == 6 && strncmp(name, "config", 6) == 0)  return 0;
	if (len == 7 && strncmp(name, "config1", 7) == 0) return 1;
	if (len == 7 && strncmp(name, "config2", 7) == 0) return 2;
	return -1;
}

/* Place value into the bit ranges of a format/ entry ("config:0-7",
 * "config1:8-15,32-35"), low value bits first, as perf does. */
static int format_place(const char *spec, uint64_t value, uint64_t config[3]) {
	const char *colon = strchr(spec, ':');
	if (!colon) return -1;
	int word = config_word(spec, (size_t)(colon - spec));
	if (word < 0) return -1;
	const char *p = colon + 1;
	unsigned k = 0;
	uint64_t bits = 0;
	do {
		char *end;
		if (!isdigit((unsigned char)*p)) return -1;
		unsigned long lo = strtoul(p, &end, 10), hi = lo;
		if (*end == '-') {
			if (!isdigit((unsigned char)end[1])) return -1;
			hi = strtoul(end + 1, &end, 10);
		}
		if (lo > 63 || hi > 63 || lo > hi) return -1;
		for (unsigned long b = lo; b <= hi; b++, k++)
			if (k < 64 && ((value >> k) & 1))
				bits |= 1ULL << b;
		p = end;
		if (*p == ',')
			p++;
		else if (*p)
			return -1;
	} while (*p);
	if (k < 64 && (value >> k) != 0) return -1;
	config[word] |= bits;
	return 0;
}

/* Bytes per count from events/<name>.scale and .unit, or 0. */
static double alias_bytes_per_count(const char *pmu_dir, const char *name) {
	static const struct { const char *unit; double bytes; } units[] = {
		{ "B", 1.0 }, { "Bytes", 1.0 }, { "bytes", 1.0 },
		{ "KiB", 1024.0 }, { "MiB", 1048576.0 }, { "GiB", 1073741824.0 },
		{ "kB", 1e3 }, { "KB", 1e3 }, { "MB", 1e6 }, { "GB", 1e9 },
	};
	char path[512], scale_s[64], unit_s[32];
	if ((size_t)snprintf(path, sizeof(path), "%s/events/%s.scale",
	                     pmu_dir, name) >= sizeof(path) ||
	    read_sysfs_text(path, scale_s, sizeof(scale_s)) != 0)
		return 0.0;
	if ((size_t)snprintf(path, sizeof(path), "%s/events/%s.unit",
	                     pmu_dir, name) >= sizeof(path) ||
	    read_sysfs_text(path, unit_s, sizeof(unit_s)) != 0)
		return 0.0;
	char *end;
	double scale = strtod(scale_s, &end);
	if (*end || !isfinite(scale) || scale <= 0.0) return 0.0;
	for (size_t i = 0; i < sizeof(units) / sizeof(units[0]); i++)
		if (strcmp(unit_s, units[i].unit) == 0) {
			double b = scale * units[i].bytes;
			return isfinite(b) ? b : 0.0;
		}
	return 0.0;
}

static int imc_resolve_alias(const char *pmu_dir, const char *name,
                             struct imc_alias *out) {
	char path[512], text[512], spec[128];
	memset(out, 0, sizeof(*out));
	if ((size_t)snprintf(path, sizeof(path), "%s/events/%s",
	                     pmu_dir, name) >= sizeof(path))
		return IMC_ALIAS_BAD;
	if (read_sysfs_text(path, text, sizeof(text)) != 0)
		return errno == ENOENT ? IMC_ALIAS_ABSENT : IMC_ALIAS_BAD;
	int n_terms = 0;
	char *save = NULL;
	for (char *tok = strtok_r(text, ",", &save); tok;
	     tok = strtok_r(NULL, ",", &save)) {
		char *eq = strchr(tok, '=');
		uint64_t v = 1;    /* a bare "field" term sets it to 1 */
		if (eq) {
			*eq = '\0';
			if (parse_term_value(trim(eq + 1), &v) != 0)
				return IMC_ALIAS_BAD;
		}
		char *field = trim(tok);
		size_t len = strlen(field);
		if (len == 0 || strspn(field, "abcdefghijklmnopqrstuvwxyz"
		                              "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
		                              "0123456789_") != len)
			return IMC_ALIAS_BAD;
		if ((size_t)snprintf(path, sizeof(path), "%s/format/%s",
		                     pmu_dir, field) >= sizeof(path))
			return IMC_ALIAS_BAD;
		if (read_sysfs_text(path, spec, sizeof(spec)) == 0) {
			if (format_place(spec, v, out->config) != 0)
				return IMC_ALIAS_BAD;
		} else {
			/* raw config/config1/config2 terms without a format/ entry */
			int w = config_word(field, len);
			if (errno != ENOENT || w < 0) return IMC_ALIAS_BAD;
			out->config[w] |= v;
		}
		n_terms++;
	}
	if (n_terms == 0) return IMC_ALIAS_BAD;
	out->bytes_per_count = alias_bytes_per_count(pmu_dir, name);
	return IMC_ALIAS_OK;
}

/* Resolve names[0..n) into ev[]: OK when all resolve, ABSENT when none
 * exists, BAD when any is malformed or only some exist. */
static int imc_resolve_set(const char *pmu_dir, const char *const *names,
                           int n, struct imc_alias *ev) {
	int ok = 0, absent = 0;
	for (int i = 0; i < n; i++) {
		int rc = imc_resolve_alias(pmu_dir, names[i], &ev[i]);
		if (rc == IMC_ALIAS_OK) ok++;
		else if (rc == IMC_ALIAS_ABSENT) absent++;
	}
	if (ok == n) return IMC_ALIAS_OK;
	if (absent == n) return IMC_ALIAS_ABSENT;
	return IMC_ALIAS_BAD;
}

static int imc_has_cas_alias(const char *pmu_dir) {
	char path[512];
	if ((size_t)snprintf(path, sizeof(path), "%s/events", pmu_dir) >= sizeof(path))
		return 0;
	DIR *d = opendir(path);
	if (!d) return 0;
	struct dirent *e;
	int found = 0;
	while (!found && (e = readdir(d)) != NULL)
		found = strncmp(e->d_name, "cas_count", 9) == 0;
	closedir(d);
	return found;
}

/* CAS_COUNT read/write configs of one IMC PMU: cas_count_{read,write}
 * (SNB-EP .. SPR/EMR, 2 events), else cas_count_{read,write}_sch{0,1}
 * (GNR/SRF, 4 events), else no cas_count* alias at all: the fixed
 * Skylake-SP encoding (*fixed = 1). Returns the event count, or -1 when a
 * set is incomplete or malformed, the scales disagree, or the PMU has
 * cas_count* aliases of another scheme. */
static int imc_pmu_events(const char *pmu_dir, struct imc_alias ev[4],
                          double *bytes_per_count, int *fixed) {
	static const char *const pair[] = { "cas_count_read", "cas_count_write" };
	static const char *const sch[] = {
		"cas_count_read_sch0", "cas_count_read_sch1",
		"cas_count_write_sch0", "cas_count_write_sch1",
	};
	int n = 2;
	int rc = imc_resolve_set(pmu_dir, pair, 2, ev);
	if (rc == IMC_ALIAS_ABSENT) {
		n = 4;
		rc = imc_resolve_set(pmu_dir, sch, 4, ev);
	}
	*fixed = 0;
	if (rc == IMC_ALIAS_ABSENT) {
		if (imc_has_cas_alias(pmu_dir)) return -1;
		memset(ev, 0, 2 * sizeof(ev[0]));
		ev[0].config[0] = IMC_CONFIG_RD;
		ev[1].config[0] = IMC_CONFIG_WR;
		*bytes_per_count = IMC_CACHE_LINE_BYTES;
		*fixed = 1;
		return 2;
	}
	if (rc != IMC_ALIAS_OK) return -1;
	double b0 = 0.0;
	for (int i = 0; i < n; i++) {
		double b = ev[i].bytes_per_count > 0.0 ? ev[i].bytes_per_count
		                                      : IMC_CACHE_LINE_BYTES;
		if (i == 0)
			b0 = b;
		else if (b - b0 > 1e-9 * b0 || b0 - b > 1e-9 * b0)
			return -1;
	}
	*bytes_per_count = b0;
	return n;
}

/* sysfs directory of the PMU whose type is `type`, or -1. Free-running
 * pseudo PMUs are skipped: their event encoding differs. */
static int imc_pmu_dir(unsigned type, char *dir, size_t len) {
	DIR *d = opendir("/sys/bus/event_source/devices");
	if (!d) return -1;
	struct dirent *e;
	int found = -1;
	while (found < 0 && (e = readdir(d)) != NULL) {
		if (e->d_name[0] == '.' || strstr(e->d_name, "free_running"))
			continue;
		char path[512], buf[32];
		snprintf(path, sizeof(path), "/sys/bus/event_source/devices/%s/type",
		         e->d_name);
		if (read_sysfs_text(path, buf, sizeof(buf)) != 0) continue;
		if (strtoul(buf, NULL, 10) != type) continue;
		if ((size_t)snprintf(dir, len, "/sys/bus/event_source/devices/%s",
		                     e->d_name) < len)
			found = 0;
	}
	closedir(d);
	return found;
}

/* CPUs in <pmu_dir>/cpumask (one per socket or die); CPU 0 if missing. */
static int imc_pmu_cpus(const char *pmu_dir, int *cpus, int max) {
	char path[528], buf[1024]; /* pmu_dir (< 512) + "/cpumask" */
	int n = 0;
	snprintf(path, sizeof(path), "%s/cpumask", pmu_dir);
	if (read_sysfs_text(path, buf, sizeof(buf)) == 0) {
		const char *p = buf;
		while (*p && n < max) {
			char *end;
			long a = strtol(p, &end, 10);
			if (end == p) break;
			long b = a;
			if (*end == '-') b = strtol(end + 1, &end, 10);
			for (long c = a; c <= b && n < max; c++) cpus[n++] = (int)c;
			p = end;
			if (*p == ',') p++;
		}
	}
	if (n == 0) cpus[n++] = 0;
	return n;
}

struct imc_events {
	int fds[IMC_MAX_EVENTS];
	int count;
	unsigned type_first;
	unsigned type_last;
	double bytes_per_count;  /* common to every opened event */
	int fixed;               /* some PMU used the fixed Skylake-SP encoding */
};

static int imc_open_one(int type, const uint64_t config[3], int cpu) {
	struct perf_event_attr pe;
	memset(&pe, 0, sizeof(pe));
	pe.type = type;
	pe.size = sizeof(pe);
	pe.config = config[0];
	pe.config1 = config[1];
	pe.config2 = config[2];
	pe.disabled = 0;
	pe.inherit = 0;
	return (int)perf_event_open(&pe, -1, cpu, -1, 0);
}

static void imc_close_all(struct imc_events *ev) {
	for (int i = 0; i < ev->count; i++) close(ev->fds[i]);
	ev->count = 0;
}

static int imc_open_all(struct imc_events *ev) {
	ev->count = 0;
	ev->bytes_per_count = 0.0;
	ev->fixed = 0;
	for (unsigned t = ev->type_first;
	     t <= ev->type_last && t < ev->type_first + IMC_MAX_TYPES; t++) {
		char dir[512];
		struct imc_alias al[4];
		double bpc;
		int fixed;
		if (imc_pmu_dir(t, dir, sizeof(dir)) != 0) continue;
		int n_ev = imc_pmu_events(dir, al, &bpc, &fixed);
		if (n_ev < 0 ||
		    (ev->bytes_per_count > 0.0 &&
		     (bpc - ev->bytes_per_count > 1e-9 * bpc ||
		      ev->bytes_per_count - bpc > 1e-9 * bpc))) {
			/* Unusable aliases, or PMUs that disagree on bytes per
			 * count: counting them with a guessed encoding would
			 * report a wrong mbw, so report none. */
			log_warn("IMC PMU type %u (%s): unusable cas_count aliases; "
			         "mbw will report 0", t, dir);
			imc_close_all(ev);
			return -1;
		}
		ev->bytes_per_count = bpc;
		ev->fixed |= fixed;
		int cpus[IMC_MAX_CPUS_PER_PMU];
		int n_cpus = imc_pmu_cpus(dir, cpus, IMC_MAX_CPUS_PER_PMU);
		for (int i = 0; i < n_ev * n_cpus && ev->count < (int)IMC_MAX_EVENTS; i++) {
			int fd = imc_open_one((int)t, al[i % n_ev].config,
			                      cpus[i / n_ev]);
			if (fd >= 0) ev->fds[ev->count++] = fd;
		}
	}
	if (ev->count == 0) {
		log_warn("no IMC events opened (uncore types %u..%u unavailable); "
		         "mbw will report 0", ev->type_first, ev->type_last);
		return -1;
	}
	log_info("opened %d uncore IMC events (types %u..%u, %s encoding, "
	         "%.0f B/count)", ev->count, ev->type_first, ev->type_last,
	         ev->fixed ? "fixed Skylake-SP" : "sysfs alias",
	         ev->bytes_per_count);
	return 0;
}

static uint64_t imc_read_sum_cas(const struct imc_events *ev) {
	uint64_t total = 0;
	for (int i = 0; i < ev->count; i++) {
		uint64_t v = 0;
		ssize_t n = read(ev->fds[i], &v, sizeof(v));
		if (n == sizeof(v)) total += v;
	}
	return total;
}

/* ---- resctrl mon_group ------------------------------------------------ */

struct resctrl_state {
	char mon_group[256];     /* /sys/fs/resctrl/mon_groups/intp-<pid> */
	char tasks_path[320];
	char *occ_paths[64];     /* paths to mon_data/mon_L3_<dom>/llc_occupancy */
	int  occ_count;
	int  enabled;
};

/* Find every llc_occupancy file under mon_group/mon_data/. */
static void resctrl_collect_occ_paths(struct resctrl_state *st) {
	char dir[320];
	snprintf(dir, sizeof(dir), "%s/mon_data", st->mon_group);
	DIR *d = opendir(dir);
	if (!d) return;
	struct dirent *e;
	while ((e = readdir(d)) && st->occ_count < (int)(sizeof(st->occ_paths)/sizeof(st->occ_paths[0]))) {
		if (strncmp(e->d_name, "mon_L3_", 7) != 0) continue;
		char p[512];
		snprintf(p, sizeof(p), "%s/%s/llc_occupancy", dir, e->d_name);
		if (access(p, R_OK) == 0) {
			st->occ_paths[st->occ_count++] = strdup(p);
		}
	}
	closedir(d);
}

static int resctrl_setup(struct resctrl_state *st) {
	memset(st, 0, sizeof(*st));

	/* Probe for resctrl. */
	if (access(RESCTRL_ROOT "/info/L3_MON", R_OK) < 0) {
		log_warn("resctrl L3_MON not available; llcocc will report 0");
		return -1;
	}

	snprintf(st->mon_group, sizeof(st->mon_group),
	         "%s/mon_groups/intp-%d", RESCTRL_ROOT, (int)getpid());

	if (mkdir(st->mon_group, 0755) < 0 && errno != EEXIST) {
		log_warn("mkdir(%s) failed: %s; llcocc will report 0",
		         st->mon_group, strerror(errno));
		st->mon_group[0] = '\0';
		return -1;
	}

	snprintf(st->tasks_path, sizeof(st->tasks_path), "%s/tasks", st->mon_group);
	resctrl_collect_occ_paths(st);

	if (st->occ_count == 0) {
		log_warn("no llc_occupancy files found under %s/mon_data; "
		         "llcocc will report 0", st->mon_group);
		rmdir(st->mon_group);
		st->mon_group[0] = '\0';
		return -1;
	}

	st->enabled = 1;
	log_info("resctrl mon_group=%s with %d L3 domain(s)",
	         st->mon_group, st->occ_count);
	return 0;
}

static void resctrl_add_pid(const struct resctrl_state *st, pid_t pid) {
	if (!st->enabled) return;
	char buf[32];
	int n = snprintf(buf, sizeof(buf), "%d\n", (int)pid);
	if (append_file(st->tasks_path, buf, (size_t)n) < 0) {
		/* PID may have died between scan and add: ESRCH is normal. */
		if (errno != ESRCH && errno != EINVAL) {
			log_warn("add pid %d to mon_group: %s", (int)pid, strerror(errno));
		}
	}
}

static uint64_t resctrl_read_occ_bytes(const struct resctrl_state *st) {
	if (!st->enabled) return 0;
	uint64_t total = 0;
	char buf[64];
	for (int i = 0; i < st->occ_count; i++) {
		if (read_file(st->occ_paths[i], buf, sizeof(buf)) <= 0) continue;
		errno = 0;
		uint64_t v = strtoull(buf, NULL, 10);
		if (!errno) total += v;
	}
	return total;
}

static void resctrl_cleanup(struct resctrl_state *st) {
	for (int i = 0; i < st->occ_count; i++) {
		free(st->occ_paths[i]);
	}
	st->occ_count = 0;
	if (st->mon_group[0]) {
		if (rmdir(st->mon_group) < 0 && errno != ENOENT) {
			log_warn("rmdir(%s): %s", st->mon_group, strerror(errno));
		}
		st->mon_group[0] = '\0';
	}
	st->enabled = 0;
}

/* ---- /proc scanner ---------------------------------------------------- */

struct pidset {
	pid_t *pids;
	int    size;
	int    cap;
};

static void pidset_init(struct pidset *s) { s->pids = NULL; s->size = 0; s->cap = 0; }
static void pidset_free(struct pidset *s) { free(s->pids); pidset_init(s); }
static void pidset_clear(struct pidset *s) { s->size = 0; }

static int pidset_push(struct pidset *s, pid_t p) {
	if (s->size >= s->cap) {
		int nc = s->cap ? s->cap * 2 : 32;
		pid_t *np = realloc(s->pids, nc * sizeof(pid_t));
		if (!np) return -1;
		s->pids = np; s->cap = nc;
	}
	s->pids[s->size++] = p;
	return 0;
}

static int pid_cmp(const void *a, const void *b) {
	pid_t x = *(const pid_t *)a, y = *(const pid_t *)b;
	return (x < y) ? -1 : (x > y);
}

static void pidset_sort(struct pidset *s) {
	qsort(s->pids, s->size, sizeof(pid_t), pid_cmp);
}

static int pidset_contains(const struct pidset *s, pid_t p) {
	int lo = 0, hi = s->size - 1;
	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		if (s->pids[mid] == p) return 1;
		if (s->pids[mid] < p) lo = mid + 1;
		else hi = mid - 1;
	}
	return 0;
}

/* Read /proc/<pid>/comm; strip trailing newline. */
static int read_pid_comm(pid_t pid, char *out, size_t outlen) {
	char path[64];
	snprintf(path, sizeof(path), "/proc/%d/comm", (int)pid);
	ssize_t n = read_file(path, out, outlen);
	if (n <= 0) return -1;
	if (out[n - 1] == '\n') out[n - 1] = '\0';
	return 0;
}

/* Walk /proc, fill `out` with PIDs whose comm contains `pattern`. */
static int scan_proc(const char *pattern, struct pidset *out) {
	pidset_clear(out);
	DIR *d = opendir("/proc");
	if (!d) return -1;
	struct dirent *e;
	char comm[32];
	while ((e = readdir(d)) != NULL) {
		if (!isdigit((unsigned char)e->d_name[0])) continue;
		pid_t pid = (pid_t)strtoul(e->d_name, NULL, 10);
		if (pid <= 0) continue;
		if (read_pid_comm(pid, comm, sizeof(comm)) < 0) continue;
		if (strstr(comm, pattern) == NULL) continue;
		pidset_push(out, pid);
	}
	closedir(d);
	pidset_sort(out);
	return 0;
}

/* ---- main loop -------------------------------------------------------- */

struct config {
	const char  *pattern;
	const char  *data_file;
	unsigned long dram_bw_mbps;
	unsigned long l3_size_kb;
	unsigned int  interval_s;
	unsigned int  imc_first;
	unsigned int  imc_last;
};

static void usage(const char *argv0) {
	fprintf(stderr,
	        "Usage: %s <comm-pattern>\n"
	        "  Polls uncore IMC and resctrl mon_group every %ds, writing\n"
	        "  values to %s.\n\n"
	        "Env:\n"
	        "  INTP_HELPER_DRAM_BW_MBPS        default %u\n"
	        "  INTP_HELPER_L3_SIZE_KB          default %u\n"
	        "  INTP_HELPER_IMC_PMU_TYPE        single-type shortcut (FIRST = LAST)\n"
	        "  INTP_HELPER_IMC_PMU_TYPE_FIRST  default %u\n"
	        "  INTP_HELPER_IMC_PMU_TYPE_LAST   default %u (= FIRST if FIRST is set)\n"
	        "  INTP_HELPER_INTERVAL_S          default %u\n"
	        "  INTP_HELPER_DATA_FILE           default %s\n",
	        argv0, DEFAULT_INTERVAL_S, DEFAULT_DATA_FILE,
	        DEFAULT_DRAM_BW_MBPS, DEFAULT_L3_SIZE_KB,
	        DEFAULT_IMC_TYPE_FIRST, DEFAULT_IMC_TYPE_LAST,
	        DEFAULT_INTERVAL_S, DEFAULT_DATA_FILE);
}

/* Resolve the IMC PMU type range from env, keeping v0.2's semantics:
 * IMC_PMU_TYPE is a single-type shortcut, FIRST overrides it, and LAST
 * defaults to FIRST once a type is given explicitly. With nothing set the
 * testbed default range applies. Unset, empty or invalid values are ignored. */
static void imc_range_from_env(unsigned *first, unsigned *last) {
	unsigned long f = DEFAULT_IMC_TYPE_FIRST, l = DEFAULT_IMC_TYPE_LAST, v;
	if ((v = getenv_ul("INTP_HELPER_IMC_PMU_TYPE", ULONG_MAX)) != ULONG_MAX)
		f = l = v;
	if ((v = getenv_ul("INTP_HELPER_IMC_PMU_TYPE_FIRST", ULONG_MAX)) != ULONG_MAX)
		f = l = v;
	if ((v = getenv_ul("INTP_HELPER_IMC_PMU_TYPE_LAST", ULONG_MAX)) != ULONG_MAX)
		l = v;
	if (f > UINT_MAX) {
		log_warn("IMC PMU type %lu out of range; using default %u..%u",
		         f, DEFAULT_IMC_TYPE_FIRST, DEFAULT_IMC_TYPE_LAST);
		f = DEFAULT_IMC_TYPE_FIRST;
		l = DEFAULT_IMC_TYPE_LAST;
	}
	if (l < f) {
		log_warn("IMC_PMU_TYPE_LAST < FIRST; clamping LAST to FIRST");
		l = f;
	}
	if (l - f >= IMC_MAX_TYPES) {
		log_warn("IMC PMU range %lu..%lu exceeds %u types; truncating",
		         f, l, IMC_MAX_TYPES);
		l = f + IMC_MAX_TYPES - 1;
	}
	*first = (unsigned)f;
	*last  = (unsigned)l;
}

int main(int argc, char **argv) {
	/* line-buffer stderr so log output flushes promptly when redirected */
	setvbuf(stderr, NULL, _IOLBF, 0);

	if (argc != 2 || argv[1][0] == '-') {
		usage(argv[0]);
		return 2;
	}

	struct config cfg = {
		.pattern      = argv[1],
		.data_file    = getenv("INTP_HELPER_DATA_FILE"),
		.dram_bw_mbps = getenv_ul("INTP_HELPER_DRAM_BW_MBPS", DEFAULT_DRAM_BW_MBPS),
		.l3_size_kb   = getenv_ul("INTP_HELPER_L3_SIZE_KB",   DEFAULT_L3_SIZE_KB),
		.interval_s   = (unsigned)getenv_ul("INTP_HELPER_INTERVAL_S", DEFAULT_INTERVAL_S),
	};
	if (!cfg.data_file || !*cfg.data_file) cfg.data_file = DEFAULT_DATA_FILE;
	if (cfg.interval_s == 0) cfg.interval_s = 1;
	imc_range_from_env(&cfg.imc_first, &cfg.imc_last);

	log_info("pattern=\"%s\" data_file=%s dram_bw=%lu MB/s l3=%lu KB "
	         "imc_types=%u..%u interval=%us",
	         cfg.pattern, cfg.data_file, cfg.dram_bw_mbps,
	         cfg.l3_size_kb, cfg.imc_first, cfg.imc_last, cfg.interval_s);

	struct sigaction sa = {0};
	sa.sa_handler = on_signal;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT,  &sa, NULL);

	struct imc_events imc = { .type_first = cfg.imc_first, .type_last = cfg.imc_last };
	imc_open_all(&imc);   /* graceful: count=0 if all failed */

	struct resctrl_state rs;
	resctrl_setup(&rs);   /* graceful: enabled=0 if unavailable */

	struct pidset cur, prev;
	pidset_init(&cur);
	pidset_init(&prev);

	uint64_t prev_cas = imc.count ? imc_read_sum_cas(&imc) : 0;

	const uint64_t bytes_per_s_full = (uint64_t)cfg.dram_bw_mbps * 1000ull * 1000ull;
	const uint64_t l3_bytes_full    = (uint64_t)cfg.l3_size_kb * 1024ull;

	while (!shutdown_requested) {
		struct timespec ts = { .tv_sec = (time_t)cfg.interval_s, .tv_nsec = 0 };
		while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {
			if (shutdown_requested) break;
		}
		if (shutdown_requested) break;

		/* PID discovery */
		if (scan_proc(cfg.pattern, &cur) == 0 && rs.enabled) {
			for (int i = 0; i < cur.size; i++) {
				if (!pidset_contains(&prev, cur.pids[i])) {
					resctrl_add_pid(&rs, cur.pids[i]);
				}
			}
		}
		/* swap */
		struct pidset tmp = prev; prev = cur; cur = tmp;
		pidset_clear(&cur);

		/* mbw: cas delta * bytes per count / interval / nominal bw */
		unsigned mbw_pct = 0;
		if (imc.count) {
			uint64_t now_cas = imc_read_sum_cas(&imc);
			uint64_t delta_cas = (now_cas >= prev_cas) ? (now_cas - prev_cas) : 0;
			prev_cas = now_cas;
			uint64_t bps = (uint64_t)((double)delta_cas * imc.bytes_per_count) / cfg.interval_s;
			if (bytes_per_s_full)
				mbw_pct = (unsigned)((bps * 100ull) / bytes_per_s_full);
			if (mbw_pct >= 100) mbw_pct = 99;
		}

		/* llcocc: total bytes / l3 size */
		unsigned llcocc_pct = 0;
		if (rs.enabled) {
			uint64_t occ = resctrl_read_occ_bytes(&rs);
			if (l3_bytes_full)
				llcocc_pct = (unsigned)((occ * 100ull) / l3_bytes_full);
			if (llcocc_pct >= 100) llcocc_pct = 99;
		}

		/* atomic single-line write: <ns>\t<mbw>\t<llcocc>\n */
		struct timespec now;
		clock_gettime(CLOCK_REALTIME, &now);
		uint64_t ns = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
		char line[96];
		int len = snprintf(line, sizeof(line), "%" PRIu64 "\t%u\t%u\n",
		                   ns, mbw_pct, llcocc_pct);
		if (atomic_replace(cfg.data_file, line, (size_t)len) < 0) {
			log_warn("write %s: %s", cfg.data_file, strerror(errno));
		}
	}

	log_info("shutdown");
	imc_close_all(&imc);
	resctrl_cleanup(&rs);
	pidset_free(&cur);
	pidset_free(&prev);
	unlink(cfg.data_file);
	return 0;
}
