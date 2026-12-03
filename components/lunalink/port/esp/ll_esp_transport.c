#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <string.h>
#include <sys/time.h>
#include "esp_timer.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "ll_esp_port.h"

static int s_fd = -1;

#define CONNECT_TIMEOUT_S 5
#define SEND_TIMEOUT_S 5

/* Non-blocking connect bounded by timeout_s, so a powered-off master does not stall sampling for minutes. */
static bool connect_within(int fd, const struct sockaddr *addr, socklen_t len, int timeout_s)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return false;
    int r = connect(fd, addr, len);
    if (r != 0 && errno != EINPROGRESS) return false;
    if (r != 0) {
        fd_set w;
        FD_ZERO(&w);
        FD_SET(fd, &w);
        struct timeval tv = {.tv_sec = timeout_s};
        if (select(fd + 1, NULL, &w, NULL, &tv) <= 0) return false;
        int err = 0;
        socklen_t el = sizeof err;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) != 0 || err != 0) return false;
    }
    return fcntl(fd, F_SETFL, flags) >= 0;
}

static int tcp_connect(void *ctx, const char *host, uint16_t port)
{
    (void)ctx;
    char service[8];
    snprintf(service, sizeof service, "%u", (unsigned)port);
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res = NULL;
    if (getaddrinfo(host, service, &hints, &res) != 0 || res == NULL) return -1;
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd >= 0 && !connect_within(fd, res->ai_addr, res->ai_addrlen, CONNECT_TIMEOUT_S)) {
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    /* A half-open link must not hang the single LunaLink task in send(). */
    struct timeval snd = {.tv_sec = SEND_TIMEOUT_S};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd, sizeof snd);
    s_fd = fd;
    return 0;
}

static int tcp_send(void *ctx, const uint8_t *buf, size_t len)
{
    (void)ctx;
    while (len > 0) {
        int n = send(s_fd, buf, len, 0);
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
    struct timeval tv = {.tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000};
    int r = select(s_fd + 1, &set, NULL, NULL, &tv);
    if (r < 0) return -1;
    if (r == 0) return 0;
    int n = recv(s_fd, buf, cap, 0);
    return n > 0 ? n : -1;
}

static void tcp_close(void *ctx)
{
    (void)ctx;
    if (s_fd >= 0) close(s_fd);
    s_fd = -1;
}

ll_transport_t ll_esp_transport(void)
{
    return (ll_transport_t){tcp_connect, tcp_send, tcp_recv, tcp_close, NULL, NULL};
}

static int64_t clock_unix(void *ctx)
{
    (void)ctx;
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static uint32_t clock_mono(void *ctx)
{
    (void)ctx;
    return (uint32_t)(esp_timer_get_time() / 1000);
}

ll_clock_t ll_esp_clock(void)
{
    return (ll_clock_t){clock_unix, clock_mono, NULL};
}
