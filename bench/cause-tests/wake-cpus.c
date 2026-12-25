/* wake-cpus.c -- wake-cpus HZ US SECONDS CPU...
 *
 * On each CPU given, a thread wakes up HZ times a second and works for US
 * microseconds each time, as the services of a host do. For
 * incus-preemptions.sh. */
#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static double hz, us;

static int64_t now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000000000LL + t.tv_nsec;
}

static void *waker(void *arg)
{
	int cpu = (int)(intptr_t)arg;
	int64_t period = 1e9 / hz, next = now() + cpu * 100003LL % period;
	cpu_set_t set;

	CPU_ZERO(&set);
	CPU_SET(cpu, &set);
	pthread_setaffinity_np(pthread_self(), sizeof set, &set);
	for (;;) {
		struct timespec t = { next / 1000000000LL, next % 1000000000LL };

		clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL);
		for (int64_t end = now() + (int64_t)(us * 1000); now() < end; )
			;
		next += period;
		if (next < now())
			next = now() + period;
	}
	return NULL;
}

int main(int argc, char **argv)
{
	if (argc < 5 || (hz = atof(argv[1])) <= 0) {
		fprintf(stderr, "usage: %s HZ US SECONDS CPU...\n", argv[0]);
		return 2;
	}
	us = atof(argv[2]);
	for (int i = 4; i < argc; i++) {
		pthread_t t;

		if (pthread_create(&t, NULL, waker, (void *)(intptr_t)atoi(argv[i]))) {
			perror("pthread_create");
			return 1;
		}
	}
	usleep(atof(argv[3]) * 1e6);
	return 0;
}
