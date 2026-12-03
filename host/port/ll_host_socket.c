#define _POSIX_C_SOURCE 200809L
#include <netdb.h>
#include <netinet/in.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "ll_host_port.h"

static int s_fd = -1;

static int sock_connect(void *ctx, const char *host, uint16_t port)
{
    (void)ctx;
    char service[8];
    snprintf(service, sizeof service, "%u", (unsigned)port);
    struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM}, *res = NULL;
    if (getaddrinfo(host, service, &hints, &res) != 0) return -1;
    for (struct addrinfo *a = res; a; a = a->ai_next) {
        int fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, a->ai_addr, a->ai_addrlen) == 0) {
            int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
            s_fd = fd;
            break;
        }
        close(fd);
    }
    freeaddrinfo(res);
    return s_fd >= 0 ? 0 : -1;
}

static int sock_send(void *ctx, const uint8_t *buf, size_t len)
{
    (void)ctx;
    while (len > 0) {
        ssize_t n = send(s_fd, buf, len, MSG_NOSIGNAL);
        if (n <= 0) return -1;
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

static int sock_recv(void *ctx, uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    (void)ctx;
    struct pollfd p = {.fd = s_fd, .events = POLLIN};
    int r = poll(&p, 1, (int)timeout_ms);
    if (r < 0) return errno == EINTR ? 0 : -1;   /* a signal (SIGTERM for a planned stop) is not a closed socket */
    if (r == 0) return 0;
    ssize_t n = recv(s_fd, buf, cap, 0);
    return n > 0 ? (int)n : -1;
}

static void sock_close(void *ctx)
{
    (void)ctx;
    if (s_fd >= 0) close(s_fd);
    s_fd = -1;
}

ll_transport_t ll_host_socket_transport(void)
{
    return (ll_transport_t){sock_connect, sock_send, sock_recv, sock_close, NULL, NULL};
}

static int64_t clock_unix(void *ctx)
{
    (void)ctx;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static uint32_t clock_mono(void *ctx)
{
    (void)ctx;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000);
}

ll_clock_t ll_host_clock(void)
{
    return (ll_clock_t){clock_unix, clock_mono, NULL};
}
