/*
 * time_cmd: runs a command and prints its wall-clock duration to stderr.
 *
 *   time_cmd <command> [args...]
 *
 * The child's stdout/stderr pass through untouched. The parent measures from
 * fork() to waitpid() completion, so the only overhead added to the measurement
 * is the fork/exec of the command itself. Prints one line:
 *
 *   ELAPSED_MS=<integer>
 */
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <command> [args...]\n", argv[0]);
        return 2;
    }
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    pid_t pid = fork();
    if (pid == 0) {
        execvp(argv[1], &argv[1]);
        perror("time_cmd: exec");
        _exit(127);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long ms = (t1.tv_sec - t0.tv_sec) * 1000L + (t1.tv_nsec - t0.tv_nsec) / 1000000L;
    fprintf(stderr, "ELAPSED_MS=%ld\n", ms);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
