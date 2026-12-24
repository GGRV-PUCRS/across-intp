/* memory-in-pieces.c -- memory-in-pieces GB FILE
 *
 * Leaves the free memory of the kernel in pieces, and sleeps. It fills GB
 * gigabytes of pipes, 128 KiB for each pipe in turn, so that neighbors in
 * memory belong to different pipes. Then it closes three in four of them, at
 * random, and creates FILE. For memory-use.sh. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <unistd.h>

enum { PAGE = 4096, PIPE = 256, PIECE = 32 }; /* bytes, pages, pages */

int main(int argc, char **argv)
{
	static char page[PAGE];
	int n = argc == 3 ? atoi(argv[1]) * 1024 : 0, (*p)[2];
	struct rlimit files = { 2 * n + 16, 2 * n + 16 };

	if (n <= 0 || !(p = calloc(n, sizeof(*p))) || setrlimit(RLIMIT_NOFILE, &files)) {
		fprintf(stderr, "usage: memory-in-pieces GB FILE, as root\n");
		return 2;
	}
	for (int i = 0; i < n; i++)
		if (pipe(p[i]) || fcntl(p[i][1], F_SETPIPE_SZ, PIPE * PAGE) < 0) {
			perror("pipe");
			return 1;
		}
	for (int k = 0; k < PIPE; k += PIECE)
		for (int i = 0; i < n; i++)
			for (int j = 0; j < PIECE; j++)
				if (write(p[i][1], page, PAGE) != PAGE) {
					perror("write");
					return 1;
				}
	srand(1);
	for (int i = 0; i < n; i++)
		if (rand() % 4) {
			close(p[i][0]);
			close(p[i][1]);
		}
	if (creat(argv[2], 0644) < 0) {
		perror(argv[2]);
		return 1;
	}
	pause();
	return 0;
}
