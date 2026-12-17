/* measure: run a command several times; print its median wall time and its peak memory, for the
 * largest process and for all of them together.
 *   measure RUNS PREPARE COMMAND
 * PREPARE and COMMAND are shell commands; PREPARE ("" for none) runs before each run, untimed.
 * The largest process is by private memory: what it allocated itself, without the program and
 * library files it maps. The total is the sum of the proportional sizes (PSS), files included,
 * where a shared page is split between the processes that map it, COMMAND's or not. Both are
 * sampled from /proc, in runs of their own because that slows the command down. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static void fail(const char *cmd)
{
    fprintf(stderr, "measure: failed: %s\n", cmd);
    exit(1);
}

static pid_t start(const char *cmd)
{
    pid_t pid = fork();
    if (pid == 0) {
        execl("/bin/sh", "sh", "-c", cmd, (char *)0);
        _exit(127);
    }
    if (pid < 0) fail(cmd);
    return pid;
}

static void run(const char *cmd)
{
    int st;
    pid_t pid = start(cmd);
    if (waitpid(pid, &st, 0) != pid || st != 0) fail(cmd);
}

/* the PSS in KiB of a process and all its descendants; one that has just ended counts as 0.
 * Raises *own to the private memory of the largest. */
static long tree_pss(long pid, long *own)
{
    char path[64], line[256];
    long kb = 0, child;
    FILE *f;
    snprintf(path, sizeof path, "/proc/%ld/smaps_rollup", pid);
    if ((f = fopen(path, "r"))) {
        while (fgets(line, sizeof line, f))
            if (!strncmp(line, "Pss:", 4)) kb = atol(line + 4);
            else if (!strncmp(line, "Anonymous:", 10) && atol(line + 10) > *own) *own = atol(line + 10);
        fclose(f);
    }
    snprintf(path, sizeof path, "/proc/%ld/task/%ld/children", pid, pid);
    if ((f = fopen(path, "r"))) {
        while (fscanf(f, "%ld", &child) == 1) kb += tree_pss(child, own);
        fclose(f);
    }
    return kb;
}

/* run a command, raising *own and *total to its peaks */
static void sample(const char *cmd, long *own, long *total)
{
    struct timespec ms = { 0, 1000000 };
    long kb;
    int st;
    pid_t pid = start(cmd), r;
    while ((r = waitpid(pid, &st, WNOHANG)) == 0) {
        if ((kb = tree_pss(pid, own)) > *total) *total = kb;
        nanosleep(&ms, NULL);
    }
    if (r != pid || st != 0) fail(cmd);
}

static int cmp(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

int main(int argc, char **argv)
{
    enum { MAX = 99, SAMPLED = 5 };
    double t[MAX];
    long own = 0, total = 0;
    int i, n = argc == 4 ? atoi(argv[1]) : 0;
    if (n < 1 || n > MAX) {
        fprintf(stderr, "usage: measure RUNS PREPARE COMMAND\n");
        return 2;
    }
    for (i = 0; i < n; i++) {
        struct timespec a, b;
        if (argv[2][0]) run(argv[2]);
        clock_gettime(CLOCK_MONOTONIC, &a);
        run(argv[3]);
        clock_gettime(CLOCK_MONOTONIC, &b);
        t[i] = (double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) / 1e9;
    }
    for (i = 0; i < SAMPLED; i++) {
        if (argv[2][0]) run(argv[2]);
        sample(argv[3], &own, &total);
    }
    qsort(t, (size_t)n, sizeof t[0], cmp);
    printf("%.2f s | %ld MiB | %ld MiB\n", t[n / 2], (own + 512) / 1024, (total + 512) / 1024);
    return 0;
}
