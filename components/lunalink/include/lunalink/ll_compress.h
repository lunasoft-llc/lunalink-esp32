#ifndef LUNALINK_LL_COMPRESS_H
#define LUNALINK_LL_COMPRESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Largest uncompressed payload a container may announce (PROTOCOL.md 3 and 4.2.1). */
#define LL_MAX_PROTOCOL_PAYLOAD 4194304u

/**
 * Decompresses the payload of a frame with the Compressed flag (PROTOCOL.md 4.2). With `portable` (the
 * `lz4-block` capability was negotiated) the payload is [ULEB128 length][raw LZ4 block]; otherwise it is
 * the K4os LZ4Pickler container of revision 1.x. Returns the number of bytes written to out, or -1 if the
 * payload is malformed, does not decompress to exactly the announced length, or needs more than out_cap.
 */
int ll_payload_decompress(const uint8_t *in, size_t in_len, bool portable, uint8_t *out, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif
