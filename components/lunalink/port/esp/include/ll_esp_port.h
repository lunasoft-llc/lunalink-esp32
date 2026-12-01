#ifndef LL_ESP_PORT_H
#define LL_ESP_PORT_H

#include "lunalink/ll_port.h"

/* ESP-IDF implementations of the LunaLink port interfaces. nvs_flash_init() must have run first. */

/** TCP transport over lwIP sockets. */
ll_transport_t ll_esp_transport(void);

/** gettimeofday (set by SNTP) and esp_timer. */
ll_clock_t ll_esp_clock(void);

/** Sequence high-water mark in NVS namespace "lunalink", key "hwm". */
ll_seq_store_t ll_esp_seq_store(void);

/** Last 16 write command results in NVS namespace "lunalink", blob "cmds"; the oldest is evicted. */
ll_cmd_store_t ll_esp_cmd_store(void);

#endif
