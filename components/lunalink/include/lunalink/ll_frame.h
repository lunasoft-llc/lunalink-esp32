#ifndef LUNALINK_LL_FRAME_H
#define LUNALINK_LL_FRAME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Frame layout, PROTOCOL.md 3: [MAGIC:4][VERSION:1][TYPE:1][FLAGS:1][SEQ:4][LEN:4][PAYLOAD][CRC16:2], big-endian. */
#define LL_MAGIC 0x4C4C4E4Bu
#define LL_PROTOCOL_VERSION 1
#define LL_HEADER_SIZE 15
#define LL_FRAME_OVERHEAD 17

enum { LL_FLAG_COMPRESSED = 0x01, LL_FLAG_REQUIRES_ACK = 0x02 };

enum {
    LL_MSG_HELLO = 0x01,
    LL_MSG_HELLO_ACK = 0x02,
    LL_MSG_TAG_DELTA = 0x03,
    LL_MSG_TAG_WRITE_CMD = 0x04,
    LL_MSG_TAG_WRITE_ACK = 0x05,
    LL_MSG_HEARTBEAT = 0x06,
    LL_MSG_HEARTBEAT_ACK = 0x07,
    LL_MSG_SNAPSHOT_REQ = 0x08,
    LL_MSG_SNAPSHOT_RESP = 0x09,
    LL_MSG_SUBSCRIBE = 0x0A,
    LL_MSG_ERROR = 0x0B,
    LL_MSG_PING = 0x0C,
    LL_MSG_PONG = 0x0D,
    LL_MSG_ACK = 0x0E,
    LL_MSG_TAG_DELTA_ACK = 0x0F,
    LL_MSG_GOODBYE = 0x12,
    LL_MSG_BROWSE_REQ = 0x13,
    LL_MSG_BROWSE_RESP = 0x14,
    LL_MSG_EVENT_ACK = 0x15
};

typedef struct {
    uint8_t version;
    uint8_t type;
    uint8_t flags;
    uint32_t seq;
    uint32_t payload_len;
} ll_header_t;

typedef enum { LL_HDR_OK, LL_HDR_BAD_MAGIC, LL_HDR_TOO_LARGE, LL_HDR_BAD_VERSION } ll_hdr_result_t;

/** Writes a complete frame into out. Returns its total length, or 0 if cap is too small. */
size_t ll_frame_encode(uint8_t type, uint8_t flags, uint32_t seq, const uint8_t *payload, size_t len,
                       uint8_t *out, size_t cap);

/**
 * Decodes the 15-byte header. Checks in order: magic, frame Version (only LL_PROTOCOL_VERSION is accepted,
 * PROTOCOL.md 3 and 13), then a payload longer than max_payload (LL_HDR_TOO_LARGE).
 */
ll_hdr_result_t ll_header_decode(const uint8_t *hdr, uint32_t max_payload, ll_header_t *out);

/** Overwrites the CRC of a complete frame with 0x0000, as allowed after `no-crc` was negotiated (PROTOCOL.md 3.3). */
void ll_frame_clear_crc(uint8_t *frame, size_t total_len);

/** True if the CRC at the end of a complete frame of total_len bytes matches. */
bool ll_frame_crc_ok(const uint8_t *frame, size_t total_len);

#ifdef __cplusplus
}
#endif

#endif
