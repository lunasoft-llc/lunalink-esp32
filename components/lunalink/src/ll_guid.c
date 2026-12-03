#include <stddef.h>
#include "lunalink/ll_guid.h"

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool ll_guid_parse(const char *text, uint8_t out[16])
{
    /* Byte i of the text form goes to wire position ORDER[i] (.NET order: groups 1-3 reversed). */
    static const uint8_t ORDER[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
    if (text == NULL) return false;

    uint8_t bytes[16];
    size_t pos = 0;
    for (int i = 0; i < 16; i++) {
        if ((i == 4 || i == 6 || i == 8 || i == 10) && text[pos++] != '-') return false;
        int hi = hex_value(text[pos]);
        int lo = hi < 0 ? -1 : hex_value(text[pos + 1]);
        if (lo < 0) return false;
        bytes[i] = (uint8_t)(hi << 4 | lo);
        pos += 2;
    }
    if (text[pos] != '\0') return false;

    for (int i = 0; i < 16; i++) out[ORDER[i]] = bytes[i];
    return true;
}

void ll_guid_format(const uint8_t wire[16], char out[37])
{
    static const uint8_t ORDER[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
    static const char HEX[] = "0123456789abcdef";
    size_t pos = 0;
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out[pos++] = '-';
        uint8_t b = wire[ORDER[i]];
        out[pos++] = HEX[b >> 4];
        out[pos++] = HEX[b & 15];
    }
    out[pos] = '\0';
}
