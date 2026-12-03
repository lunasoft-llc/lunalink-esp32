#ifndef LL_FLASH_STORE_H
#define LL_FLASH_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lunalink/ll_port.h"

/*
 * Sequence high-water mark and write command results in two flash sectors, for MCUs without NVS (STM32 and
 * similar). The code is plain C over three callbacks, so it runs on any NOR flash and on the host in tests with
 * a RAM model of the flash (see host/tests/test_flash_store.c, which simulates power loss at every write).
 *
 * Layout of a sector: a header ("LLFS", generation, CRC-32) followed by append-only records
 *   [0xA5][type][len][0][payload][crc32 LE over the previous bytes][0xFF padding to the program unit]
 * type 1 is the high-water mark (u64 LE), type 2 a command result (CommandId[40] and status). Records are
 * written once and never rewritten, which suits flash that can only clear bits between erases.
 *
 * Power loss. A torn record fails its CRC; recovery ignores it and the sector is retired by the next write,
 * which compacts the current state into the other sector: erase, write the records, and only then write the
 * header, so a half written sector is never taken as valid. The sector with the higher generation wins at boot.
 * Wear: one record per write; a compaction (one erase) happens once per sector_size / record size writes.
 */

#define LL_FLASH_CMD_SLOTS 16
#define LL_FLASH_MIN_SECTOR 2048u
#define LL_FLASH_MAX_UNIT 32

typedef struct {
    /** Reads len bytes at the absolute flash address. */
    bool (*read)(void *ctx, uint32_t addr, uint8_t *buf, size_t len);
    /** Erases the whole sector (or page) that starts at addr. */
    bool (*erase)(void *ctx, uint32_t addr);
    /** Programs len bytes at addr. addr and len are multiples of program_unit; the area was erased. */
    bool (*program)(void *ctx, uint32_t addr, const uint8_t *data, size_t len);
    void *ctx;
    uint32_t sector_addr[2];   /* start of the two sectors, each of sector_size bytes */
    uint32_t sector_size;      /* at least LL_FLASH_MIN_SECTOR */
    uint8_t program_unit;      /* smallest programmable unit in bytes: 1, 2, 4, 8, 16 or 32 */
} ll_flash_io_t;

typedef struct {
    char id[40];
    uint8_t status;
    bool used;
    uint32_t order;
} ll_flash_cmd_t;

typedef struct {
    ll_flash_io_t io;
    uint8_t active;        /* index of the sector being appended to */
    uint32_t generation;
    uint32_t offset;       /* next write position in the active sector */
    bool sealed;           /* the active sector must not be appended to (a bad record or a failed write) */
    bool has_hwm;
    uint64_t hwm;
    ll_flash_cmd_t cmds[LL_FLASH_CMD_SLOTS];
    uint32_t order;
    uint32_t corrupt_records;   /* damaged records met at the last open */
} ll_flash_store_t;

/** Recovers the state, or formats blank or unusable flash. False if the configuration is invalid or flash fails. */
bool ll_flash_store_open(ll_flash_store_t *s, ll_flash_io_t io);

ll_seq_store_t ll_flash_store_seq(ll_flash_store_t *s);
ll_cmd_store_t ll_flash_store_cmds(ll_flash_store_t *s);

#endif
