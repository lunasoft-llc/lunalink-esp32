/* libFuzzer: frame header, CRC check and payload decompression on arbitrary bytes. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "lunalink/ll_compress.h"
#include "lunalink/ll_frame.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1) return 0;
    uint8_t mode = data[0];
    const uint8_t *p = data + 1;
    size_t n = size - 1;

    if (n >= LL_HEADER_SIZE) {
        ll_header_t h;
        uint32_t max_payload = (uint32_t)(mode & 0x3F) * 64u + 64u;
        if (ll_header_decode(p, max_payload, &h) == LL_HDR_OK && (size_t)h.payload_len + LL_FRAME_OVERHEAD <= n) {
            size_t total = (size_t)h.payload_len + LL_FRAME_OVERHEAD;
            (void)ll_frame_crc_ok(p, total);
            uint8_t *copy = malloc(total);   /* exact size so ASan sees any overread */
            if (copy) {
                memcpy(copy, p, total);
                ll_frame_clear_crc(copy, total);
                (void)ll_frame_crc_ok(copy, total);
                free(copy);
            }
        }
    }

    /* Decompression in both containers, with output buffers of the exact capacity. */
    size_t cap = (size_t)(mode >> 2) * 16u + 16u;
    uint8_t *out = malloc(cap);
    uint8_t *in = malloc(n ? n : 1);
    if (out && in) {
        memcpy(in, p, n);
        (void)ll_payload_decompress(in, n, (mode & 1) != 0, out, cap);
    }
    free(out);
    free(in);

    /* Encode then decode must round trip for any payload size that fits. */
    if (n > 0 && n < 4096) {
        uint8_t frame[4096 + LL_FRAME_OVERHEAD];
        size_t len = ll_frame_encode(mode, mode, (uint32_t)n, p, n, frame, sizeof frame);
        if (len != n + LL_FRAME_OVERHEAD) abort();
        ll_header_t h;
        if (ll_header_decode(frame, 4096, &h) != LL_HDR_OK || h.payload_len != n || !ll_frame_crc_ok(frame, len)) abort();
    }
    return 0;
}
