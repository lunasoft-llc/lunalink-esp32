#ifndef LL_STM32_PORT_H
#define LL_STM32_PORT_H

#include <stdbool.h>
#include <stdint.h>
#include "ll_flash_store.h"
#include "lunalink/ll_port.h"

/*
 * STM32 port: lwIP sockets (BSD socket API, LWIP_SOCKET=1), optional mbedTLS 3.6 TLS 1.3, the STM32 HAL for the
 * monotonic clock and flash. COMPILE-TESTED ONLY: it has never run on hardware (see README "STM32 port").
 *
 * Needs, in the application: lwIP with LWIP_SOCKET, LWIP_DNS and LWIP_SO_RCVTIMEO/SNDTIMEO enabled and the
 * socket API usable from the LunaLink task (an RTOS thread, NO_SYS=0), and "main.h" (the CubeMX header that pulls
 * in the HAL, for HAL_GetTick). For TLS also mbedTLS 3.6 with
 * MBEDTLS_SSL_PROTO_TLS1_3 and a hardware entropy source (MBEDTLS_ENTROPY_HARDWARE_ALT, the RNG peripheral).
 */

/* ---------- transport and clock ---------- */

/** TCP over lwIP sockets (plaintext: the auth token travels in clear text, use only on a trusted network). */
ll_transport_t ll_stm32_transport(void);

/**
 * Clock: the monotonic counter is HAL_GetTick(); wall time comes from `unix_ms` (RTC, SNTP). With NULL the wall
 * clock reads 0, which the core treats as "not set": it keeps collecting but publishes nothing until it is valid.
 */
ll_clock_t ll_stm32_clock(int64_t (*unix_ms)(void));

/* ---------- TLS 1.3 (mbedTLS), build with LL_STM32_TLS ---------- */

typedef enum { LL_STM32_PIN_NONE = 0, LL_STM32_PIN_SPKI, LL_STM32_PIN_CERT } ll_stm32_pin_t;

/** Same meaning as ll_esp_tls_config_t. PEM strings are NUL-terminated, the data must stay valid while in use. */
typedef struct {
    const char *ca_pem;
    const char *client_cert_pem;
    const char *client_key_pem;
    const char *server_name;           /* name the server certificate must carry (the master host if NULL) */
    ll_stm32_pin_t pin_kind;
    const uint8_t *pin_sha256;         /* 32 bytes, required when pin_kind != LL_STM32_PIN_NONE */
} ll_stm32_tls_config_t;

/** TLS 1.3 only. Reports itself as secure, which lets the session offer `no-crc`. */
ll_transport_t ll_stm32_tls_transport(const ll_stm32_tls_config_t *cfg);

/* ---------- flash backed stores (sequence high-water mark, write command results) ---------- */

/**
 * Where the two erase units live. sector_addr/sector_size describe flash units of the same size that nothing else
 * uses. `index` is the HAL number of each unit where the family needs one (STM32F4: FLASH_SECTOR_n); L4, G0, G4
 * and similar derive the page from the address and ignore it.
 */
typedef struct {
    uint32_t sector_addr[2];
    uint32_t sector_size;
    uint32_t index[2];
} ll_stm32_flash_layout_t;

/**
 * Builds the ll_flash_io_t for the HAL flash driver of the family selected with LL_STM32_FAMILY_F4 or
 * LL_STM32_FAMILY_L4 (L4, G0, G4, WB and WL share the double word programming used here). The layout must stay
 * valid. Other families: fill an ll_flash_io_t yourself (read, erase, program, program_unit) and call
 * ll_flash_store_open directly.
 */
ll_flash_io_t ll_stm32_flash_io(const ll_stm32_flash_layout_t *layout);

#endif
