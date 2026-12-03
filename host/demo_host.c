/*
 * The ESP32 demo running on a PC, for the interop run against a real LunaLink master.
 * Environment:
 *   LL_HOST, LL_PORT, LL_TOKEN, LL_NODE_ID, LL_STATE_DIR
 *   LL_FEATURES   comma list of goodbye, lz4, no-crc, master-delta, browse, events (default: none, protocol 1.x)
 *   LL_FLASH_OUTBOX=1   keep the outbox in a segmented log under LL_STATE_DIR/outbox
 *   LL_TLS=1      TLS 1.3, with LL_TLS_CA, LL_TLS_CERT and LL_TLS_KEY (mutual TLS), LL_TLS_SERVER_NAME,
 *                 LL_TLS_PIN (64 hex digits, SHA-256 of the server public key)
 */
#define _POSIX_C_SOURCE 200809L
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "demo_tags.h"
#include "ll_host_port.h"
#include "ll_vfs_segio.h"
#include "lunalink/ll_session.h"

static volatile sig_atomic_t s_stop;
static void on_signal(int sig) { (void)sig; s_stop = 1; }

static const char *env_or(const char *name, const char *def)
{
    const char *v = getenv(name);
    return v && *v ? v : def;
}

static void log_line(void *ctx, const char *msg)
{
    (void)ctx;
    printf("%s\n", msg);
    fflush(stdout);
}

static uint8_t write_and_log(void *ctx, const ll_write_cmd_t *cmd)
{
    uint8_t status = demo_write(ctx, cmd);
    printf("write command=%s status=%u setpoint=%.1f writes=%u\n", cmd->command_id, status, demo_setpoint(),
           demo_write_count());
    fflush(stdout);
    return status;
}

static uint32_t parse_features(const char *list)
{
    static const struct { const char *name; uint32_t bit; } map[] = {
        {"goodbye", LL_FEAT_GOODBYE}, {"lz4", LL_FEAT_LZ4},       {"no-crc", LL_FEAT_NO_CRC},
        {"master-delta", LL_FEAT_MASTER_DELTA}, {"browse", LL_FEAT_BROWSE}, {"events", LL_FEAT_EVENTS},
    };
    uint32_t f = 0;
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
        if (strstr(list, map[i].name)) f |= map[i].bit;
    return f;
}

static void on_remote(void *ctx, const ll_remote_value_t *v)
{
    (void)ctx;
    printf("remote value tag=%02x%02x%02x%02x\n", v->tag_id[0], v->tag_id[1], v->tag_id[2], v->tag_id[3]);
    fflush(stdout);
}

static void on_event_ack(void *ctx, const ll_event_ack_t *ack)
{
    (void)ctx;
    printf("event acknowledged by %s\n", ack->acked_by);
    fflush(stdout);
}

static size_t subscriptions(void *ctx, uint8_t (*ids)[16], size_t cap)
{
    (void)ctx;
    ll_tag_info_t info;
    size_t n = 0;
    for (size_t i = 0; n < cap && demo_tag_info(NULL, i, &info); i++) memcpy(ids[n++], info.tag_id, 16);
    return n;
}

static void publish_event(ll_session_t *s, int64_t now_ms, unsigned counter)
{
    ll_event_t e = {0};
    e.event_id[0] = (uint8_t)counter;
    e.event_id[1] = 0xE0;
    e.severity = 100;
    e.active = true;
    snprintf(e.message, sizeof e.message, "demo event %u", counter);
    snprintf(e.category, sizeof e.category, "demo");
    e.ts_ms = now_ms;
    ll_session_publish_event(s, &e);
}

int main(void)
{
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);

    static char seq_path[256], cmd_path[256];
    const char *dir = env_or("LL_STATE_DIR", "/tmp");
    snprintf(seq_path, sizeof seq_path, "%s/lunalink-seq", dir);
    snprintf(cmd_path, sizeof cmd_path, "%s/lunalink-cmds", dir);

    ll_clock_t clock = ll_host_clock();
    demo_init((uint32_t)clock.mono_ms(NULL));

    ll_config_t cfg = {
        .host = env_or("LL_HOST", "127.0.0.1"),
        .port = (uint16_t)atoi(env_or("LL_PORT", "7788")),
        .node_id = env_or("LL_NODE_ID", "esp32-demo-node"),
        .node_name = "ESP32 Demo Node (host)",
        .auth_token = env_or("LL_TOKEN", "change-me-local-only"),
        .version = "0.2.0",
        .max_payload = 1024,
        .ack_timeout_ms = 5000,
        .features = parse_features(env_or("LL_FEATURES", "")),
    };
    ll_transport_t transport = ll_host_socket_transport();
    static uint8_t pin[32];
    if (atoi(env_or("LL_TLS", "0"))) {
        ll_host_tls_config_t tls = {
            .ca_file = getenv("LL_TLS_CA"),
            .cert_file = getenv("LL_TLS_CERT"),
            .key_file = getenv("LL_TLS_KEY"),
            .server_name = getenv("LL_TLS_SERVER_NAME"),
        };
        const char *hex = getenv("LL_TLS_PIN");
        if (hex && *hex) {
            if (!ll_host_tls_parse_pin(hex, pin)) { fprintf(stderr, "LL_TLS_PIN must be 64 hex digits\n"); return 2; }
            tls.pin_kind = LL_HOST_TLS_PIN_SPKI;
            tls.pin_sha256 = pin;
        }
        transport = ll_host_tls_transport(&tls);
    }
    static ll_session_t session;
    ll_session_init(&session, &cfg, transport, clock, ll_host_seq_store(seq_path), ll_host_cmd_store(cmd_path),
                    (ll_callbacks_t){demo_snapshot, write_and_log, log_line, NULL});
    ll_session_set_feature_callbacks(&session, (ll_feature_callbacks_t){.on_remote = on_remote,
                                                                       .on_event_ack = on_event_ack,
                                                                       .tag_info = demo_tag_info,
                                                                       .subscriptions = subscriptions});
    static ll_dq_t dq;
    static ll_vfs_segio_t segio;
    if (atoi(env_or("LL_FLASH_OUTBOX", "0"))) {
        char outbox_dir[300];
        snprintf(outbox_dir, sizeof outbox_dir, "%s/outbox", dir);
        if (!ll_dq_open(&dq, ll_vfs_segio_init(&segio, outbox_dir), 8192, 16)) {
            fprintf(stderr, "durable outbox unavailable\n");
            return 2;
        }
        ll_session_set_outbox_store(&session, ll_dq_store(&dq));
        printf("demo_host: durable outbox, %u batches recovered\n", (unsigned)dq.recovered_count);
    }
    printf("demo_host: node %s -> %s:%u\n", cfg.node_id, cfg.host, (unsigned)cfg.port);
    fflush(stdout);

    uint32_t next_publish = clock.mono_ms(NULL);
    unsigned ticks = 0;
    while (!s_stop) {
        ll_session_poll(&session, 50);
        ll_state_t st = ll_session_state(&session);
        if (st == LL_ST_DISCONNECTED || st == LL_ST_BACKOFF) nanosleep(&(struct timespec){0, 50 * 1000000L}, NULL);
        uint32_t now = clock.mono_ms(NULL);
        if ((int32_t)(now - next_publish) >= 0) {
            next_publish = now + 1000;
            ll_tag_value_t values[DEMO_TAG_COUNT];
            size_t n = demo_sample(clock.unix_ms(NULL), values);
            if (!ll_session_publish(&session, values, n)) log_line(NULL, "publish refused");
            if ((cfg.features & LL_FEAT_EVENTS) && ++ticks % 5 == 0) publish_event(&session, clock.unix_ms(NULL), ticks);
        }
    }
    if (cfg.features & LL_FEAT_GOODBYE) {
        ll_session_stop(&session, "shutdown");
        printf("demo_host: goodbye sent\n");
    }
    return 0;
}
