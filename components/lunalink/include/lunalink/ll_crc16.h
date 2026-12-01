#ifndef LUNALINK_LL_CRC16_H
#define LUNALINK_LL_CRC16_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, no final XOR (PROTOCOL.md 3.3). */
uint16_t ll_crc16(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif
