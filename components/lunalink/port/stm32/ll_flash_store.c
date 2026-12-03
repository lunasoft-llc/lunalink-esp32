#include <string.h>
#include "ll_flash_store.h"
#include "lunalink/ll_crc32.h"

#define REC_MAGIC 0xA5
#define REC_SEQ 1
#define REC_CMD 2
#define REC_HEAD 4
#define CMD_PAYLOAD 41
#define SEQ_PAYLOAD 8
#define MAX_RECORD 64   /* record plus padding, for a program unit up to LL_FLASH_MAX_UNIT */
#define HDR_BYTES 12    /* "LLFS", generation, crc32 */

static uint32_t round_up(uint32_t v, uint32_t unit) { return (v + unit - 1) / unit * unit; }

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}
static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t header_size(const ll_flash_io_t *io) { return round_up(HDR_BYTES, io->program_unit); }

/* Writes buf[0..len) padded with 0xFF to the program unit. */
static bool program_padded(ll_flash_store_t *s, uint32_t addr, const uint8_t *buf, size_t len)
{
    uint8_t tmp[MAX_RECORD];
    size_t padded = round_up((uint32_t)len, s->io.program_unit);
    if (padded > sizeof tmp) return false;
    memset(tmp, 0xFF, sizeof tmp);
    memcpy(tmp, buf, len);
    return s->io.program(s->io.ctx, addr, tmp, padded);
}

static size_t encode_record(uint8_t type, const uint8_t *payload, uint8_t len, uint8_t *out)
{
    out[0] = REC_MAGIC;
    out[1] = type;
    out[2] = len;
    out[3] = 0;
    memcpy(out + REC_HEAD, payload, len);
    put32(out + REC_HEAD + len, ll_crc32(out, (size_t)REC_HEAD + len));
    return (size_t)REC_HEAD + len + 4;
}

static bool write_header(ll_flash_store_t *s, uint8_t sector, uint32_t generation)
{
    uint8_t hdr[HDR_BYTES] = {'L', 'L', 'F', 'S'};
    put32(hdr + 4, generation);
    put32(hdr + 8, ll_crc32(hdr, 8));
    return program_padded(s, s->io.sector_addr[sector], hdr, sizeof hdr);
}

static bool read_header(ll_flash_store_t *s, uint8_t sector, uint32_t *generation)
{
    uint8_t hdr[HDR_BYTES];
    if (!s->io.read(s->io.ctx, s->io.sector_addr[sector], hdr, sizeof hdr)) return false;
    if (memcmp(hdr, "LLFS", 4) != 0 || get32(hdr + 8) != ll_crc32(hdr, 8)) return false;
    *generation = get32(hdr + 4);
    return true;
}

/* ---------- state ---------- */

/* Sets the slot of a command (a repeated id keeps its slot, a new one replaces the oldest) and returns it. */
static ll_flash_cmd_t *apply_cmd(ll_flash_store_t *s, const uint8_t *payload)
{
    char id[40];
    memcpy(id, payload, 40);
    id[39] = 0;
    ll_flash_cmd_t *slot = NULL, *victim = NULL;
    for (int i = 0; i < LL_FLASH_CMD_SLOTS; i++) {
        ll_flash_cmd_t *c = &s->cmds[i];
        if (c->used && strcmp(c->id, id) == 0) { slot = c; break; }
        if (!victim || (victim->used && (!c->used || c->order < victim->order))) victim = c;
    }
    if (!slot) slot = victim;
    memset(slot, 0, sizeof *slot);
    memcpy(slot->id, id, sizeof slot->id);
    slot->status = payload[40];
    slot->used = true;
    slot->order = ++s->order;
    return slot;
}

static void apply_seq(ll_flash_store_t *s, const uint8_t *payload)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | payload[i];
    s->hwm = v;
    s->has_hwm = true;
}

/* Replays the records of the active sector; stops at the first blank or damaged one. */
static void scan(ll_flash_store_t *s, uint8_t sector)
{
    uint32_t unit = s->io.program_unit;
    uint32_t off = header_size(&s->io);
    s->corrupt_records = 0;
    while (off + unit <= s->io.sector_size) {
        uint8_t head[REC_HEAD];
        if (!s->io.read(s->io.ctx, s->io.sector_addr[sector] + off, head, sizeof head)) { s->sealed = true; break; }
        if (head[0] == 0xFF && head[1] == 0xFF && head[2] == 0xFF && head[3] == 0xFF) break;   /* blank: the end */
        uint8_t rec[MAX_RECORD];
        uint32_t total = (uint32_t)REC_HEAD + head[2] + 4;
        bool good = head[0] == REC_MAGIC && head[3] == 0 && total <= sizeof rec &&
                    off + round_up(total, unit) <= s->io.sector_size;
        if (good)
            good = s->io.read(s->io.ctx, s->io.sector_addr[sector] + off, rec, total) &&
                   get32(rec + total - 4) == ll_crc32(rec, total - 4);
        if (!good) { s->corrupt_records++; s->sealed = true; break; }   /* torn tail: retire the sector on the next write */
        if (rec[1] == REC_SEQ && rec[2] == SEQ_PAYLOAD) apply_seq(s, rec + REC_HEAD);
        else if (rec[1] == REC_CMD && rec[2] == CMD_PAYLOAD) apply_cmd(s, rec + REC_HEAD);
        off += round_up(total, unit);
    }
    s->offset = off;
}

/* ---------- writing ---------- */

static bool append_raw(ll_flash_store_t *s, uint8_t type, const uint8_t *payload, uint8_t len)
{
    uint8_t rec[MAX_RECORD];
    size_t n = encode_record(type, payload, len, rec);
    uint32_t padded = round_up((uint32_t)n, s->io.program_unit);
    if (s->offset + padded > s->io.sector_size) return false;
    if (!program_padded(s, s->io.sector_addr[s->active] + s->offset, rec, n)) { s->sealed = true; return false; }
    s->offset += padded;
    return true;
}

static void seq_payload(const ll_flash_store_t *s, uint8_t out[SEQ_PAYLOAD])
{
    for (int i = 0; i < 8; i++) out[i] = (uint8_t)(s->hwm >> (8 * i));
}

static void cmd_payload(const ll_flash_cmd_t *c, uint8_t out[CMD_PAYLOAD])
{
    memset(out, 0, CMD_PAYLOAD);
    memcpy(out, c->id, 39);
    out[40] = c->status;
}

/* Moves the current state (already in RAM) into the other sector: erase, records, header last. */
static bool compact(ll_flash_store_t *s)
{
    uint8_t target = (uint8_t)(s->active ^ 1);
    uint8_t old = s->active;
    uint32_t old_offset = s->offset;
    bool old_sealed = s->sealed;
    if (!s->io.erase(s->io.ctx, s->io.sector_addr[target])) return false;
    s->active = target;
    s->offset = header_size(&s->io);
    s->sealed = false;
    bool ok = true;
    if (s->has_hwm) {
        uint8_t p[SEQ_PAYLOAD];
        seq_payload(s, p);
        ok = append_raw(s, REC_SEQ, p, sizeof p);
    }
    /* oldest first, so that replaying the records rebuilds the same eviction order */
    uint32_t written_order = 0;
    for (int n = 0; ok && n < LL_FLASH_CMD_SLOTS; n++) {
        const ll_flash_cmd_t *next = NULL;
        for (int i = 0; i < LL_FLASH_CMD_SLOTS; i++) {
            const ll_flash_cmd_t *c = &s->cmds[i];
            if (c->used && (n == 0 || c->order > written_order) && (!next || c->order < next->order)) next = c;
        }
        if (!next) break;
        written_order = next->order;
        uint8_t p[CMD_PAYLOAD];
        cmd_payload(next, p);
        ok = append_raw(s, REC_CMD, p, sizeof p);
    }
    uint32_t next_generation = s->generation + 1;
    if (ok) ok = write_header(s, target, next_generation);
    if (!ok) {   /* the new sector has no valid header, so the old one stays authoritative */
        s->active = old;
        s->offset = old_offset;
        s->sealed = old_sealed;
        return false;
    }
    s->generation = next_generation;
    return true;
}

/* Appends one record, or compacts when the sector is full or damaged. In the compaction case the new state is
 * already in RAM, so the record itself is part of what compact() writes. */
static bool append(ll_flash_store_t *s, uint8_t type, const uint8_t *payload, uint8_t len)
{
    if (!s->sealed && append_raw(s, type, payload, len)) return true;
    return compact(s);
}

/* ---------- open ---------- */

bool ll_flash_store_open(ll_flash_store_t *s, ll_flash_io_t io)
{
    memset(s, 0, sizeof *s);
    if (!io.read || !io.erase || !io.program || io.sector_size < LL_FLASH_MIN_SECTOR) return false;
    if (io.sector_addr[0] == io.sector_addr[1]) return false;
    uint32_t unit = io.program_unit;
    if (unit == 0 || unit > LL_FLASH_MAX_UNIT || (unit & (unit - 1)) != 0) return false;
    s->io = io;

    uint32_t gen[2] = {0, 0};
    bool valid[2] = {read_header(s, 0, &gen[0]), read_header(s, 1, &gen[1])};
    if (!valid[0] && !valid[1]) {   /* blank or unusable: format sector 0 */
        s->generation = 1;
        if (!io.erase(io.ctx, io.sector_addr[0]) || !write_header(s, 0, 1)) return false;
        s->active = 0;
        s->offset = header_size(&io);
        return true;
    }
    s->active = (!valid[0] || (valid[1] && (int32_t)(gen[1] - gen[0]) > 0)) ? 1 : 0;
    s->generation = gen[s->active];
    scan(s, s->active);
    return true;
}

/* ---------- ll_seq_store_t and ll_cmd_store_t ---------- */

static bool seq_load(void *ctx, uint64_t *hwm)
{
    ll_flash_store_t *s = ctx;
    if (!s->has_hwm) return false;
    *hwm = s->hwm;
    return true;
}

static bool seq_save(void *ctx, uint64_t hwm)
{
    ll_flash_store_t *s = ctx;
    uint64_t old_hwm = s->hwm;
    bool old_has = s->has_hwm;
    s->hwm = hwm;
    s->has_hwm = true;
    uint8_t p[SEQ_PAYLOAD];
    seq_payload(s, p);
    if (!append(s, REC_SEQ, p, sizeof p)) {
        s->hwm = old_hwm;
        s->has_hwm = old_has;
        return false;
    }
    return true;
}

static bool cmd_find(void *ctx, const char *id, uint8_t *status)
{
    ll_flash_store_t *s = ctx;
    for (int i = 0; i < LL_FLASH_CMD_SLOTS; i++) {
        if (s->cmds[i].used && strncmp(s->cmds[i].id, id, 39) == 0) {
            *status = s->cmds[i].status;
            return true;
        }
    }
    return false;
}

static bool cmd_put(void *ctx, const char *id, uint8_t status)
{
    ll_flash_store_t *s = ctx;
    ll_flash_cmd_t table[LL_FLASH_CMD_SLOTS];
    uint32_t order = s->order;
    memcpy(table, s->cmds, sizeof table);   /* small: restore it if the flash write fails */
    uint8_t p[CMD_PAYLOAD];
    memset(p, 0, sizeof p);
    strncpy((char *)p, id, 39);
    p[40] = status;
    apply_cmd(s, p);
    if (!append(s, REC_CMD, p, sizeof p)) {
        memcpy(s->cmds, table, sizeof table);
        s->order = order;
        return false;
    }
    return true;
}

ll_seq_store_t ll_flash_store_seq(ll_flash_store_t *s) { return (ll_seq_store_t){seq_load, seq_save, s}; }
ll_cmd_store_t ll_flash_store_cmds(ll_flash_store_t *s) { return (ll_cmd_store_t){cmd_find, cmd_put, s}; }
