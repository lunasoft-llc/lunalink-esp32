#ifndef LUNALINK_LL_CRC32_H
#define LUNALINK_LL_CRC32_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** CRC-32 (IEEE 802.3, reflected, as in zlib). Protects records of the durable outbox, not the wire protocol. */
uint32_t ll_crc32(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif
