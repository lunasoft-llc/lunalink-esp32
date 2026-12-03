/* TLS 1.3 over lwIP sockets with mbedTLS 3.6. Build with -DLL_STM32_TLS (and mbedTLS in the include path). */
#ifdef LL_STM32_TLS

#include <string.h>
#include "lwip/sockets.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "ll_stm32_port.h"
#include "main.h"

int ll_stm32_tcp_open(const char *host, uint16_t port);

#define HANDSHAKE_TIMEOUT_MS 8000
#define LL_BIO_ERROR (-0x7F00)   /* any negative code other than WANT_READ/WANT_WRITE ends the connection */

static const ll_stm32_tls_config_t *s_cfg;
static int s_fd = -1;
static bool s_up;
static uint32_t s_recv_timeout_ms;

static mbedtls_ssl_context s_ssl;
static mbedtls_ssl_config s_conf;
static mbedtls_x509_crt s_ca, s_client;
static mbedtls_pk_context s_key;
static mbedtls_entropy_context s_entropy;
static mbedtls_ctr_drbg_context s_drbg;

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    (void)ctx;
    int n = lwip_send(s_fd, buf, len, 0);
    if (n < 0) return LL_BIO_ERROR;
    return n;
}

/* Waits up to s_recv_timeout_ms for data; WANT_READ on a timeout, which the callers treat as "nothing yet". */
static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    (void)ctx;
    fd_set set;
    FD_ZERO(&set);
    FD_SET(s_fd, &set);
    struct timeval tv = {.tv_sec = (long)(s_recv_timeout_ms / 1000), .tv_usec = (long)(s_recv_timeout_ms % 1000) * 1000};
    int r = lwip_select(s_fd + 1, &set, NULL, NULL, &tv);
    if (r < 0) return LL_BIO_ERROR;
    if (r == 0) return MBEDTLS_ERR_SSL_WANT_READ;
    int n = lwip_recv(s_fd, buf, len, 0);
    if (n < 0) return LL_BIO_ERROR;
    if (n == 0) return LL_BIO_ERROR;
    return n;
}

/* SHA-256 of the server SubjectPublicKeyInfo (DER) or of its whole certificate. */
static bool peer_digest(ll_stm32_pin_t kind, uint8_t out[32])
{
    const mbedtls_x509_crt *crt = mbedtls_ssl_get_peer_cert(&s_ssl);
    if (!crt) return false;
    if (kind == LL_STM32_PIN_CERT) return mbedtls_sha256(crt->raw.p, crt->raw.len, out, 0) == 0;
    unsigned char der[600];
    mbedtls_pk_context pk = crt->pk;   /* shallow copy: the key stays owned by the certificate */
    int len = mbedtls_pk_write_pubkey_der(&pk, der, sizeof der);
    if (len <= 0) return false;
    return mbedtls_sha256(der + sizeof der - (size_t)len, (size_t)len, out, 0) == 0;
}

static void teardown(void)
{
    if (s_up) mbedtls_ssl_close_notify(&s_ssl);
    s_up = false;
    mbedtls_ssl_free(&s_ssl);
    mbedtls_ssl_config_free(&s_conf);
    mbedtls_x509_crt_free(&s_ca);
    mbedtls_x509_crt_free(&s_client);
    mbedtls_pk_free(&s_key);
    mbedtls_ctr_drbg_free(&s_drbg);
    mbedtls_entropy_free(&s_entropy);
    if (s_fd >= 0) lwip_close(s_fd);
    s_fd = -1;
}

static int tls_connect(void *ctx, const char *host, uint16_t port)
{
    (void)ctx;
    const ll_stm32_tls_config_t *c = s_cfg;
    if (!c) return -1;
    bool pinned = c->pin_kind != LL_STM32_PIN_NONE;
    if (pinned && !c->pin_sha256) return -1;
    if (!c->ca_pem && !pinned) return -1;   /* no way to authenticate the server */

    mbedtls_ssl_init(&s_ssl);
    mbedtls_ssl_config_init(&s_conf);
    mbedtls_x509_crt_init(&s_ca);
    mbedtls_x509_crt_init(&s_client);
    mbedtls_pk_init(&s_key);
    mbedtls_entropy_init(&s_entropy);
    mbedtls_ctr_drbg_init(&s_drbg);

    if (mbedtls_ctr_drbg_seed(&s_drbg, mbedtls_entropy_func, &s_entropy, (const unsigned char *)"lunalink", 8) != 0) goto fail;
    if (mbedtls_ssl_config_defaults(&s_conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT) != 0) goto fail;
    mbedtls_ssl_conf_min_tls_version(&s_conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_max_tls_version(&s_conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_rng(&s_conf, mbedtls_ctr_drbg_random, &s_drbg);
    if (c->ca_pem) {
        if (mbedtls_x509_crt_parse(&s_ca, (const unsigned char *)c->ca_pem, strlen(c->ca_pem) + 1) != 0) goto fail;
        mbedtls_ssl_conf_ca_chain(&s_conf, &s_ca, NULL);
        mbedtls_ssl_conf_authmode(&s_conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    } else {
        mbedtls_ssl_conf_authmode(&s_conf, MBEDTLS_SSL_VERIFY_NONE);   /* the pin is the only proof of identity */
    }
    if (c->client_cert_pem && c->client_key_pem) {
        if (mbedtls_x509_crt_parse(&s_client, (const unsigned char *)c->client_cert_pem, strlen(c->client_cert_pem) + 1) != 0) goto fail;
        if (mbedtls_pk_parse_key(&s_key, (const unsigned char *)c->client_key_pem, strlen(c->client_key_pem) + 1, NULL, 0,
                                 mbedtls_ctr_drbg_random, &s_drbg) != 0) goto fail;
        if (mbedtls_ssl_conf_own_cert(&s_conf, &s_client, &s_key) != 0) goto fail;
    }
    if (mbedtls_ssl_setup(&s_ssl, &s_conf) != 0) goto fail;
    if (mbedtls_ssl_set_hostname(&s_ssl, c->server_name ? c->server_name : host) != 0) goto fail;

    s_fd = ll_stm32_tcp_open(host, port);
    if (s_fd < 0) goto fail;
    mbedtls_ssl_set_bio(&s_ssl, NULL, bio_send, bio_recv, NULL);

    uint32_t start = HAL_GetTick();
    s_recv_timeout_ms = 500;
    for (;;) {
        int r = mbedtls_ssl_handshake(&s_ssl);
        if (r == 0) break;
        if (r != MBEDTLS_ERR_SSL_WANT_READ && r != MBEDTLS_ERR_SSL_WANT_WRITE) goto fail;
        if (HAL_GetTick() - start > HANDSHAKE_TIMEOUT_MS) goto fail;
    }
    if (pinned) {
        uint8_t digest[32];
        if (!peer_digest(c->pin_kind, digest) || memcmp(digest, c->pin_sha256, 32) != 0) goto fail;
    }
    s_up = true;
    return 0;
fail:
    teardown();
    return -1;
}

static int tls_send(void *ctx, const uint8_t *buf, size_t len)
{
    (void)ctx;
    uint32_t start = HAL_GetTick();
    while (len > 0) {
        int n = mbedtls_ssl_write(&s_ssl, buf, len);
        if (n > 0) {
            buf += n;
            len -= (size_t)n;
            continue;
        }
        if (n != MBEDTLS_ERR_SSL_WANT_WRITE && n != MBEDTLS_ERR_SSL_WANT_READ) return -1;
        if (HAL_GetTick() - start > 5000) return -1;
    }
    return 0;
}

static int tls_recv(void *ctx, uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    (void)ctx;
    /* Decrypted bytes may already be buffered inside mbedTLS, so the socket alone does not tell. */
    s_recv_timeout_ms = mbedtls_ssl_get_bytes_avail(&s_ssl) > 0 ? 0 : timeout_ms;
    int n = mbedtls_ssl_read(&s_ssl, buf, cap);
    if (n > 0) return n;
    if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) return 0;   /* timeout, or a TLS 1.3 ticket */
    if (n == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) return 0;
    return -1;   /* 0 is a close_notify, anything else an error */
}

static void tls_close(void *ctx)
{
    (void)ctx;
    teardown();
}

static bool tls_is_secure(void *ctx)
{
    (void)ctx;
    return s_up;
}

ll_transport_t ll_stm32_tls_transport(const ll_stm32_tls_config_t *cfg)
{
    s_cfg = cfg;
    return (ll_transport_t){tls_connect, tls_send, tls_recv, tls_close, NULL, tls_is_secure};
}

#endif /* LL_STM32_TLS */
