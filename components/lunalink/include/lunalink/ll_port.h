#ifndef LUNALINK_LL_PORT_H
#define LUNALINK_LL_PORT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Platform interfaces. The core never touches sockets, flash or clocks directly; each port
 * (ESP-IDF, host) supplies these.
 */

/** Persistent storage for the sequence high-water mark. load returns false if nothing is stored yet. */
typedef struct {
    bool (*load)(void *ctx, uint64_t *hwm);
    bool (*save)(void *ctx, uint64_t hwm);
    void *ctx;
} ll_seq_store_t;

#ifdef __cplusplus
}
#endif

#endif
