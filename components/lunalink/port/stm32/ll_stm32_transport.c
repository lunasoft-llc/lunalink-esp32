#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "ll_stm32_port.h"
#include "main.h"   /* HAL_GetTick, via the application's HAL include */

static int s_fd = -1;

#define CONNECT_TIMEOUT_S 5
#define SEND_TIMEOUT_S 5

/* Non-blocking connect bounded by timeout_s, so a powered-off master does not stall sampling for minutes. */
static bool connect_within(int fd, const struct sockaddr *addr, socklen_t len, int timeout_s)
{
    int flags = lwip_fcntl(fd, F_GETFL, 0);
    if (flags < 0 || lwip_fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return false;
    int r = lwip_connect(fd, addr, len);
    if (r != 0 && errno != EINPROGRESS) return false;
    if (r != 0) {
        fd_set w;
        FD_ZERO(&w);
        FD_SET(fd, &w);
        struct timeval tv = {.tv_sec = timeout_s};
        if (lwip_select(fd + 1, NULL, &w, NULL, &tv) <= 0) return false;
        int err = 0;
        socklen_t el = sizeof err;
        if (lwip_getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) != 0 || err != 0) return false;
    }
    return lwip_fcntl(fd, F_SETFL, flags) >= 0;
}

/* Shared with the TLS transport: a connected TCP socket, or -1. */
int ll_stm32_tcp_open(const char *host, uint16_t port)
{
    char service[8];
    snprintf(service, sizeof service, "%u", (unsigned)port);
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res = NULL;
    if (lwip_getaddrinfo(host, service, &hints, &res) != 0 || res == NULL) return -1;
    int fd = lwip_socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd >= 0 && !connect_within(fd, res->ai_addr, res->ai_addrlen, CONNECT_TIMEOUT_S)) {
        lwip_close(fd);
        fd = -1;
    }
    lwip_freeaddrinfo(res);
    if (fd < 0) return -1;
    int one = 1;
    lwip_setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    /* A half-open link must not hang the single LunaLink task in send(). */
    struct timeval snd = {.tv_sec = SEND_TIMEOUT_S};
    lwip_setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd, sizeof snd);
    return fd;
}

static int tcp_connect(void *ctx, const char *host, uint16_t port)
{
    (void)ctx;
    int fd = ll_stm32_tcp_open(host, port);
    if (fd < 0) return -1;
    s_fd = fd;
    return 0;
}

static int tcp_send(void *ctx, const uint8_t *buf, size_t len)
{
    (void)ctx;
    while (len > 0) {
        int n = lwip_send(s_fd, buf, len, 0);
        if (n <= 0) return -1;
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

static int tcp_recv(void *ctx, uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    (void)ctx;
    fd_set set;
    FD_ZERO(&set);
    FD_SET(s_fd, &set);
    struct timeval tv = {.tv_sec = (long)(timeout_ms / 1000), .tv_usec = (long)(timeout_ms % 1000) * 1000};
    int r = lwip_select(s_fd + 1, &set, NULL, NULL, &tv);
    if (r < 0) return -1;
    if (r == 0) return 0;
    int n = lwip_recv(s_fd, buf, cap, 0);
    return n > 0 ? n : -1;
}

static void tcp_close(void *ctx)
{
    (void)ctx;
    if (s_fd >= 0) lwip_close(s_fd);
    s_fd = -1;
}

ll_transport_t ll_stm32_transport(void)
{
    return (ll_transport_t){tcp_connect, tcp_send, tcp_recv, tcp_close, NULL, NULL};
}

/* ---------- clock ---------- */

static int64_t (*s_unix_ms)(void);

static int64_t clock_unix(void *ctx)
{
    (void)ctx;
    return s_unix_ms ? s_unix_ms() : 0;
}

static uint32_t clock_mono(void *ctx)
{
    (void)ctx;
    return HAL_GetTick();
}

ll_clock_t ll_stm32_clock(int64_t (*unix_ms)(void))
{
    s_unix_ms = unix_ms;
    return (ll_clock_t){clock_unix, clock_mono, NULL};
}
