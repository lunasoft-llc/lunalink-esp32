#ifndef LUNALINK_LL_SESSION_H
#define LUNALINK_LL_SESSION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lunalink/ll_frame.h"
#include "lunalink/ll_msg.h"
#include "lunalink/ll_outbox.h"
#include "lunalink/ll_port.h"
#include "lunalink/ll_seq.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A LunaLink node session. Single-threaded: call ll_session_publish and ll_session_poll from one task. */

#define LL_SESSION_MAX_PAYLOAD 1024              /* receive and transmit buffer size, bytes of payload */
#define LL_HELLO_TIMEOUT_MS 10000                /* the master closes silent connections after 10 s */
#define LL_SEQ_RESERVE 1000                      /* sequences reserved per high-water-mark write */
#define LL_MIN_VALID_UNIX_MS 1577836800000LL     /* 2020-01-01; earlier means the clock is not set */

typedef enum { LL_ST_DISCONNECTED, LL_ST_WAIT_HELLO_ACK, LL_ST_ESTABLISHED, LL_ST_BACKOFF } ll_state_t;

typedef struct {
    const char *host;
    uint16_t port;
    const char *node_id, *node_name, *auth_token, *version;
    uint16_t max_payload;       /* announced as max-payload=<n>; 512..LL_SESSION_MAX_PAYLOAD */
    uint32_t ack_timeout_ms;    /* TagDeltaAck timeout, 5000 by default */
} ll_config_t;

typedef struct {
    /** Current value of every tag, used for resync baselines. Returns the number written (<= cap). */
    size_t (*snapshot)(void *ctx, ll_tag_value_t *out, size_t cap);
    /** Executes a write. Returns LL_WRITE_SUCCEEDED or LL_WRITE_FAILED. */
    uint8_t (*write)(void *ctx, const ll_write_cmd_t *cmd);
    /** Optional diagnostics. */
    void (*log)(void *ctx, const char *msg);
    void *ctx;
} ll_callbacks_t;

typedef struct ll_session {
    ll_config_t cfg;
    ll_transport_t t;
    ll_clock_t clock;
    ll_cmd_store_t cmds;
    ll_callbacks_t cb;
    ll_seq_store_t seq_store;
    ll_seq_t seq;
    bool seq_ready;              /* allocator initialised (first publish, once the clock is valid) */
    bool seq_ok;
    ll_outbox_t outbox;
    ll_state_t state;
    char cap_max_payload[24];

    uint8_t rx[LL_SESSION_MAX_PAYLOAD + LL_FRAME_OVERHEAD];
    size_t rx_len;
    uint8_t payload[LL_SESSION_MAX_PAYLOAD];
    uint8_t tx[LL_SESSION_MAX_PAYLOAD + LL_FRAME_OVERHEAD];
    uint32_t tx_seq;

    uint32_t state_since_ms;
    uint32_t backoff_until_ms;
    uint8_t connect_failures;

    bool need_baseline;          /* next published batch must be a full-state baseline */
    bool in_flight;
    bool in_flight_is_resync;
    int64_t in_flight_seq;
    uint32_t in_flight_since_ms;
    uint32_t retry_at_ms;
    bool retry_pending;          /* retry_at_ms is meaningful only while a retry is scheduled */
    uint8_t resync_attempts;

    uint32_t heartbeat_ms;
    uint32_t last_heartbeat_ms;
    uint32_t last_rx_ms;         /* last complete frame from the master */
    int64_t connected_at_ms;
    int64_t reconnects;
    bool was_established;
} ll_session_t;

void ll_session_init(ll_session_t *s, const ll_config_t *cfg, ll_transport_t t, ll_clock_t c,
                     ll_seq_store_t seq, ll_cmd_store_t cmds, ll_callbacks_t cb);

/** Queues one batch. False if the clock is not set, n is 0 or above LL_MAX_BATCH_ITEMS, or the sequence store fails. */
bool ll_session_publish(ll_session_t *s, const ll_tag_value_t *items, size_t n);

/** Drives connection, handshake, delivery, heartbeats and incoming commands. Waits up to max_wait_ms for data. */
void ll_session_poll(ll_session_t *s, uint32_t max_wait_ms);

ll_state_t ll_session_state(const ll_session_t *s);

#ifdef __cplusplus
}
#endif

#endif
