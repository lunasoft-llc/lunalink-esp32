#ifndef LUNALINK_LL_MSG_H
#define LUNALINK_LL_MSG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Message payloads, PROTOCOL.md 7. Every message is a MessagePack array indexed by field key. */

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

enum { LL_WRITE_UNKNOWN = 0, LL_WRITE_SUCCEEDED = 1, LL_WRITE_FAILED = 2, LL_WRITE_EXPIRED = 3 };

/* Encoders return the payload length, or 0 if cap is too small. */
size_t ll_msg_hello(uint8_t *out, size_t cap, const ll_hello_t *h);
size_t ll_msg_tag_delta(uint8_t *out, size_t cap, const ll_tag_value_t *items, size_t n,
                        int64_t batch_ts_ms, int64_t seq, bool baseline);
size_t ll_msg_heartbeat(uint8_t *out, size_t cap, const ll_heartbeat_t *hb);
size_t ll_msg_write_ack(uint8_t *out, size_t cap, uint32_t seq_ref, uint8_t status,
                        const char *command_id, const char *error);
size_t ll_msg_ack(uint8_t *out, size_t cap, uint32_t acked_seq);

/* Parsers accept any integer width, ignore extra trailing elements and default missing ones.
   They return false for malformed input or a payload that is not an array. */
bool ll_msg_parse_hello_ack(const uint8_t *p, size_t n, ll_hello_ack_t *out);
bool ll_msg_parse_delta_ack(const uint8_t *p, size_t n, ll_delta_ack_t *out);
/** Also false if ValueBytes is longer than 8 or CommandId is 40 characters or longer. */
bool ll_msg_parse_write_cmd(const uint8_t *p, size_t n, ll_write_cmd_t *out);
bool ll_msg_parse_ack(const uint8_t *p, size_t n, uint32_t *acked_seq);

#ifdef __cplusplus
}
#endif

#endif
