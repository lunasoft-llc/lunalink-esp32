#ifndef LUNALINK_LL_MSG_H
#define LUNALINK_LL_MSG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Message payloads, PROTOCOL.md 7. Every message is a MessagePack array indexed by field key. */

/** Optional features negotiated with capability tokens (PROTOCOL.md 6.4). Bits of ll_config_t.features and of the master's reply. */
enum {
    LL_FEAT_GOODBYE = 1u << 0,       /* `goodbye`: Goodbye before a planned close */
    LL_FEAT_LZ4 = 1u << 1,           /* `lz4-block`, and decompression of master frames (instead of `no-compression`) */
    LL_FEAT_NO_CRC = 1u << 2,        /* `no-crc`, offered only when the transport is TLS */
    LL_FEAT_MASTER_DELTA = 1u << 3,  /* `master-delta`: master to node TagDelta, needs ll_callbacks_t.on_remote */
    LL_FEAT_BROWSE = 1u << 4,        /* `browse-v1`: answers BrowseReq from ll_callbacks_t.tag_info */
    LL_FEAT_EVENTS = 1u << 5,        /* `events-v1`: EventItem in TagDelta key 4 */
    LL_FEAT_ALL = 0x3Fu
};

/** One tag value (TagDeltaItem). value_len == 0 encodes a null value. name may be NULL. */
typedef struct {
    uint8_t tag_id[16];
    uint8_t data_type;
    uint8_t value[8];
    uint8_t value_len;
    uint8_t quality;
    int64_t ts_ms;
    const char *name;
} ll_tag_value_t;

/** A discrete event (EventItem, PROTOCOL.md 5.6). Self-contained: strings are copied into the outbox. */
#define LL_EVENT_MESSAGE_MAX 64   /* bytes including the terminator */
#define LL_EVENT_CATEGORY_MAX 16
typedef struct {
    uint8_t event_id[16];
    bool has_source;
    uint8_t source_tag[16];
    uint16_t severity;           /* 1..1000 */
    char message[LL_EVENT_MESSAGE_MAX];
    int64_t ts_ms;
    char category[LL_EVENT_CATEGORY_MAX];   /* empty is sent as nil */
    bool requires_ack;
    bool active;
} ll_event_t;

typedef struct {
    const char *node_id, *node_name, *version, *auth_token;
    const char *const *caps;
    size_t cap_count;
    int64_t ts_ms;
} ll_hello_t;

/** Heartbeat keys 0..10; key 8 (LastSuccessfulSyncMs) is sent as nil. */
typedef struct {
    int64_t ts_ms;
    int32_t devices;
    float cpu;
    int64_t free_mem;
    int64_t pending_batches, pending_values, pending_bytes;
    double oldest_age_s;
    int64_t connected_at_ms, reconnects;
} ll_heartbeat_t;

typedef struct {
    bool accepted;
    bool caps_v1;
    int32_t heartbeat_s;
    char reject_reason[64];
    uint32_t features;                 /* LL_FEAT_* tokens the master returned */
    uint8_t supported_versions[8];     /* key 6, informative; entries beyond 8 are ignored */
    uint8_t supported_version_count;
} ll_hello_ack_t;

typedef struct {
    int64_t seq;
    bool accepted;
    int64_t expected;
    bool duplicate;
} ll_delta_ack_t;

typedef struct {
    uint32_t seq_ref;
    uint8_t tag_id[16];
    uint8_t data_type;
    uint8_t value[8];
    uint8_t value_len;
    char command_id[40];
    int64_t expires_ms;
    bool query_only;
} ll_write_cmd_t;

/** A value of a master to node TagDelta. value points into the received payload and is valid during the callback. */
typedef struct {
    uint8_t tag_id[16];
    uint8_t data_type;
    const uint8_t *value;
    size_t value_len;
    uint8_t quality;
    int64_t ts_ms;
} ll_remote_value_t;

/** EventAck, PROTOCOL.md 7.20. */
typedef struct {
    uint8_t event_id[16];
    char acked_by[40];
    int64_t acked_at_ms;
} ll_event_ack_t;

/** BrowseReq, PROTOCOL.md 7.18. */
typedef struct {
    char request_id[48];
    int32_t offset;
    int32_t max_items;
    bool has_prefix;
    char path_prefix[64];
    bool prefix_too_long;     /* PathPrefix did not fit path_prefix: the request cannot be honoured */
} ll_browse_req_t;

/** Metadata of one tag for BrowseResp (TagInventory keys 0..12, PROTOCOL.md 7.7). NULL strings are sent as "" (path: nil). */
typedef struct {
    uint8_t tag_id[16];
    const char *name, *description, *unit, *path;
    char current_value[32];   /* text form; empty is sent as nil */
    uint8_t quality;
    uint8_t data_type;
    int64_t ts_ms;
    bool has_range;
    double range_low, range_high;
    bool writable;
    bool has_deadband;
    double deadband;
} ll_tag_info_t;

enum { LL_WRITE_UNKNOWN = 0, LL_WRITE_SUCCEEDED = 1, LL_WRITE_FAILED = 2, LL_WRITE_EXPIRED = 3 };

/* Encoders return the payload length, or 0 if cap is too small. */
size_t ll_msg_hello(uint8_t *out, size_t cap, const ll_hello_t *h);
size_t ll_msg_tag_delta(uint8_t *out, size_t cap, const ll_tag_value_t *items, size_t n,
                        int64_t batch_ts_ms, int64_t seq, bool baseline);
/** As ll_msg_tag_delta, with Events in key 4 (a 5 element array) when ne > 0. */
size_t ll_msg_tag_delta_ex(uint8_t *out, size_t cap, const ll_tag_value_t *items, size_t n,
                           const ll_event_t *events, size_t ne, int64_t batch_ts_ms, int64_t seq, bool baseline);
size_t ll_msg_heartbeat(uint8_t *out, size_t cap, const ll_heartbeat_t *hb);
size_t ll_msg_write_ack(uint8_t *out, size_t cap, uint32_t seq_ref, uint8_t status,
                        const char *command_id, const char *error);
size_t ll_msg_ack(uint8_t *out, size_t cap, uint32_t acked_seq);
/** Error (0x0B): code and a message of at most 200 characters (longer text is truncated). */
size_t ll_msg_error(uint8_t *out, size_t cap, int32_t code, const char *message);
/** Goodbye (0x12): reason of at most 200 characters, nil if NULL. */
size_t ll_msg_goodbye(uint8_t *out, size_t cap, const char *reason);
/** Subscribe (0x0A) for n tag IDs. */
size_t ll_msg_subscribe(uint8_t *out, size_t cap, const uint8_t (*tag_ids)[16], size_t n);
/** One TagInventory array (7.7), used to measure how many tags fit into a BrowseResp. */
size_t ll_msg_tag_info(uint8_t *out, size_t cap, const ll_tag_info_t *t);
/** Source of the tags of a BrowseResp: fills out for tag i (0 <= i < count). */
typedef bool (*ll_tag_info_fn)(void *ctx, size_t i, ll_tag_info_t *out);
/** BrowseResp (0x14) with `count` tags taken from fn. A non-NULL error is sent with no tags. */
size_t ll_msg_browse_resp(uint8_t *out, size_t cap, const char *request_id, ll_tag_info_fn fn, void *fn_ctx,
                          size_t count, bool has_more, int32_t next_offset, const char *error);

/* Parsers accept any integer width, ignore extra trailing elements and default missing ones.
   They return false for malformed input or a payload that is not an array. */
bool ll_msg_parse_hello_ack(const uint8_t *p, size_t n, ll_hello_ack_t *out);
bool ll_msg_parse_delta_ack(const uint8_t *p, size_t n, ll_delta_ack_t *out);
/** Also false if ValueBytes is longer than 8 or CommandId is 40 characters or longer. */
bool ll_msg_parse_write_cmd(const uint8_t *p, size_t n, ll_write_cmd_t *out);
bool ll_msg_parse_ack(const uint8_t *p, size_t n, uint32_t *acked_seq);
/** Error (0x0B). message is truncated to fit 201 bytes. */
bool ll_msg_parse_error(const uint8_t *p, size_t n, int32_t *code, char message[201]);
bool ll_msg_parse_browse_req(const uint8_t *p, size_t n, ll_browse_req_t *out);
/** False if RequestId is longer than the buffer (the response could not be correlated). */
bool ll_msg_parse_event_ack(const uint8_t *p, size_t n, ll_event_ack_t *out);
/**
 * Master to node TagDelta (7.3): calls fn for every item with a 16 byte TagId. Streams the payload, so the
 * number of items is unlimited. Items with a malformed field are skipped; false if the payload is not a
 * well-formed TagDelta.
 */
bool ll_msg_parse_remote_delta(const uint8_t *p, size_t n, void (*fn)(void *ctx, const ll_remote_value_t *v), void *ctx);

#ifdef __cplusplus
}
#endif

#endif
