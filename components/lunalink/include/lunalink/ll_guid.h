#ifndef LUNALINK_LL_GUID_H
#define LUNALINK_LL_GUID_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Parses "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx" into the 16 bytes LunaLink sends on the wire, which is
 * .NET Guid.ToByteArray() order: the first three groups little-endian, the last eight bytes as written
 * (PROTOCOL.md 5.2). Returns false for anything else.
 */
bool ll_guid_parse(const char *text, uint8_t out[16]);

#ifdef __cplusplus
}
#endif

#endif
