/*
 * cold_start: time from spawning a server process to its first successful HTTP
 * response (GET /json -> 200).
 *
 *   cold_start <port> <runs> <program> [args...]
 *
 * The child receives PORT=<port>. Nothing else is spawned inside the timed
 * window: readiness is polled with a blocking connect() that fails immediately
 * with ECONNREFUSED while nothing listens, followed by a short sleep.
 *
 * Run 1 is reported apart from the others because the first launch of a freshly
 * built binary pays one-time OS work (signature/XProtect checks) that a restart
 * of an already-known binary does not.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char** environ;

#define POLL_US 200
#define GIVE_UP_MS 30000

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static int cmp_double(const void* a, const void* b) {
    double x = *(const double*)a, y = *(const double*)b;
    return (x > y) - (x < y);
}

/* 1 = a 200 came back, 0 = nothing listens on the port yet, -1 = unusable reply. */
static int probe(int port) {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        int saved = errno;
        close(fd);
        return saved == ECONNREFUSED ? 0 : -1;
    }
    static const char req[] = "GET /json HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    ssize_t ignored = write(fd, req, sizeof(req) - 1);
    (void)ignored;
    char status[64];
    ssize_t n = read(fd, status, sizeof(status) - 1);
    close(fd);
    if (n <= 0) return -1;
    status[n] = '\0';
    return (strncmp(status, "HTTP/1.1 200", 12) == 0 || strncmp(status, "HTTP/1.0 200", 12) == 0) ? 1 : -1;
}

static double start_and_wait(int port, char** argv) {
    double t0 = now_ms();
    pid_t pid = fork();
    if (pid == 0) {
        char portenv[32];
        snprintf(portenv, sizeof(portenv), "PORT=%d", port);
        putenv(portenv);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
        }
        setpgid(0, 0);
        execve(argv[0], argv, environ); /* argv[0] must be a full path (see main) */
        _exit(127);
    }
    setpgid(pid, pid);
    double ms = -1;
    for (;;) {
        int rc = probe(port);
        if (rc == 1) {
            ms = now_ms() - t0;
            break;
        }
        int status = 0;
        if (rc < 0 || waitpid(pid, &status, WNOHANG) == pid || now_ms() - t0 > GIVE_UP_MS) break;
        usleep(POLL_US);
    }
    kill(-pid, SIGTERM);
    usleep(50000);
    kill(-pid, SIGKILL);
    waitpid(pid, NULL, 0);
    /* The port must be free again before the next run can bind it. */
    for (int i = 0; i < 200 && probe(port) != 0; i++) usleep(1000);
    return ms;
}

int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <port> <runs> <program> [args...]\n", argv[0]);
        return 2;
    }
    int port = atoi(argv[1]);
    int runs = atoi(argv[2]);
    if (runs < 2) runs = 2;
    signal(SIGPIPE, SIG_IGN);
    /* Resolve the program through PATH so `bun`, `deno`, ... can be launched by name. */
    static char resolved[4096]; /* outlives this block: argv[3] keeps pointing at it */
    if (argv[3][0] != '/') {
        const char* path_env = getenv("PATH");
        int found = 0;
        const char* rest = path_env;
        while (rest && *rest && !found) {
            const char* sep = strchr(rest, ':');
            size_t dlen = sep ? (size_t)(sep - rest) : strlen(rest);
            if (dlen + 1 + strlen(argv[3]) + 1 <= sizeof(resolved)) {
                memcpy(resolved, rest, dlen);
                resolved[dlen] = '\0';
                strcat(resolved, "/");
                strcat(resolved, argv[3]);
                if (access(resolved, X_OK) == 0) {
                    argv[3] = resolved;
                    found = 1;
                }
            }
            rest = sep ? sep + 1 : NULL;
        }
        if (!found) {
            fprintf(stderr, "cold_start: '%s' not found on PATH\n", argv[3]);
            return 2;
        }
    }
    double* samples = calloc((size_t)runs, sizeof(double));
    for (int i = 0; i < runs; i++) {
        samples[i] = start_and_wait(port, &argv[3]);
        printf("run %d: %.3f ms%s\n", i + 1, samples[i], samples[i] < 0 ? " (FAILED)" : "");
        fflush(stdout);
    }
    double first = samples[0];
    double* rest = samples + 1;
    int n = runs - 1;
    qsort(rest, (size_t)n, sizeof(double), cmp_double);
    double median = (n % 2) ? rest[n / 2] : (rest[n / 2 - 1] + rest[n / 2]) / 2;
    printf("COLD_START first_ms=%.3f median_ms=%.3f min_ms=%.3f runs=%d\n", first, median, rest[0], n);
    free(samples);
    return first < 0 ? 1 : 0;
}
