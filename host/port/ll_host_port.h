#ifndef LL_HOST_PORT_H
#define LL_HOST_PORT_H

#include <stdbool.h>
#include <stdint.h>
#include "lunalink/ll_port.h"

/* Host (POSIX) implementations of the LunaLink port interfaces, used by demo_host. */
ll_transport_t ll_host_socket_transport(void);
ll_clock_t ll_host_clock(void);

/* ---------- TLS 1.3 (OpenSSL), same semantics as ll_esp_tls_transport ---------- */

typedef enum { LL_HOST_TLS_PIN_NONE = 0, LL_HOST_TLS_PIN_SPKI, LL_HOST_TLS_PIN_CERT } ll_host_tls_pin_t;

typedef struct {
    const char *ca_file;        /* PEM; without it a pin is required and is the only proof of identity */
    const char *cert_file;      /* client certificate chain (PEM) for mutual TLS */
    const char *key_file;       /* client private key (PEM) */
    const char *server_name;    /* name the server certificate must carry (the host if NULL) */
    ll_host_tls_pin_t pin_kind;
    const uint8_t *pin_sha256;  /* 32 bytes */
    uint32_t handshake_timeout_ms;   /* total time for the TLS handshake, 15000 if 0 */
} ll_host_tls_config_t;

/** TLS 1.3 only. The config is copied; the strings and the pin must stay valid while the transport is used. */
ll_transport_t ll_host_tls_transport(const ll_host_tls_config_t *cfg);

/** 64 hex digits to 32 bytes. */
bool ll_host_tls_parse_pin(const char *hex, uint8_t out[32]);
ll_seq_store_t ll_host_seq_store(const char *path);
ll_cmd_store_t ll_host_cmd_store(const char *path);

#endif
