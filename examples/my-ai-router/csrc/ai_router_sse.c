#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

extern void* arca_request_arena(void);
extern void arca_request_arena_reset(void);
extern int32_t arca_http_sse_begin(int32_t fd);
extern int32_t arca_http_sse_send(int32_t fd, const char* event, const char* data);

int32_t ai_router_serve_sse(int32_t port) {
    signal(SIGPIPE, SIG_IGN);
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) return -1;
    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(srv, (struct sockaddr*)&addr, sizeof(addr)) < 0) { close(srv); return -1; }
    if (listen(srv, 1024) < 0) { close(srv); return -1; }

    printf("MyAiRouter SSE listening on 127.0.0.1:%d\n", port);
    fflush(stdout);

    while (1) {
        int cfd = accept(srv, NULL, NULL);
        if (cfd < 0) continue;
        (void)arca_request_arena();
        char buf[4096];
        ssize_t n = read(cfd, buf, sizeof(buf) - 1);
        if (n > 0) {
            buf[n] = '\0';
            if (strncmp(buf, "POST /v1/chat/completions", 25) == 0) {
                arca_http_sse_begin(cfd);
                const char* tokens[] = {
                    "{\"choices\":[{\"delta\":{\"content\":\"Hello\"}}]}",
                    "{\"choices\":[{\"delta\":{\"content\":\" from\"}}]}",
                    "{\"choices\":[{\"delta\":{\"content\":\" MyAiRouter!\"}}]}",
                    "[DONE]"
                };
                for (int i = 0; i < 4; i++) {
                    arca_http_sse_send(cfd, "", tokens[i]);
                    usleep(20000);
                }
            } else {
                const char* nf = "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\n\r\nNot Found";
                write(cfd, nf, strlen(nf));
            }
        }
        arca_request_arena_reset();
        close(cfd);
    }
    close(srv);
    return 0;
}
