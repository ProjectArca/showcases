/*
 * floor_server: the cheapest possible HTTP responder on this machine (kqueue,
 * one thread, a fixed reply). It takes no part in the ranking. Running the same
 * load generator against it shows how much of a measured request rate belongs
 * to the kernel's loopback path and to the load generator itself: a framework
 * that sits on this ceiling is not being told apart by the test.
 *
 *   floor_server <port>
 *
 * It answers `GET /json` with the benchmark's exact JSON body and keeps a
 * connection open unless the request says `Connection: close`.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <unistd.h>

#define MAX_FD 8192
#define REQ_CAP 8192

static const char BODY[] = "{\"message\":\"hello\",\"ok\":true}";
static char reqbuf[MAX_FD][REQ_CAP];
static size_t reqlen[MAX_FD];

static void reply(int fd, int close_after) {
    char head[256];
    int hlen = snprintf(head, sizeof(head),
                        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
                        "Connection: %s\r\n\r\n",
                        sizeof(BODY) - 1, close_after ? "close" : "keep-alive");
    (void)write(fd, head, (size_t)hlen);
    (void)write(fd, BODY, sizeof(BODY) - 1);
    if (close_after) close(fd);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <port>\n", argv[0]);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    int sfd = socket(AF_INET, SOCK_STREAM, 0);
    int nd = 1;
    setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &nd, sizeof(nd));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)atoi(argv[1]));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(sfd, (struct sockaddr*)&addr, sizeof(addr)) < 0 || listen(sfd, 1024) < 0) {
        perror("floor_server");
        return 1;
    }
    /* Non-blocking: the accept-drain loop below must stop when the backlog is empty. */
    fcntl(sfd, F_SETFL, fcntl(sfd, F_GETFL, 0) | O_NONBLOCK);
    printf("READY\n");
    fflush(stdout);

    int kq = kqueue();
    struct kevent ev, events[256];
    EV_SET(&ev, sfd, EVFILT_READ, EV_ADD, 0, 0, NULL);
    kevent(kq, &ev, 1, NULL, 0, NULL);

    for (;;) {
        int nev = kevent(kq, NULL, 0, events, 256, NULL);
        if (nev <= 0) continue;
        for (int i = 0; i < nev; i++) {
            int fd = (int)events[i].ident;
            if (fd == sfd) {
                int cfd;
                while ((cfd = accept(sfd, NULL, NULL)) >= 0) {
                    if (cfd >= MAX_FD) {
                        close(cfd);
                        continue;
                    }
                    setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &nd, sizeof(nd));
                    fcntl(cfd, F_SETFL, fcntl(cfd, F_GETFL, 0) | O_NONBLOCK);
                    reqlen[cfd] = 0;
                    EV_SET(&ev, cfd, EVFILT_READ, EV_ADD, 0, 0, NULL);
                    kevent(kq, &ev, 1, NULL, 0, NULL);
                }
                continue;
            }
            if (fd >= MAX_FD) continue;
            ssize_t n = recv(fd, reqbuf[fd] + reqlen[fd], REQ_CAP - 1 - reqlen[fd], 0);
            if (n <= 0) {
                if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
                close(fd);
                continue;
            }
            reqlen[fd] += (size_t)n;
            reqbuf[fd][reqlen[fd]] = '\0';
            if (!strstr(reqbuf[fd], "\r\n\r\n")) continue; /* wait for the whole head */
            int asks_close = strcasestr(reqbuf[fd], "Connection: close") != NULL;
            reply(fd, asks_close);
            reqlen[fd] = 0;
        }
    }
}
