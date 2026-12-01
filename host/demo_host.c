/*
 * The ESP32 demo running on a PC, for the interop run against a real LunaLink master.
 * Environment: LL_HOST, LL_PORT, LL_TOKEN, LL_NODE_ID, LL_STATE_DIR.
 */
#define _POSIX_C_SOURCE 200809L
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "demo_tags.h"
#include "ll_host_port.h"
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
        .version = "0.1.0",
        .max_payload = 1024,
        .ack_timeout_ms = 5000,
    };
    static ll_session_t session;
    ll_session_init(&session, &cfg, ll_host_socket_transport(), clock, ll_host_seq_store(seq_path),
                    ll_host_cmd_store(cmd_path), (ll_callbacks_t){demo_snapshot, write_and_log, log_line, NULL});
    printf("demo_host: node %s -> %s:%u\n", cfg.node_id, cfg.host, (unsigned)cfg.port);
    fflush(stdout);

    uint32_t next_publish = clock.mono_ms(NULL);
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
        }
    }
    return 0;
}
