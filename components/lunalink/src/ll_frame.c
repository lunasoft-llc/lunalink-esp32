#include <string.h>
#include "lunalink/ll_crc16.h"
#include "lunalink/ll_frame.h"

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static uint32_t get_u32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

size_t ll_frame_encode(uint8_t type, uint8_t flags, uint32_t seq, const uint8_t *payload, size_t len,
                       uint8_t *out, size_t cap)
{
    if (cap < LL_FRAME_OVERHEAD || len > cap - LL_FRAME_OVERHEAD) return 0;
    put_u32(out, LL_MAGIC);
    out[4] = LL_PROTOCOL_VERSION;
    out[5] = type;
    out[6] = flags;
    put_u32(out + 7, seq);
    put_u32(out + 11, (uint32_t)len);
    if (len > 0) memcpy(out + LL_HEADER_SIZE, payload, len);
    uint16_t crc = ll_crc16(out, LL_HEADER_SIZE + len);
    out[LL_HEADER_SIZE + len] = (uint8_t)(crc >> 8);
    out[LL_HEADER_SIZE + len + 1] = (uint8_t)crc;
    return LL_FRAME_OVERHEAD + len;
}

ll_hdr_result_t ll_header_decode(const uint8_t *hdr, uint32_t max_payload, ll_header_t *out)
{
    if (get_u32(hdr) != LL_MAGIC) return LL_HDR_BAD_MAGIC;
    out->version = hdr[4];
    if (hdr[4] != LL_PROTOCOL_VERSION) return LL_HDR_BAD_VERSION;
    out->type = hdr[5];
    out->flags = hdr[6];
    out->seq = get_u32(hdr + 7);
    out->payload_len = get_u32(hdr + 11);
    return out->payload_len > max_payload ? LL_HDR_TOO_LARGE : LL_HDR_OK;
}

void ll_frame_clear_crc(uint8_t *frame, size_t total_len)
{
    if (total_len < LL_FRAME_OVERHEAD) return;
    frame[total_len - 2] = 0;
    frame[total_len - 1] = 0;
}

bool ll_frame_crc_ok(const uint8_t *frame, size_t total_len)
{
    if (total_len < LL_FRAME_OVERHEAD) return false;
    size_t data_len = total_len - 2;
    uint16_t expected = (uint16_t)((frame[data_len] << 8) | frame[data_len + 1]);
    return ll_crc16(frame, data_len) == expected;
}
