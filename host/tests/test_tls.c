/*
 * Loopback tests of the OpenSSL transport against an in-process TLS 1.3 server. The certificates (a throwaway CA,
 * a server certificate, a client certificate with CN and SAN URI for the node, and a second CA) are generated with
 * the openssl command at test start in a temporary directory; nothing is committed.
 */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "ll_host_port.h"
#include "unity.h"

static char s_dir[128];
static char ca[160], other_ca[160], srv_crt[160], srv_key[160], cli_crt[160], cli_key[160];

static void make_ca(const char *name)
{
    char cmd[512];
    snprintf(cmd, sizeof cmd,
             "cd %s && openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout %s.key "
             "-out %s.pem -days 2 -subj /CN=%s >/dev/null 2>&1",
             s_dir, name, name, name);
    TEST_ASSERT_EQUAL_INT(0, system(cmd));
}

static void make_leaf(const char *name, const char *cn, const char *san, const char *ca_name)
{
    char cmd[1024];
    snprintf(cmd, sizeof cmd,
             "cd %s && printf 'subjectAltName=%s\\n' > %s.ext && "
             "openssl req -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout %s.key -out %s.csr "
             "-subj /CN=%s >/dev/null 2>&1 && "
             "openssl x509 -req -in %s.csr -CA %s.pem -CAkey %s.key -CAcreateserial -extfile %s.ext -out %s.pem "
             "-days 2 >/dev/null 2>&1",
             s_dir, san, name, name, name, cn, name, ca_name, ca_name, name, name);
    TEST_ASSERT_EQUAL_INT(0, system(cmd));
}

static bool digest_of(const char *pipeline, uint8_t out[32])
{
    char cmd[512], line[256] = "";
    snprintf(cmd, sizeof cmd, "cd %s && %s | openssl dgst -sha256 -hex", s_dir, pipeline);
    FILE *f = popen(cmd, "r");
    if (!f) return false;
    if (!fgets(line, sizeof line, f)) line[0] = 0;
    pclose(f);
    size_t n = strlen(line);
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == ' ')) line[--n] = 0;
    return n >= 64 && ll_host_tls_parse_pin(line + n - 64, out);
}

/* ---- the server ---- */

typedef struct {
    int listen_fd;
    bool require_client_cert;
    bool handshake_ok;
    char client_cn[64];
    char client_san_uri[96];
} server_t;

static void *serve(void *arg)
{
    server_t *s = arg;
    int fd = accept(s->listen_fd, NULL, NULL);
    if (fd < 0) return NULL;
    SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
    SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION);
    SSL_CTX_use_certificate_file(ctx, srv_crt, SSL_FILETYPE_PEM);
    SSL_CTX_use_PrivateKey_file(ctx, srv_key, SSL_FILETYPE_PEM);
    if (s->require_client_cert) {
        SSL_CTX_load_verify_locations(ctx, ca, NULL);
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, NULL);
    }
    SSL *ssl = SSL_new(ctx);
    SSL_set_fd(ssl, fd);
    if (SSL_accept(ssl) == 1) {
        s->handshake_ok = true;
        X509 *peer = SSL_get1_peer_certificate(ssl);
        if (peer) {
            X509_NAME_get_text_by_NID(X509_get_subject_name(peer), NID_commonName, s->client_cn, sizeof s->client_cn);
            GENERAL_NAMES *names = X509_get_ext_d2i(peer, NID_subject_alt_name, NULL, NULL);
            for (int i = 0; names && i < sk_GENERAL_NAME_num(names); i++) {
                GENERAL_NAME *g = sk_GENERAL_NAME_value(names, i);
                if (g->type == GEN_URI) {
                    snprintf(s->client_san_uri, sizeof s->client_san_uri, "%.*s",
                             ASN1_STRING_length(g->d.uniformResourceIdentifier),
                             ASN1_STRING_get0_data(g->d.uniformResourceIdentifier));
                }
            }
            GENERAL_NAMES_free(names);
            X509_free(peer);
        }
        char buf[16];
        int n = SSL_read(ssl, buf, sizeof buf);
        if (n == 4 && memcmp(buf, "ping", 4) == 0) SSL_write(ssl, "pong", 4);
        SSL_read(ssl, buf, sizeof buf);   /* wait for the close */
    }
    ERR_clear_error();
    SSL_free(ssl);
    SSL_CTX_free(ctx);
    close(fd);
    return NULL;
}

typedef struct {
    server_t srv;
    pthread_t thread;
    uint16_t port;
} fixture_t;

static void fixture_start(fixture_t *f, bool require_client_cert)
{
    memset(f, 0, sizeof *f);
    f->srv.require_client_cert = require_client_cert;
    f->srv.listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    TEST_ASSERT_EQUAL_INT(0, bind(f->srv.listen_fd, (struct sockaddr *)&a, sizeof a));
    TEST_ASSERT_EQUAL_INT(0, listen(f->srv.listen_fd, 1));
    socklen_t len = sizeof a;
    getsockname(f->srv.listen_fd, (struct sockaddr *)&a, &len);
    f->port = ntohs(a.sin_port);
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&f->thread, NULL, serve, &f->srv));
}

static void fixture_stop(fixture_t *f)
{
    /* unblock a server that never saw a client */
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(f->port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (connect(fd, (struct sockaddr *)&a, sizeof a) == 0) close(fd);
    pthread_join(f->thread, NULL);
    close(f->srv.listen_fd);
}

static ll_host_tls_config_t base_cfg(void)
{
    return (ll_host_tls_config_t){.ca_file = ca, .cert_file = cli_crt, .key_file = cli_key, .server_name = "ll-master"};
}

/* Connects, exchanges ping/pong and closes. Returns the connect result (0 = connected) and sets *echo. */
static int exchange(ll_host_tls_config_t cfg, uint16_t port, bool *echo)
{
    ll_transport_t t = ll_host_tls_transport(&cfg);
    *echo = false;
    int r = t.connect(NULL, "127.0.0.1", port);
    if (r != 0) return r;
    TEST_ASSERT_TRUE(t.is_secure(NULL));
    if (t.send(NULL, (const uint8_t *)"ping", 4) == 0) {
        uint8_t buf[8];
        int n = t.recv(NULL, buf, sizeof buf, 3000);
        *echo = n == 4 && memcmp(buf, "pong", 4) == 0;
    }
    t.close(NULL);
    TEST_ASSERT_FALSE(t.is_secure(NULL));
    return 0;
}

void setUp(void) {}
void tearDown(void) {}

void test_mtls_round_trip_and_node_identity(void)
{
    fixture_t f;
    fixture_start(&f, true);
    bool echo;
    TEST_ASSERT_EQUAL_INT(0, exchange(base_cfg(), f.port, &echo));
    fixture_stop(&f);
    TEST_ASSERT_TRUE(echo);
    TEST_ASSERT_TRUE(f.srv.handshake_ok);
    TEST_ASSERT_EQUAL_STRING("node-1", f.srv.client_cn);
    TEST_ASSERT_EQUAL_STRING("urn:lunalink:node:node-1", f.srv.client_san_uri);
}

void test_server_only_tls_without_client_cert(void)
{
    fixture_t f;
    fixture_start(&f, false);
    ll_host_tls_config_t cfg = base_cfg();
    cfg.cert_file = cfg.key_file = NULL;
    bool echo;
    TEST_ASSERT_EQUAL_INT(0, exchange(cfg, f.port, &echo));
    fixture_stop(&f);
    TEST_ASSERT_TRUE(echo);
}

void test_wrong_ca_is_refused(void)
{
    fixture_t f;
    fixture_start(&f, false);
    ll_host_tls_config_t cfg = base_cfg();
    cfg.ca_file = other_ca;
    bool echo;
    TEST_ASSERT_NOT_EQUAL(0, exchange(cfg, f.port, &echo));
    fixture_stop(&f);
    TEST_ASSERT_FALSE(echo);
}

void test_wrong_server_name_is_refused(void)
{
    fixture_t f;
    fixture_start(&f, false);
    ll_host_tls_config_t cfg = base_cfg();
    cfg.server_name = "someone-else";
    bool echo;
    TEST_ASSERT_NOT_EQUAL(0, exchange(cfg, f.port, &echo));
    fixture_stop(&f);
}

void test_missing_client_cert_fails_when_required(void)
{
    fixture_t f;
    fixture_start(&f, true);
    ll_host_tls_config_t cfg = base_cfg();
    cfg.cert_file = cfg.key_file = NULL;
    bool echo;
    /* TLS 1.3 reports the rejection after the client handshake: connect or the first exchange must fail */
    int r = exchange(cfg, f.port, &echo);
    fixture_stop(&f);
    TEST_ASSERT_TRUE(r != 0 || !echo);
    TEST_ASSERT_FALSE(f.srv.handshake_ok);
}

void test_client_cert_from_untrusted_ca_is_refused_by_server(void)
{
    /* the client certificate is signed by other_ca, the server trusts only ca */
    char key[200], crt[200];
    make_leaf("rogue", "node-1", "URI:urn:lunalink:node:node-1", "other-ca");
    snprintf(crt, sizeof crt, "%s/rogue.pem", s_dir);
    snprintf(key, sizeof key, "%s/rogue.key", s_dir);
    fixture_t f;
    fixture_start(&f, true);
    ll_host_tls_config_t cfg = base_cfg();
    cfg.cert_file = crt;
    cfg.key_file = key;
    bool echo;
    int r = exchange(cfg, f.port, &echo);
    fixture_stop(&f);
    TEST_ASSERT_TRUE(r != 0 || !echo);
    TEST_ASSERT_FALSE(f.srv.handshake_ok);
}

void test_spki_pin_match_and_mismatch(void)
{
    uint8_t pin[32];
    TEST_ASSERT_TRUE(digest_of("openssl x509 -in srv.pem -pubkey -noout | openssl pkey -pubin -outform der", pin));
    bool echo;
    fixture_t f;
    fixture_start(&f, false);
    ll_host_tls_config_t cfg = base_cfg();
    cfg.cert_file = cfg.key_file = NULL;
    cfg.pin_kind = LL_HOST_TLS_PIN_SPKI;
    cfg.pin_sha256 = pin;
    TEST_ASSERT_EQUAL_INT(0, exchange(cfg, f.port, &echo));
    fixture_stop(&f);
    TEST_ASSERT_TRUE(echo);

    pin[0] ^= 0x01;
    fixture_start(&f, false);
    TEST_ASSERT_NOT_EQUAL(0, exchange(cfg, f.port, &echo));
    fixture_stop(&f);
}

void test_cert_pin_match_and_mismatch(void)
{
    uint8_t pin[32];
    TEST_ASSERT_TRUE(digest_of("openssl x509 -in srv.pem -outform der", pin));
    bool echo;
    fixture_t f;
    fixture_start(&f, false);
    ll_host_tls_config_t cfg = base_cfg();
    cfg.cert_file = cfg.key_file = NULL;
    cfg.pin_kind = LL_HOST_TLS_PIN_CERT;
    cfg.pin_sha256 = pin;
    TEST_ASSERT_EQUAL_INT(0, exchange(cfg, f.port, &echo));
    fixture_stop(&f);
    TEST_ASSERT_TRUE(echo);

    pin[31] ^= 0x80;
    fixture_start(&f, false);
    TEST_ASSERT_NOT_EQUAL(0, exchange(cfg, f.port, &echo));
    fixture_stop(&f);
}

void test_pin_alone_without_ca_connects_and_wrong_pin_does_not(void)
{
    uint8_t pin[32];
    TEST_ASSERT_TRUE(digest_of("openssl x509 -in srv.pem -pubkey -noout | openssl pkey -pubin -outform der", pin));
    bool echo;
    fixture_t f;
    fixture_start(&f, false);
    ll_host_tls_config_t cfg = {.pin_kind = LL_HOST_TLS_PIN_SPKI, .pin_sha256 = pin};
    TEST_ASSERT_EQUAL_INT(0, exchange(cfg, f.port, &echo));
    fixture_stop(&f);
    TEST_ASSERT_TRUE(echo);

    pin[5] ^= 0xFF;
    fixture_start(&f, false);
    TEST_ASSERT_NOT_EQUAL(0, exchange(cfg, f.port, &echo));
    fixture_stop(&f);
}

void test_no_ca_and_no_pin_is_refused(void)
{
    fixture_t f;
    fixture_start(&f, false);
    ll_host_tls_config_t cfg = {0};
    bool echo;
    TEST_ASSERT_NOT_EQUAL(0, exchange(cfg, f.port, &echo));
    fixture_stop(&f);
}

void test_unreachable_server_is_refused(void)
{
    /* nothing listens on the port: connect fails and the transport must not report secure */
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    TEST_ASSERT_EQUAL_INT(0, bind(lfd, (struct sockaddr *)&a, sizeof a));
    TEST_ASSERT_EQUAL_INT(0, listen(lfd, 1));
    socklen_t len = sizeof a;
    getsockname(lfd, (struct sockaddr *)&a, &len);
    ll_host_tls_config_t cfg = base_cfg();
    ll_transport_t t = ll_host_tls_transport(&cfg);
    close(lfd);
    TEST_ASSERT_NOT_EQUAL(0, t.connect(NULL, "127.0.0.1", ntohs(a.sin_port)));
    TEST_ASSERT_FALSE(t.is_secure(NULL));
}

/* A server that sends a byte every 300 ms and never finishes the handshake must not hold the node. */
static void *trickle(void *arg)
{
    int lfd = *(int *)arg;
    int fd = accept(lfd, NULL, NULL);
    if (fd < 0) return NULL;
    for (int i = 0; i < 40; i++) {
        if (send(fd, "", 1, MSG_NOSIGNAL) < 0) break;
        struct timespec ts = {0, 300 * 1000000L};
        nanosleep(&ts, NULL);
    }
    close(fd);
    return NULL;
}

void test_slow_server_cannot_hold_the_handshake_past_the_deadline(void)
{
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    TEST_ASSERT_EQUAL_INT(0, bind(lfd, (struct sockaddr *)&a, sizeof a));
    TEST_ASSERT_EQUAL_INT(0, listen(lfd, 1));
    socklen_t len = sizeof a;
    getsockname(lfd, (struct sockaddr *)&a, &len);
    pthread_t th;
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&th, NULL, trickle, &lfd));
    ll_host_tls_config_t cfg = base_cfg();
    cfg.handshake_timeout_ms = 1500;
    ll_transport_t t = ll_host_tls_transport(&cfg);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int r = t.connect(NULL, "127.0.0.1", ntohs(a.sin_port));
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    TEST_ASSERT_NOT_EQUAL(0, r);
    TEST_ASSERT_TRUE_MESSAGE(ms >= 1200 && ms < 4000, "handshake not bounded by the deadline");
    pthread_join(th, NULL);
    close(lfd);
}

void test_parse_pin(void)
{
    uint8_t out[32];
    TEST_ASSERT_FALSE(ll_host_tls_parse_pin(NULL, out));
    TEST_ASSERT_FALSE(ll_host_tls_parse_pin("abcd", out));
    TEST_ASSERT_FALSE(ll_host_tls_parse_pin("zz00000000000000000000000000000000000000000000000000000000000000", out));
    TEST_ASSERT_TRUE(ll_host_tls_parse_pin("00112233445566778899aabbccddeeff00112233445566778899AABBCCDDEEFF", out));
    TEST_ASSERT_EQUAL_HEX8(0x00, out[0]);
    TEST_ASSERT_EQUAL_HEX8(0xFF, out[31]);
    TEST_ASSERT_EQUAL_HEX8(0xAA, out[26]);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);   /* the test server writes to peers that may have gone */
    snprintf(s_dir, sizeof s_dir, "/tmp/ll-tls-test-XXXXXX");
    if (!mkdtemp(s_dir)) return 2;
    snprintf(ca, sizeof ca, "%s/ca.pem", s_dir);
    snprintf(other_ca, sizeof other_ca, "%s/other-ca.pem", s_dir);
    snprintf(srv_crt, sizeof srv_crt, "%s/srv.pem", s_dir);
    snprintf(srv_key, sizeof srv_key, "%s/srv.key", s_dir);
    snprintf(cli_crt, sizeof cli_crt, "%s/cli.pem", s_dir);
    snprintf(cli_key, sizeof cli_key, "%s/cli.key", s_dir);

    UNITY_BEGIN();
    make_ca("ca");
    make_ca("other-ca");
    make_leaf("srv", "ll-master", "DNS:ll-master", "ca");
    make_leaf("cli", "node-1", "URI:urn:lunalink:node:node-1", "ca");
    RUN_TEST(test_mtls_round_trip_and_node_identity);
    RUN_TEST(test_server_only_tls_without_client_cert);
    RUN_TEST(test_wrong_ca_is_refused);
    RUN_TEST(test_wrong_server_name_is_refused);
    RUN_TEST(test_missing_client_cert_fails_when_required);
    RUN_TEST(test_client_cert_from_untrusted_ca_is_refused_by_server);
    RUN_TEST(test_spki_pin_match_and_mismatch);
    RUN_TEST(test_cert_pin_match_and_mismatch);
    RUN_TEST(test_pin_alone_without_ca_connects_and_wrong_pin_does_not);
    RUN_TEST(test_no_ca_and_no_pin_is_refused);
    RUN_TEST(test_unreachable_server_is_refused);
    RUN_TEST(test_slow_server_cannot_hold_the_handshake_past_the_deadline);
    RUN_TEST(test_parse_pin);
    int rc = UNITY_END();
    char cmd[200];
    snprintf(cmd, sizeof cmd, "rm -rf %s", s_dir);
    if (system(cmd) != 0) rc |= 0;
    return rc;
}
