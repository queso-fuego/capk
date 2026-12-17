/* measure: run a command several times; print its median wall time and its peak memory.
 *   measure RUNS PREPARE COMMAND
 * PREPARE and COMMAND are shell commands; PREPARE ("" for none) runs before each run, untimed.
 * The memory is the resident size of the largest single process COMMAND started. */
#define _DEFAULT_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static void run(const char *cmd, struct rusage *ru)
{
    int st;
    pid_t pid = fork();
    if (pid == 0) {
        execl("/bin/sh", "sh", "-c", cmd, (char *)0);
        _exit(127);
    }
    if (pid < 0 || wait4(pid, &st, 0, ru) != pid || st != 0) {
        fprintf(stderr, "measure: failed: %s\n", cmd);
        exit(1);
    }
}

static int cmp(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

int main(int argc, char **argv)
{
    enum { MAX = 99 };
    double t[MAX];
    long peak = 0;
    int i, n = argc == 4 ? atoi(argv[1]) : 0;
    if (n < 1 || n > MAX) {
        fprintf(stderr, "usage: measure RUNS PREPARE COMMAND\n");
        return 2;
    }
    for (i = 0; i < n; i++) {
        struct timespec a, b;
        struct rusage ru;
        if (argv[2][0]) run(argv[2], &ru);
        clock_gettime(CLOCK_MONOTONIC, &a);
        run(argv[3], &ru);
        clock_gettime(CLOCK_MONOTONIC, &b);
        t[i] = (double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) / 1e9;
        if (ru.ru_maxrss > peak) peak = ru.ru_maxrss;
    }
    qsort(t, (size_t)n, sizeof t[0], cmp);
    printf("%.2f s | %ld MiB\n", t[n / 2], (peak + 512) / 1024);
    return 0;
}
