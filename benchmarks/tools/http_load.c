/*
 * http_load: threaded HTTP/1.1 load generator for the benchmark suite.
 *
 *   http_load <port> <concurrency> <total_requests> [keep|conn]
 *
 * `keep` (default) sends all of a worker's requests over one persistent
 * connection; `conn` opens a new TCP connection for every request. Latency is
 * measured per request, from writing the request to having read the complete
 * response (Content-Length or chunked framing). Only a `200` status counts as
 * ok, so a server that answers wrongly cannot buy throughput. Prints one JSON
 * object.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    int port;
    int keep;
    int reqs;
    double* latencies_ms;
    int ok_count;
    int err_count;
} WorkerArg;

typedef struct {
    int fd;
    char buf[16384];
    size_t len;
    size_t pos;
} Conn;

static const char* BODIES[3] = {
    NULL,
    NULL,
    "{\"hello\":\"world\"}"
};

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static int cmp_double(const void* a, const void* b) {
    double x = *(const double*)a, y = *(const double*)b;
    return (x > y) - (x < y);
}

/* Compacts the unread bytes to the front of the buffer, then reads more. */
static ssize_t conn_fill(Conn* c) {
    if (c->pos > 0) {
        memmove(c->buf, c->buf + c->pos, c->len - c->pos);
        c->len -= c->pos;
        c->pos = 0;
    }
    ssize_t n = read(c->fd, c->buf + c->len, sizeof(c->buf) - c->len);
    if (n > 0) c->len += (size_t)n;
    return n;
}

/* Index of `needle` inside the unread bytes (from c->pos), or -1. */
static int conn_find(const Conn* c, const char* needle) {
    size_t nlen = strlen(needle);
    size_t avail = c->len - c->pos;
    if (avail < nlen) return -1;
    for (size_t i = 0; i + nlen <= avail; i++) {
        if (memcmp(c->buf + c->pos + i, needle, nlen) == 0) return (int)i;
    }
    return -1;
}

static int write_all(int fd, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, data + sent, len - sent);
        if (n <= 0) return 0;
        sent += (size_t)n;
    }
    return 1;
}

static int open_conn(Conn* c, int port) {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    memset(c, 0, sizeof(*c));
    c->fd = socket(AF_INET, SOCK_STREAM, 0);
    return c->fd >= 0 && connect(c->fd, (struct sockaddr*)&addr, sizeof(addr)) == 0;
}

static int read_chunked(Conn* c, size_t from) {
    c->pos = from;
    for (;;) {
        int eol = conn_find(c, "\r\n");
        if (eol < 0) {
            if (conn_fill(c) <= 0) return 0;
            continue;
        }
        long size = strtol(c->buf + c->pos, NULL, 16);
        c->pos = (size_t)eol + 2;
        if (size == 0) break;
        c->pos += (size_t)size + 2; /* chunk data and its CRLF */
        while (c->pos > c->len) {
            if (conn_fill(c) <= 0) return 0;
        }
    }
    while (c->pos + 2 > c->len) {
        if (conn_fill(c) <= 0) return 0;
    }
    c->pos += 2;
    return 1;
}

/* Reads one response that follows a request already written. 1 = complete 200. */
static int read_response(Conn* c) {
    int hend = conn_find(c, "\r\n\r\n");
    while (hend < 0) {
        if (c->len == sizeof(c->buf) || conn_fill(c) <= 0) return 0;
        hend = conn_find(c, "\r\n\r\n");
    }
    const char* head = c->buf + c->pos;
    if (strncmp(head, "HTTP/1.1 200", 12) != 0 && strncmp(head, "HTTP/1.0 200", 12) != 0) return 0;

    char headers[8192];
    size_t hlen = (size_t)hend < sizeof(headers) ? (size_t)hend : sizeof(headers) - 1;
    memcpy(headers, head, hlen);
    headers[hlen] = '\0';
    long content_len = -1;
    int chunked = 0;
    for (char* line = strstr(headers, "\r\n"); line; line = strstr(line, "\r\n")) {
        line += 2;
        if (strncasecmp(line, "Content-Length:", 15) == 0) content_len = strtol(line + 15, NULL, 10);
        else if (strncasecmp(line, "Transfer-Encoding:", 18) == 0) chunked = strcasestr(line, "chunked") != NULL;
    }
    size_t body = c->pos + (size_t)hend + 4;
    if (chunked) return read_chunked(c, body);
    if (content_len < 0) { /* no framing: the response ends when the peer closes */
        while (conn_fill(c) > 0) {}
        c->pos = c->len;
        return 1;
    }
    while (c->len - body < (size_t)content_len) {
        if (conn_fill(c) <= 0) return 0;
    }
    c->pos = body + (size_t)content_len;
    return 1;
}

static void request_text(char* out, size_t cap, int kind, int keep) {
    const char* path[3] = {"/json", "/users/42", "/echo"};
    const char* method[3] = {"GET", "GET", "POST"};
    const char* extra = kind == 2
        ? "Content-Type: application/json\r\nContent-Length: 17\r\n"
        : "";
    snprintf(out, cap, "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\n%sConnection: %s\r\n\r\n%s",
             method[kind], path[kind], extra, keep ? "keep-alive" : "close", BODIES[kind] ? BODIES[kind] : "");
}

static void* worker_fn(void* arg) {
    WorkerArg* w = (WorkerArg*)arg;
    Conn conn;
    int have = 0;
    for (int i = 0; i < w->reqs; i++) {
        int kind = i % 3;
        char req[512];
        request_text(req, sizeof(req), kind, w->keep);

        double t0 = now_ms();
        if (!have && !open_conn(&conn, w->port)) {
            w->err_count++;
            w->latencies_ms[i] = now_ms() - t0;
            continue;
        }
        have = 1;
        int good = write_all(conn.fd, req, strlen(req)) && read_response(&conn);
        if (!w->keep || !good) {
            close(conn.fd);
            have = 0;
        }
        w->latencies_ms[i] = now_ms() - t0;
        if (good) w->ok_count++;
        else w->err_count++;
    }
    if (have) close(conn.fd);
    return NULL;
}

int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <port> <concurrency> <total_requests> [keep|conn]\n", argv[0]);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    WorkerArg shared;
    shared.port = atoi(argv[1]);
    int conc = atoi(argv[2]);
    int total = atoi(argv[3]);
    shared.keep = argc < 5 || strcmp(argv[4], "conn") != 0;
    if (conc < 1) conc = 1;
    int per = total / conc;
    if (per < 1) per = 1;

    pthread_t* th = calloc((size_t)conc, sizeof(pthread_t));
    WorkerArg* args = calloc((size_t)conc, sizeof(WorkerArg));
    double* all_lat = calloc((size_t)(per * conc), sizeof(double));
    if (!th || !args || !all_lat) return 1;

    double t_start = now_ms();
    for (int i = 0; i < conc; i++) {
        args[i] = shared;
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
    double rps = elapsed_s > 0 ? (double)ok / elapsed_s : 0.0;
    printf("{\"ok\":%d,\"err\":%d,\"rps\":%.1f,\"p50_ms\":%.3f,\"p95_ms\":%.3f,\"p99_ms\":%.3f,\"max_ms\":%.3f}\n",
           ok, err, rps, all_lat[(int)(n * 0.50)], all_lat[(int)(n * 0.95)], all_lat[(int)(n * 0.99)], all_lat[n - 1]);
    free(all_lat);
    free(args);
    free(th);
    return 0;
}
