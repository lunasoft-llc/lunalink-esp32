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

#define LL_EVENT_QUEUE 16                        /* events waiting for a master that supports events-v1 */
#define LL_BASELINE_EVENTS 6                     /* events a resync baseline carries; more follow in later batches */
#define LL_ERROR_CLOSE_MS 2000                   /* after an Error from the master, wait this long for it to close */

typedef enum { LL_ST_DISCONNECTED, LL_ST_WAIT_HELLO_ACK, LL_ST_ESTABLISHED, LL_ST_BACKOFF, LL_ST_STOPPED } ll_state_t;

typedef struct {
    const char *host;
    uint16_t port;
    const char *node_id, *node_name, *auth_token, *version;
    uint16_t max_payload;       /* announced as max-payload=<n>; 512..LL_SESSION_MAX_PAYLOAD */
    uint32_t ack_timeout_ms;    /* TagDeltaAck timeout, 5000 by default */
    uint32_t features;          /* LL_FEAT_* to offer; 0 keeps the revision 1.1 behaviour. LL_FEAT_ALL for everything. */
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

/** Callbacks of the optional features (ll_config_t.features), set with ll_session_set_feature_callbacks. All optional. */
typedef struct {
    void *ctx;
    /** LL_FEAT_MASTER_DELTA: a value of another node, sent by the master for a tag returned by `subscriptions`. */
    void (*on_remote)(void *ctx, const ll_remote_value_t *v);
    /** LL_FEAT_EVENTS: an operator acknowledged an event. */
    void (*on_event_ack)(void *ctx, const ll_event_ack_t *ack);
    /** LL_FEAT_BROWSE: metadata of the tag at index (0, 1, ...). False when index is past the last tag. */
    bool (*tag_info)(void *ctx, size_t index, ll_tag_info_t *out);
    /** LL_FEAT_MASTER_DELTA: writes the IDs of the tags this node wants from the master, returns how many (<= cap). */
    size_t (*subscriptions)(void *ctx, uint8_t (*ids)[16], size_t cap);
} ll_feature_callbacks_t;

typedef struct ll_session {
    ll_config_t cfg;
    ll_transport_t t;
    ll_clock_t clock;
    ll_cmd_store_t cmds;
    ll_callbacks_t cb;
    ll_feature_callbacks_t fcb;
    ll_seq_store_t seq_store;
    ll_seq_t seq;
    bool seq_ready;              /* allocator initialised (first publish, once the clock is valid) */
    bool seq_ok;
    ll_outbox_t outbox;
    ll_state_t state;
    char cap_max_payload[24];

    ll_outbox_store_t store;     /* durable backing store, store.append == NULL when none */
    bool backlog;                /* the store holds batches that are not in the RAM ring yet */
    int64_t latest_seq;          /* newest sequence queued, -1 if none (valid with a store) */
    uint32_t store_dropped_seen;
    uint32_t offered, active;    /* LL_FEAT_* offered in Hello, and agreed by the master */
    bool no_crc;                 /* CRC is neither written nor checked on this connection */
    bool peer_error;             /* the master sent Error; expect it to close */
    uint32_t peer_error_ms;
    ll_event_t events[LL_EVENT_QUEUE];   /* events not yet in a batch */
    uint8_t event_count;
    uint32_t events_dropped;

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

/** Registers the callbacks of the optional features. Call after ll_session_init, before the first poll. */
void ll_session_set_feature_callbacks(ll_session_t *s, ll_feature_callbacks_t cb);

/**
 * Attaches a durable outbox (see ll_dq_open). Call once after ll_session_init, before the first poll or publish.
 * Batches recovered from the store are queued for delivery at once.
 */
void ll_session_set_outbox_store(ll_session_t *s, ll_outbox_store_t store);

/**
 * Queues an event (PROTOCOL.md 5.6). It is sent in a TagDelta batch only to a master that returned `events-v1`;
 * until then it waits in a queue of LL_EVENT_QUEUE events in RAM (the oldest is dropped when it is full).
 * False if the event is invalid. Needs LL_FEAT_EVENTS in the configuration.
 */
bool ll_session_publish_event(ll_session_t *s, const ll_event_t *e);

/**
 * Planned stop (service stop, reconfiguration, firmware update): sends Goodbye with the reason if the master
 * agreed to `goodbye`, closes the connection and stops reconnecting until ll_session_start. Batches stay in
 * the outbox. Returns true if Goodbye was sent.
 */
bool ll_session_stop(ll_session_t *s, const char *reason);

/** Ends the stop state: the session reconnects on the next poll. */
void ll_session_start(ll_session_t *s);

/** LL_FEAT_* that the current connection agreed on (0 when not established). */
uint32_t ll_session_active_features(const ll_session_t *s);

#ifdef __cplusplus
}
#endif

#endif
