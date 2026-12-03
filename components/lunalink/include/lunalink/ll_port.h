#ifndef LUNALINK_LL_PORT_H
#define LUNALINK_LL_PORT_H

#include <stdbool.h>
#include <stddef.h>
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

/** Byte stream to the master (TCP, or TLS over TCP). */
typedef struct {
    int (*connect)(void *ctx, const char *host, uint16_t port);                 /* 0 on success */
    int (*send)(void *ctx, const uint8_t *buf, size_t len);                      /* 0 when all bytes are sent */
    int (*recv)(void *ctx, uint8_t *buf, size_t cap, uint32_t timeout_ms);       /* >0 bytes, 0 timeout, <0 closed */
    void (*close)(void *ctx);
    void *ctx;
    /** Optional. True if the open connection is TLS 1.3, which allows `no-crc` (PROTOCOL.md 3.3). Checked after connect. */
    bool (*is_secure)(void *ctx);
} ll_transport_t;

/** Wall clock (Unix milliseconds, for timestamps) and a monotonic millisecond counter (for timers). */
typedef struct {
    int64_t (*unix_ms)(void *ctx);
    uint32_t (*mono_ms)(void *ctx);
    void *ctx;
} ll_clock_t;

/** Persistent results of write commands, keyed by CommandId (PROTOCOL.md 9). */
typedef struct {
    bool (*find)(void *ctx, const char *command_id, uint8_t *status);
    bool (*put)(void *ctx, const char *command_id, uint8_t status);
    void *ctx;
} ll_cmd_store_t;

#ifdef __cplusplus
}
#endif

#endif
