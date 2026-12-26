/* walk-and-rest.c -- walk-and-rest KIB ROUNDS MS
 *
 * Does a program still find its data in the last-level cache after a rest? In
 * each round it goes three times through KIB of its memory in random order,
 * which brings them to the cache, sleeps for MS milliseconds, and goes through
 * them once more. It prints how many nanoseconds one access of this last walk
 * takes. The first number is for comparison: a round in which the program
 * removes its data from the cache before the rest. x86 only. For disk-reads.sh. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <x86intrin.h>

enum { LINE = 64, HUGE = 2 << 20 };

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e9 + t.tv_nsec;
}

/* Each line has the address of the next one */
static double walk(void ***at, size_t steps)
{
	void **p = *at;
	double begin = now();

	for (size_t i = 0; i < steps; i++)
		p = *p;
	*at = p;
	return (now() - begin) / steps;
}

int main(int argc, char **argv)
{
	size_t n = argc == 4 ? strtoull(argv[1], NULL, 10) * 1024 / LINE : 0;
	uint32_t *order = calloc(n + 1, sizeof(*order));
	uint64_t x = 88172645463325252ULL;
	char *m = mmap(NULL, n * LINE + HUGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	if (n < 2 || !order || m == MAP_FAILED) {
		fprintf(stderr, "usage: walk-and-rest KIB ROUNDS MS\n");
		return 2;
	}
	m = (char *)(((uintptr_t)m + HUGE - 1) & ~(uintptr_t)(HUGE - 1));
	madvise(m, n * LINE, MADV_HUGEPAGE);
	/* one circle through all lines, in random order (Sattolo) */
	for (size_t i = 0; i < n; i++)
		order[i] = i;
	for (size_t i = n - 1; i > 0; i--) {
		x ^= x << 13, x ^= x >> 7, x ^= x << 17;
		size_t j = x % i;
		uint32_t t = order[i];

		order[i] = order[j], order[j] = t;
	}
	for (size_t i = 0; i < n; i++)
		*(void **)(m + (size_t)order[i] * LINE) = m + (size_t)order[(i + 1) % n] * LINE;
	free(order);

	void **p = (void **)m;
	long rounds = atol(argv[2]), ms = atol(argv[3]);
	struct timespec rest = { ms / 1000, ms % 1000 * 1000000 };

	for (long r = 0; r <= rounds; r++) {
		walk(&p, 3 * n);
		if (r == 0) {
			for (size_t i = 0; i < n; i++)
				_mm_clflush(m + i * LINE);
			_mm_mfence();
		}
		nanosleep(&rest, NULL);
		printf(r ? " %.1f" : "%.1f", walk(&p, n));
	}
	printf("\n");
	return p == NULL;
}
