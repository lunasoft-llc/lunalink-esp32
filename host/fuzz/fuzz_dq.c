/*
 * libFuzzer: recovery of the durable outbox from arbitrary segment contents, then normal use of the recovered log.
 *
 * Input: [mode][split] then the bytes of the segments.
 *   mode bit 0: the bytes are turned into well-formed records with valid CRC-32 (so recovery reaches the batch
 *               decoder instead of stopping at the first bad CRC); otherwise they are stored as they are
 *   split       number of bytes per segment (1..255 times 16), the rest goes to the next segment
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "lunalink/ll_crc32.h"
#include "lunalink/ll_dq.h"

#define MAX_SEG 8
#define MAX_BYTES 24000

typedef struct {
    uint8_t *bytes[MAX_SEG];
    uint32_t len[MAX_SEG];
    uint32_t ids[MAX_SEG];
    size_t count;
} mem_t;

static mem_t m;

static int find(uint32_t id)
{
    for (size_t i = 0; i < m.count; i++) if (m.ids[i] == id) return (int)i;
    return -1;
}
static bool io_list(void *c, uint32_t *ids, size_t cap, size_t *count)
{
    (void)c;
    size_t n = 0;
    for (size_t i = 0; i < m.count && n < cap; i++) ids[n++] = m.ids[i];
    *count = n;
    return true;
}
static uint32_t io_size(void *c, uint32_t id) { (void)c; int i = find(id); return i < 0 ? 0 : m.len[i]; }
static int io_read(void *c, uint32_t id, uint32_t off, uint8_t *buf, size_t len)
{
    (void)c;
    int i = find(id);
    if (i < 0 || off > m.len[i]) return -1;
    size_t n = m.len[i] - off;
    if (n > len) n = len;
    memcpy(buf, m.bytes[i] + off, n);
    return (int)n;
}
static bool io_append(void *c, uint32_t id, const uint8_t *data, size_t len)
{
    (void)c;
    int i = find(id);
    if (i < 0) {
        if (m.count >= MAX_SEG) return false;
        i = (int)m.count++;
        m.ids[i] = id;
        m.bytes[i] = NULL;
        m.len[i] = 0;
    }
    uint8_t *p = realloc(m.bytes[i], m.len[i] + len);
    if (!p) return false;
    memcpy(p + m.len[i], data, len);
    m.bytes[i] = p;
    m.len[i] += (uint32_t)len;
    return true;
}
static bool io_remove(void *c, uint32_t id)
{
    (void)c;
    int i = find(id);
    if (i < 0) return false;
    free(m.bytes[i]);
    for (size_t k = (size_t)i; k + 1 < m.count; k++) { m.bytes[k] = m.bytes[k + 1]; m.len[k] = m.len[k + 1]; m.ids[k] = m.ids[k + 1]; }
    m.count--;
    return true;
}

static void clear(void)
{
    for (size_t i = 0; i < m.count; i++) free(m.bytes[i]);
    memset(&m, 0, sizeof m);
}

/* One record [len:2 BE][type][body][crc32 BE] built from up to `take` input bytes. */
static size_t make_record(const uint8_t *in, size_t avail, uint8_t *out)
{
    if (avail < 2) return 0;
    uint8_t type = in[0] & 3;
    size_t take = in[1];
    if (take > avail - 2) take = avail - 2;
    out[0] = (uint8_t)(take >> 8);
    out[1] = (uint8_t)take;
    out[2] = type;
    memcpy(out + 3, in + 2, take);
    uint32_t crc = ll_crc32(out, 3 + take);
    out[3 + take] = (uint8_t)(crc >> 24);
    out[4 + take] = (uint8_t)(crc >> 16);
    out[5 + take] = (uint8_t)(crc >> 8);
    out[6 + take] = (uint8_t)crc;
    return 7 + take;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 3) return 0;
    uint8_t mode = data[0];
    uint32_t split = ((uint32_t)data[1] + 1u) * 16u;
    const uint8_t *p = data + 2;
    size_t n = size - 2;
    if (n > MAX_BYTES) n = MAX_BYTES;

    clear();
    uint32_t id = 1;
    while (n > 0 && m.count < MAX_SEG - 2) {
        if (mode & 1) {
            uint8_t rec[3 + 255 + 4];
            size_t used = 0, in_seg = 0;
            while (used < n && in_seg < split) {
                size_t r = make_record(p + used, n - used, rec);
                if (r == 0) { used = n; break; }
                if (!io_append(NULL, id, rec, r)) break;
                in_seg += r;
                used += 2 + (r - 7);
            }
            if (used == 0) used = n;
            p += used;
            n -= used;
        } else {
            size_t take = n < split ? n : split;
            if (!io_append(NULL, id, p, take)) break;
            p += take;
            n -= take;
        }
        id++;
    }

    static ll_dq_t q;   /* about 4 KB */
    ll_seg_io_t io = {io_list, io_size, io_read, io_append, io_remove, NULL};
    if (ll_dq_open(&q, io, 512 + (mode >> 4) * 256, 2 + (mode >> 1) % 6)) {
        ll_batch_t b;
        int64_t last = 0;
        for (int i = 0; i < 40 && ll_dq_next(&q, &b); i++) {
            last = b.seq;
            if (b.count > LL_MAX_BATCH_ITEMS || b.event_count > LL_MAX_BATCH_EVENTS) abort();
            if (i % 3 == 0) ll_dq_ack(&q, b.seq);
        }
        /* keep writing: the log must stay bounded and consistent after any recovery */
        for (int i = 0; i < 60; i++) {
            ll_batch_t nb;
            memset(&nb, 0, sizeof nb);
            nb.seq = (last > 0 ? last : 1000) + 1 + i;
            nb.count = 1;
            nb.items[0].value_len = 8;
            (void)ll_dq_append(&q, &nb);
            if (i % 5 == 0 && ll_dq_next(&q, &b)) ll_dq_ack(&q, b.seq);
        }
        ll_dq_flush(&q);
        if (m.count > 8) abort();
    }
    clear();
    return 0;
}
