#define _POSIX_C_SOURCE 200809L
#include <netdb.h>
#include <netinet/in.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/socket.h>
#include <unistd.h>
#include "ll_host_port.h"

#define HANDSHAKE_TIMEOUT_MS 15000   /* total for the TLS handshake */
#define IO_TIMEOUT_MS 5000

static int s_fd = -1;
static SSL_CTX *s_ctx;
static SSL *s_ssl;
static ll_host_tls_config_t s_cfg;

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int tcp_connect(const char *host, uint16_t port)
{
    char service[8];
    snprintf(service, sizeof service, "%u", (unsigned)port);
    struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM}, *res = NULL;
    if (getaddrinfo(host, service, &hints, &res) != 0) return -1;
    int fd = -1;
    for (struct addrinfo *a = res; a; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, a->ai_addr, a->ai_addrlen) == 0) {
            int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

/* SHA-256 of the SubjectPublicKeyInfo (DER) or of the whole certificate. */
static bool peer_digest(SSL *ssl, ll_host_tls_pin_t kind, uint8_t out[32])
{
    X509 *crt = SSL_get1_peer_certificate(ssl);
    if (!crt) return false;
    bool ok = false;
    unsigned char *der = NULL;
    int len = kind == LL_HOST_TLS_PIN_CERT ? i2d_X509(crt, &der) : i2d_X509_PUBKEY(X509_get_X509_PUBKEY(crt), &der);
    if (len > 0 && der) {
        unsigned int n = 32;
        ok = EVP_Digest(der, (size_t)len, out, &n, EVP_sha256(), NULL) == 1 && n == 32;
    }
    OPENSSL_free(der);
    X509_free(crt);
    return ok;
}

static void tls_teardown(void)
{
    if (s_ssl) {
        SSL_shutdown(s_ssl);
        SSL_free(s_ssl);
    }
    s_ssl = NULL;
    if (s_ctx) SSL_CTX_free(s_ctx);
    s_ctx = NULL;
    if (s_fd >= 0) close(s_fd);
    s_fd = -1;
}

static int tls_connect(void *ctx, const char *host, uint16_t port)
{
    (void)ctx;
    const ll_host_tls_config_t *c = &s_cfg;
    signal(SIGPIPE, SIG_IGN);   /* OpenSSL writes with write(), a closed peer must not kill the process */
    bool pinned = c->pin_kind != LL_HOST_TLS_PIN_NONE;
    if (pinned && !c->pin_sha256) return -1;
    if (!c->ca_file && !pinned) return -1;   /* no way to authenticate the server */

    s_ctx = SSL_CTX_new(TLS_client_method());
    if (!s_ctx) return -1;
    SSL_CTX_set_min_proto_version(s_ctx, TLS1_3_VERSION);
    SSL_CTX_set_max_proto_version(s_ctx, TLS1_3_VERSION);
    if (c->ca_file) {
        if (SSL_CTX_load_verify_locations(s_ctx, c->ca_file, NULL) != 1) goto fail;
        SSL_CTX_set_verify(s_ctx, SSL_VERIFY_PEER, NULL);
    } else {
        SSL_CTX_set_verify(s_ctx, SSL_VERIFY_NONE, NULL);   /* the pin is the only proof of identity */
    }
    if (c->cert_file && c->key_file) {
        if (SSL_CTX_use_certificate_chain_file(s_ctx, c->cert_file) != 1) goto fail;
        if (SSL_CTX_use_PrivateKey_file(s_ctx, c->key_file, SSL_FILETYPE_PEM) != 1) goto fail;
    }

    s_fd = tcp_connect(host, port);
    if (s_fd < 0) goto fail;
    s_ssl = SSL_new(s_ctx);
    if (!s_ssl) goto fail;
    SSL_set_fd(s_ssl, s_fd);
    const char *name = c->server_name ? c->server_name : host;
    SSL_set_tlsext_host_name(s_ssl, name);
    if (c->ca_file && SSL_set1_host(s_ssl, name) != 1) goto fail;

    /* One deadline for the whole handshake: a server that trickles bytes must not hold the node task. */
    int64_t deadline = now_ms() + (c->handshake_timeout_ms ? c->handshake_timeout_ms : HANDSHAKE_TIMEOUT_MS);
    struct pollfd p = {.fd = s_fd};
    for (;;) {
        int r = SSL_connect(s_ssl);
        if (r == 1) break;
        int e = SSL_get_error(s_ssl, r);
        if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) goto fail;
        int64_t left = deadline - now_ms();
        if (left <= 0) goto fail;
        p.events = e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT;
        if (poll(&p, 1, (int)left) <= 0) goto fail;
    }
    if (pinned) {
        uint8_t digest[32];
        if (!peer_digest(s_ssl, c->pin_kind, digest) || memcmp(digest, c->pin_sha256, 32) != 0) goto fail;
    }
    return 0;
fail:
    ERR_clear_error();
    tls_teardown();
    return -1;
}

static int tls_send(void *ctx, const uint8_t *buf, size_t len)
{
    (void)ctx;
    while (len > 0) {
        int n = SSL_write(s_ssl, buf, (int)len);
        if (n > 0) {
            buf += n;
            len -= (size_t)n;
            continue;
        }
        int e = SSL_get_error(s_ssl, n);
        if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) return -1;
        struct pollfd p = {.fd = s_fd, .events = e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT};
        if (poll(&p, 1, IO_TIMEOUT_MS) <= 0) return -1;
    }
    return 0;
}

static int tls_recv(void *ctx, uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    (void)ctx;
    /* Decrypted bytes may already sit inside OpenSSL, so the socket alone does not tell. */
    if (SSL_pending(s_ssl) <= 0) {
        struct pollfd p = {.fd = s_fd, .events = POLLIN};
        int r = poll(&p, 1, (int)timeout_ms);
        if (r < 0) return errno == EINTR ? 0 : -1;   /* a signal is not a closed socket */
        if (r == 0) return 0;
    }
    int n = SSL_read(s_ssl, buf, (int)cap);
    if (n > 0) return n;
    int e = SSL_get_error(s_ssl, n);
    if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) return 0;   /* e.g. a session ticket */
    return -1;
}

static void tls_close(void *ctx)
{
    (void)ctx;
    tls_teardown();
}

static bool tls_is_secure(void *ctx)
{
    (void)ctx;
    return s_ssl != NULL;
}

ll_transport_t ll_host_tls_transport(const ll_host_tls_config_t *cfg)
{
    s_cfg = *cfg;
    return (ll_transport_t){tls_connect, tls_send, tls_recv, tls_close, NULL, tls_is_secure};
}

bool ll_host_tls_parse_pin(const char *hex, uint8_t out[32])
{
    if (!hex || strlen(hex) != 64) return false;
    for (int i = 0; i < 32; i++) {
        unsigned v;
        if (sscanf(hex + 2 * i, "%2x", &v) != 1) return false;
        out[i] = (uint8_t)v;
    }
    return true;
}
