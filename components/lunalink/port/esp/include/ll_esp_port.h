#ifndef LL_ESP_PORT_H
#define LL_ESP_PORT_H

#include <stdbool.h>
#include <stdint.h>
#include "lunalink/ll_outbox.h"
#include "lunalink/ll_port.h"

/* ESP-IDF implementations of the LunaLink port interfaces. nvs_flash_init() must have run first. */

/** TCP transport over lwIP sockets (plaintext: the auth token travels in clear text, use only on a trusted network). */
ll_transport_t ll_esp_transport(void);

/** gettimeofday (set by SNTP) and esp_timer. */
ll_clock_t ll_esp_clock(void);

/** Sequence high-water mark in NVS namespace "lunalink", key "hwm". */
ll_seq_store_t ll_esp_seq_store(void);

/** Last 16 write command results in NVS namespace "lunalink", blob "cmds"; the oldest is evicted. */
ll_cmd_store_t ll_esp_cmd_store(void);

/* ---------- TLS 1.3 (esp-tls / mbedTLS) ---------- */

typedef enum {
    LL_TLS_PIN_NONE = 0,
    LL_TLS_PIN_SPKI,    /* SHA-256 of the server SubjectPublicKeyInfo (DER): survives certificate renewal */
    LL_TLS_PIN_CERT     /* SHA-256 of the server certificate (DER) */
} ll_tls_pin_t;

/**
 * TLS settings. The strings and the pin must stay valid while the transport is in use (use static data).
 * Verification: the server certificate must chain to ca_pem and match server_name (the master host if NULL).
 * With no ca_pem the connection is only accepted if a pin is set and the build allows skipping chain
 * verification (CONFIG_ESP_TLS_INSECURE and CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY); the pin then is the only
 * proof of the server identity. A pin, when set, is always checked in addition to the chain.
 * Mutual TLS: client_cert_pem and client_key_pem (PEM, NUL-terminated). The master binds the certificate to the
 * node through its CN or a SAN URI urn:lunalink:node:<NodeId> (PROTOCOL.md 11.1).
 */
typedef struct {
    const char *ca_pem;
    const char *client_cert_pem;
    const char *client_key_pem;
    const char *server_name;
    ll_tls_pin_t pin_kind;
    const uint8_t *pin_sha256;   /* 32 bytes, required when pin_kind != LL_TLS_PIN_NONE */
} ll_esp_tls_config_t;

/**
 * TLS 1.3 transport (only TLS 1.3 is offered, PROTOCOL.md 2). Needs CONFIG_MBEDTLS_SSL_PROTO_TLS1_3=y; without
 * it connect fails with a log message. The transport reports itself as secure, which lets the session offer `no-crc`.
 */
ll_transport_t ll_esp_tls_transport(const ll_esp_tls_config_t *cfg);

/* ---------- durable outbox on LittleFS ---------- */

typedef struct {
    const char *base_path;         /* VFS mount point, "/lunalink" if NULL */
    const char *partition_label;   /* data partition of subtype spiffs holding LittleFS, "lunalink" if NULL */
    bool format_if_mount_failed;   /* format a blank or damaged partition (the outbox is then empty) */
    uint32_t segment_bytes;        /* size of one log segment, 8192 if 0 */
    uint8_t max_segments;          /* bound of the log: max_segments * segment_bytes, 16 if 0 (128 KB) */
} ll_esp_outbox_config_t;

/**
 * Mounts LittleFS, recovers the log (torn records of a power loss are skipped) and returns the store to pass to
 * ll_session_set_outbox_store. When the log is full the oldest segment is dropped and counted (see ll_dq.h).
 * Size the partition with headroom, at least 2 * max_segments * segment_bytes. False if mounting or recovery fails.
 * Call once; the returned store uses static memory.
 */
bool ll_esp_outbox_init(const ll_esp_outbox_config_t *cfg, ll_outbox_store_t *out);

#endif
