#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    int port;
    int reqs;
    double* latencies_ms;
    int ok_count;
    int err_count;
} WorkerArg;

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static int cmp_double(const void* a, const void* b) {
    double da = *(const double*)a;
    double db = *(const double*)b;
    return (da > db) - (da < db);
}

static const char* REQS[3] = {
    "GET /json HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n",
    "GET /users/42 HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n",
    "POST /echo HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nContent-Length: 17\r\nConnection: close\r\n\r\n{\"hello\":\"world\"}"
};

static void* worker_fn(void* arg) {
    WorkerArg* w = (WorkerArg*)arg;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)w->port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    char buf[4096];
    for (int i = 0; i < w->reqs; i++) {
        const char* req = REQS[i % 3];
        size_t rlen = strlen(req);
        double t0 = now_ms();
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0 || connect(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
            if (fd >= 0) close(fd);
            w->err_count++;
            w->latencies_ms[i] = now_ms() - t0;
            continue;
        }
        size_t sent = 0;
        while (sent < rlen) {
            ssize_t n = write(fd, req + sent, rlen - sent);
            if (n <= 0) break;
            sent += (size_t)n;
        }
        ssize_t total = 0;
        ssize_t n;
        while ((n = read(fd, buf, sizeof(buf) - 1)) > 0) {
            total += n;
        }
        close(fd);
        double dt = now_ms() - t0;
        w->latencies_ms[i] = dt;
        if (total > 12) w->ok_count++;
        else w->err_count++;
    }
    return NULL;
}

int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <port> <concurrency> <total_reqs>\n", argv[0]);
        return 1;
    }
    int port = atoi(argv[1]);
    int conc = atoi(argv[2]);
    int total = atoi(argv[3]);
    int per = total / conc;

    pthread_t* th = (pthread_t*)calloc((size_t)conc, sizeof(pthread_t));
    WorkerArg* args = (WorkerArg*)calloc((size_t)conc, sizeof(WorkerArg));
    double* all_lat = (double*)calloc((size_t)(per * conc), sizeof(double));

    double t_start = now_ms();
    for (int i = 0; i < conc; i++) {
        args[i].port = port;
        args[i].reqs = per;
        args[i].latencies_ms = all_lat + (size_t)(i * per);
        pthread_create(&th[i], NULL, worker_fn, &args[i]);
    }
    int ok = 0, err = 0;
    for (int i = 0; i < conc; i++) {
        pthread_join(th[i], NULL);
        ok += args[i].ok_count;
        err += args[i].err_count;
    }
    double elapsed_s = (now_ms() - t_start) / 1000.0;
    int n = per * conc;
    qsort(all_lat, (size_t)n, sizeof(double), cmp_double);
    double p50 = all_lat[(int)(n * 0.50)];
    double p95 = all_lat[(int)(n * 0.95)];
    double p99 = all_lat[(int)(n * 0.99)];
    double rps = elapsed_s > 0 ? (double)ok / elapsed_s : 0.0;
    printf("{\"ok\":%d,\"err\":%d,\"rps\":%.1f,\"p50_ms\":%.3f,\"p95_ms\":%.3f,\"p99_ms\":%.3f}\n",
           ok, err, rps, p50, p95, p99);
    free(th); free(args); free(all_lat);
    return 0;
}
