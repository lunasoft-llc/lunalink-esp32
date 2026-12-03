#include <errno.h>
#include <string.h>
#include <sys/time.h>
#include "esp_log.h"
#include "esp_tls.h"
#include "lwip/sockets.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "ll_esp_port.h"

static const char *TAG = "lunalink";

#define CONNECT_TIMEOUT_MS 5000
#define SEND_TIMEOUT_MS 5000

static esp_tls_t *s_tls;
static const ll_esp_tls_config_t *s_cfg;

#ifdef CONFIG_MBEDTLS_SSL_PROTO_TLS1_3

/* SHA-256 of the server public key (DER SubjectPublicKeyInfo) or of its whole certificate. */
static bool peer_digest(esp_tls_t *tls, ll_tls_pin_t kind, uint8_t out[32])
{
    mbedtls_ssl_context *ssl = esp_tls_get_ssl_context(tls);
    const mbedtls_x509_crt *crt = ssl ? mbedtls_ssl_get_peer_cert(ssl) : NULL;
    if (!crt) return false;
    if (kind == LL_TLS_PIN_CERT) return mbedtls_sha256(crt->raw.p, crt->raw.len, out, 0) == 0;
    unsigned char der[600];
    mbedtls_pk_context pk = crt->pk;   /* shallow copy: the key stays owned by the certificate */
    int len = mbedtls_pk_write_pubkey_der(&pk, der, sizeof der);
    if (len <= 0) return false;
    return mbedtls_sha256(der + sizeof der - (size_t)len, (size_t)len, out, 0) == 0;
}

static int tls_connect(void *ctx, const char *host, uint16_t port)
{
    (void)ctx;
    const ll_esp_tls_config_t *c = s_cfg;
    if (!c) return -1;
    bool pinned = c->pin_kind != LL_TLS_PIN_NONE;
    if (pinned && !c->pin_sha256) { ESP_LOGE(TAG, "TLS pin kind set without a pin"); return -1; }
#ifndef CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY
    if (!c->ca_pem) {
        ESP_LOGE(TAG, "TLS needs a CA certificate (or CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY with a pin)");
        return -1;
    }
#else
    if (!c->ca_pem && !pinned) { ESP_LOGE(TAG, "TLS without a CA certificate needs a pin"); return -1; }
#endif

    esp_tls_cfg_t cfg = {0};
    if (c->ca_pem) {
        cfg.cacert_buf = (const unsigned char *)c->ca_pem;
        cfg.cacert_bytes = strlen(c->ca_pem) + 1;
    } else {
        cfg.skip_common_name = true;   /* identity comes from the pin alone */
    }
    if (c->client_cert_pem && c->client_key_pem) {
        cfg.clientcert_buf = (const unsigned char *)c->client_cert_pem;
        cfg.clientcert_bytes = strlen(c->client_cert_pem) + 1;
        cfg.clientkey_buf = (const unsigned char *)c->client_key_pem;
        cfg.clientkey_bytes = strlen(c->client_key_pem) + 1;
    }
    cfg.common_name = c->server_name;
    cfg.tls_version = ESP_TLS_VER_TLS_1_3;
    cfg.non_block = true;   /* the socket turns non-blocking once the handshake is done */
    cfg.timeout_ms = CONNECT_TIMEOUT_MS;

    esp_tls_t *tls = esp_tls_init();
    if (!tls) return -1;
    if (esp_tls_conn_new_sync(host, (int)strlen(host), port, &cfg, tls) != 1) {
        ESP_LOGW(TAG, "TLS 1.3 handshake with %s:%u failed", host, (unsigned)port);
        esp_tls_conn_destroy(tls);
        return -1;
    }
    if (pinned) {
        uint8_t digest[32];
        if (!peer_digest(tls, c->pin_kind, digest) || memcmp(digest, c->pin_sha256, 32) != 0) {
            ESP_LOGE(TAG, "TLS server key does not match the pin, connection refused");
            esp_tls_conn_destroy(tls);
            return -1;
        }
    }
    s_tls = tls;
    return 0;
}

static bool wait_fd(bool for_write, uint32_t timeout_ms)
{
    int fd;
    if (esp_tls_get_conn_sockfd(s_tls, &fd) != ESP_OK) return false;
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    struct timeval tv = {.tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000};
    int r = select(fd + 1, for_write ? NULL : &set, for_write ? &set : NULL, NULL, &tv);
    return r > 0;
}

static int tls_send(void *ctx, const uint8_t *buf, size_t len)
{
    (void)ctx;
    while (len > 0) {
        ssize_t n = esp_tls_conn_write(s_tls, buf, len);
        if (n > 0) { buf += n; len -= (size_t)n; continue; }
        if (n == ESP_TLS_ERR_SSL_WANT_WRITE || n == ESP_TLS_ERR_SSL_WANT_READ) {
            if (!wait_fd(n == ESP_TLS_ERR_SSL_WANT_WRITE, SEND_TIMEOUT_MS)) return -1;
            continue;
        }
        return -1;
    }
    return 0;
}

static int tls_recv(void *ctx, uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    (void)ctx;
    /* Decrypted bytes may already be buffered inside mbedTLS, so the socket alone does not tell. */
    if (esp_tls_get_bytes_avail(s_tls) <= 0 && !wait_fd(false, timeout_ms)) return 0;
    ssize_t n = esp_tls_conn_read(s_tls, buf, cap);
    if (n > 0) return (int)n;
    if (n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE) return 0;   /* e.g. a TLS 1.3 ticket */
    return -1;   /* 0 is a close_notify, anything else an error */
}

static void tls_close(void *ctx)
{
    (void)ctx;
    if (s_tls) esp_tls_conn_destroy(s_tls);
    s_tls = NULL;
}

static bool tls_is_secure(void *ctx)
{
    (void)ctx;
    return s_tls != NULL;
}

ll_transport_t ll_esp_tls_transport(const ll_esp_tls_config_t *cfg)
{
    s_cfg = cfg;
    return (ll_transport_t){tls_connect, tls_send, tls_recv, tls_close, NULL, tls_is_secure};
}

#else /* TLS 1.3 not enabled in sdkconfig */

static int tls_connect(void *ctx, const char *host, uint16_t port)
{
    (void)ctx; (void)host; (void)port;
    ESP_LOGE(TAG, "TLS 1.3 is disabled: set CONFIG_MBEDTLS_SSL_PROTO_TLS1_3=y");
    return -1;
}
static int tls_send(void *ctx, const uint8_t *buf, size_t len) { (void)ctx; (void)buf; (void)len; return -1; }
static int tls_recv(void *ctx, uint8_t *buf, size_t cap, uint32_t t) { (void)ctx; (void)buf; (void)cap; (void)t; return -1; }
static void tls_close(void *ctx) { (void)ctx; }
static bool tls_is_secure(void *ctx) { (void)ctx; return false; }

ll_transport_t ll_esp_tls_transport(const ll_esp_tls_config_t *cfg)
{
    (void)cfg;
    return (ll_transport_t){tls_connect, tls_send, tls_recv, tls_close, NULL, tls_is_secure};
}

#endif
