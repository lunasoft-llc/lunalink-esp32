#include <string.h>
#include "lunalink/ll_value.h"

void ll_value_put_f64(double v, uint8_t out[8])
{
    uint64_t bits;
    memcpy(&bits, &v, sizeof bits);
    for (int i = 0; i < 8; i++) out[i] = (uint8_t)(bits >> (56 - 8 * i));
}

bool ll_value_get_number(const uint8_t *bytes, size_t len, uint8_t data_type, double *out)
{
    if (data_type == LL_DT_FLOAT64 && len == 8) {
        uint64_t bits = 0;
        for (int i = 0; i < 8; i++) bits = (bits << 8) | bytes[i];
        memcpy(out, &bits, sizeof *out);
        return true;
    }
    if (data_type == LL_DT_FLOAT32 && len == 4) {
        uint32_t bits = ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) | bytes[3];
        float f;
        memcpy(&f, &bits, sizeof f);
        *out = f;
        return true;
    }
    return false;
}
