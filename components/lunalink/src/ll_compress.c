#include <string.h>
#include "lz4.h"
#include "lunalink/ll_compress.h"

/* Only LZ4_decompress_safe is used; the linker drops the rest of lz4.c when sections are collected. */

static int decode_block(const uint8_t *block, size_t block_len, uint32_t expected, uint8_t *out, size_t out_cap)
{
    if (expected == 0 || expected > LL_MAX_PROTOCOL_PAYLOAD || expected > out_cap || block_len > (size_t)INT32_MAX)
        return -1;
    int n = LZ4_decompress_safe((const char *)block, (char *)out, (int)block_len, (int)expected);
    return n == (int)expected ? n : -1;
}

static int decompress_portable(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap)
{
    uint64_t length = 0;
    size_t i = 0;
    for (;; i++) {
        if (i >= in_len || i >= 4) return -1; /* 4 groups of 7 bits cover 4 194 304 */
        length |= (uint64_t)(in[i] & 0x7F) << (7 * i);
        if ((in[i] & 0x80) == 0) { i++; break; }
    }
    if (length == 0 || length > LL_MAX_PROTOCOL_PAYLOAD) return -1;
    return decode_block(in + i, in_len - i, (uint32_t)length, out, out_cap);
}

static int decompress_pickler(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap)
{
    if (in_len < 1 || (in[0] & 0x07) != 0) return -1; /* container version must be 0 */
    static const uint8_t WIDTH[4] = {0, 1, 2, 4};
    size_t w = WIDTH[in[0] >> 6];
    if (in_len < 1 + w) return -1;
    uint32_t diff = 0;
    for (size_t i = 0; i < w; i++) diff |= (uint32_t)in[1 + i] << (8 * i);
    const uint8_t *data = in + 1 + w;
    size_t data_len = in_len - 1 - w;
    if (diff == 0) { /* stored uncompressed */
        if (data_len > out_cap) return -1;
        memcpy(out, data, data_len);
        return (int)data_len;
    }
    if (data_len > LL_MAX_PROTOCOL_PAYLOAD || diff > LL_MAX_PROTOCOL_PAYLOAD) return -1;
    return decode_block(data, data_len, (uint32_t)(data_len + diff), out, out_cap);
}

int ll_payload_decompress(const uint8_t *in, size_t in_len, bool portable, uint8_t *out, size_t out_cap)
{
    return portable ? decompress_portable(in, in_len, out, out_cap) : decompress_pickler(in, in_len, out, out_cap);
}
