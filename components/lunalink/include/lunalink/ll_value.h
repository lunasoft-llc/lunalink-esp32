#ifndef LUNALINK_LL_VALUE_H
#define LUNALINK_LL_VALUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Data types and quality codes, PROTOCOL.md 5.3 and 5.4. */
enum { LL_DT_BOOL = 0, LL_DT_FLOAT32 = 5, LL_DT_FLOAT64 = 6 };
enum { LL_Q_GOOD = 1, LL_Q_BAD = 2, LL_Q_UNCERTAIN = 3, LL_Q_NOT_CONNECTED = 4 };

/** IEEE 754 binary64, big-endian. */
void ll_value_put_f64(double v, uint8_t out[8]);

/** Reads a Float32 (4 bytes) or Float64 (8 bytes) value. False for any other type or length. */
bool ll_value_get_number(const uint8_t *bytes, size_t len, uint8_t data_type, double *out);

#ifdef __cplusplus
}
#endif

#endif
