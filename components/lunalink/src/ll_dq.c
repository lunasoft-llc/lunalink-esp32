#include <string.h>
#include "lunalink/ll_crc32.h"
#include "lunalink/ll_dq.h"

enum { REC_BATCH = 1, REC_ACK = 2 };

/* ---------- record encoding ---------- */

static void put_u16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static void put_i64(uint8_t *p, int64_t v)
{
    uint64_t u = (uint64_t)v;
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(u >> (56 - 8 * i));
}
static uint16_t get_u16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t get_u32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static int64_t get_i64(const uint8_t *p)
{
    uint64_t u = 0;
    for (int i = 0; i < 8; i++) u = (u << 8) | p[i];
    return (int64_t)u;
}

/* Frames body (len bytes) of the given type into q->rec. Returns the record length. */
static size_t seal_record(ll_dq_t *q, uint8_t type, size_t body_len)
{
    put_u16(q->rec, (uint16_t)body_len);
    q->rec[2] = type;
    put_u32(q->rec + 3 + body_len, ll_crc32(q->rec, 3 + body_len));
    return 3 + body_len + 4;
}

static size_t encode_batch(ll_dq_t *q, const ll_batch_t *b)
{
    uint8_t *p = q->rec + 3;
    put_i64(p, b->seq); p += 8;
    put_i64(p, b->created_ms); p += 8;
    *p++ = b->baseline ? 1 : 0;
    *p++ = b->count;
    for (uint8_t i = 0; i < b->count; i++) {
        const ll_tag_value_t *t = &b->items[i];
        memcpy(p, t->tag_id, 16); p += 16;
        *p++ = t->data_type;
        *p++ = t->value_len;
        memcpy(p, t->value, 8); p += 8;
        *p++ = t->quality;
        put_i64(p, t->ts_ms); p += 8;
    }
    *p++ = b->event_count;
    for (uint8_t i = 0; i < b->event_count; i++) {
        const ll_event_t *e = &b->events[i];
        memcpy(p, e->event_id, 16); p += 16;
        *p++ = e->has_source ? 1 : 0;
        memcpy(p, e->source_tag, 16); p += 16;
        put_u16(p, e->severity); p += 2;
        put_i64(p, e->ts_ms); p += 8;
        *p++ = (uint8_t)((e->requires_ack ? 1 : 0) | (e->active ? 2 : 0));
        size_t ml = strnlen(e->message, LL_EVENT_MESSAGE_MAX - 1);
        *p++ = (uint8_t)ml; memcpy(p, e->message, ml); p += ml;
        size_t cl = strnlen(e->category, LL_EVENT_CATEGORY_MAX - 1);
        *p++ = (uint8_t)cl; memcpy(p, e->category, cl); p += cl;
    }
    return seal_record(q, REC_BATCH, (size_t)(p - (q->rec + 3)));
}

/* Decodes a batch body; false if it is not a valid batch (counts or lengths out of range). */
static bool decode_batch(const uint8_t *p, size_t len, ll_batch_t *b)
{
    const uint8_t *end = p + len;
    memset(b, 0, sizeof *b);
    if (len < 8 + 8 + 1 + 1) return false;
    b->seq = get_i64(p); p += 8;
    b->created_ms = get_i64(p); p += 8;
    b->baseline = *p++ != 0;
    b->count = *p++;
    if (b->count > LL_MAX_BATCH_ITEMS || (size_t)(end - p) < (size_t)b->count * 35 + 1) return false;
    for (uint8_t i = 0; i < b->count; i++) {
        ll_tag_value_t *t = &b->items[i];
        memcpy(t->tag_id, p, 16); p += 16;
        t->data_type = *p++;
        t->value_len = *p++;
        if (t->value_len > 8) return false;
        memcpy(t->value, p, 8); p += 8;
        t->quality = *p++;
        t->ts_ms = get_i64(p); p += 8;
        t->name = NULL;
    }
    b->event_count = *p++;
    if (b->event_count > LL_MAX_BATCH_EVENTS) return false;
    for (uint8_t i = 0; i < b->event_count; i++) {
        ll_event_t *e = &b->events[i];
        if ((size_t)(end - p) < 16 + 1 + 16 + 2 + 8 + 1 + 1) return false;
        memcpy(e->event_id, p, 16); p += 16;
        e->has_source = *p++ != 0;
        memcpy(e->source_tag, p, 16); p += 16;
        e->severity = get_u16(p); p += 2;
        e->ts_ms = get_i64(p); p += 8;
        e->requires_ack = (*p & 1) != 0;
        e->active = (*p & 2) != 0;
        p++;
        size_t ml = *p++;
        if (ml >= LL_EVENT_MESSAGE_MAX || (size_t)(end - p) < ml + 1) return false;
        memcpy(e->message, p, ml); p += ml;
        size_t cl = *p++;
        if (cl >= LL_EVENT_CATEGORY_MAX || (size_t)(end - p) < cl) return false;
        memcpy(e->category, p, cl); p += cl;
    }
    return p == end;
}

/* Reads and verifies the record at offset. Returns its total length, or 0 if there is no valid record there. */
static size_t read_record(ll_dq_t *q, const ll_dq_seg_t *seg, uint32_t offset, uint8_t *type, size_t *body_len)
{
    if (offset >= seg->bytes) return 0;
    size_t want = seg->bytes - offset;
    if (want > LL_DQ_MAX_RECORD) want = LL_DQ_MAX_RECORD;
    int got = q->io.read(q->io.ctx, seg->id, offset, q->rec, want);
    if (got < 3) return 0;
    size_t len = get_u16(q->rec);
    if (len > LL_DQ_MAX_BODY || (size_t)got < 3 + len + 4) return 0;
    if (get_u32(q->rec + 3 + len) != ll_crc32(q->rec, 3 + len)) return 0;
    *type = q->rec[2];
    *body_len = len;
    return 3 + len + 4;
}

/* ---------- recovery ---------- */

/*
 * Scans a segment from the start. The first pass (counting == false) learns its valid length, highest batch
 * sequence and acknowledgement markers; the second counts unacknowledged batches.
 */
static void scan_segment(ll_dq_t *q, ll_dq_seg_t *seg, bool counting, uint32_t file_size)
{
    uint32_t off = 0;
    if (!counting) { seg->bytes = file_size; seg->max_seq = -1; }
    for (;;) {
        uint8_t type;
        size_t len;
        size_t total = read_record(q, seg, off, &type, &len);
        if (total == 0) break;
        const uint8_t *body = q->rec + 3;
        if (type == REC_BATCH && len >= 8) {
            int64_t seq = get_i64(body);
            if (counting) {
                if (seq > q->acked) q->pending_count++;
            } else {
                if (seq > seg->max_seq) seg->max_seq = seq;
                if (seq > q->last_seq) q->last_seq = seq;
            }
        } else if (type == REC_ACK && len >= 8 && !counting) {
            int64_t seq = get_i64(body);
            if (seq > q->acked) q->acked = seq;
        }
        off += (uint32_t)total;
    }
    if (!counting) {
        if (off < file_size) q->corrupt_count++;   /* torn or corrupt tail, ignored from now on */
        seg->bytes = off;
    }
}

static void drop_front(ll_dq_t *q, uint8_t count)
{
    for (uint8_t i = 0; i < count; i++) q->io.remove(q->io.ctx, q->segs[i].id);
    memmove(q->segs, q->segs + count, (size_t)(q->nsegs - count) * sizeof q->segs[0]);
    q->nsegs = (uint8_t)(q->nsegs - count);
    if (q->rd_seg >= count) {
        q->rd_seg = (uint8_t)(q->rd_seg - count);
    } else {
        q->rd_seg = 0;
        q->rd_off = 0;
    }
}

/* Deletes leading segments whose batches are all acknowledged. The newest segment stays (it may be appended to). */
static void collect_garbage(ll_dq_t *q)
{
    uint8_t n = 0;
    while (n + 1 < q->nsegs && q->segs[n].max_seq <= q->acked) n++;
    if (n > 0) drop_front(q, n);
}

bool ll_dq_open(ll_dq_t *q, ll_seg_io_t io, uint32_t segment_bytes, uint8_t max_segments)
{
    memset(q, 0, sizeof *q);
    q->io = io;
    q->segment_bytes = segment_bytes < LL_DQ_MAX_RECORD * 2 ? LL_DQ_MAX_RECORD * 2 : segment_bytes;
    q->max_segments = max_segments < 2 ? 2 : (max_segments > LL_DQ_MAX_SEGMENTS ? LL_DQ_MAX_SEGMENTS : max_segments);

    uint32_t ids[LL_DQ_MAX_SEGMENTS + 8];
    size_t n = 0;
    if (!io.list(io.ctx, ids, sizeof ids / sizeof ids[0], &n)) return false;
    if (n > sizeof ids / sizeof ids[0]) n = sizeof ids / sizeof ids[0];
    q->last_seq = -1;
    for (size_t i = 0; i < n; i++) {
        if (q->nsegs == LL_DQ_MAX_SEGMENTS) { /* more files than we can track: the oldest are surplus */
            io.remove(io.ctx, q->segs[0].id);
            memmove(q->segs, q->segs + 1, (LL_DQ_MAX_SEGMENTS - 1) * sizeof q->segs[0]);
            q->nsegs--;
        }
        ll_dq_seg_t *seg = &q->segs[q->nsegs++];
        seg->id = ids[i];
        scan_segment(q, seg, false, io.size(io.ctx, ids[i]));
        if (ids[i] >= q->next_id) q->next_id = ids[i] + 1;
    }
    q->marked = q->acked;
    /* Segments that hold nothing valid, or only acknowledged batches, are not needed any more. */
    uint8_t stale = 0;
    while (stale < q->nsegs && q->segs[stale].max_seq <= q->acked) stale++;
    if (stale > 0) drop_front(q, stale);
    for (uint8_t i = 0; i < q->nsegs; i++) scan_segment(q, &q->segs[i], true, 0);
    q->recovered_count = q->pending_count;
    q->rd_seg = 0;
    q->rd_off = 0;
    q->tail_sealed = true;   /* always start a fresh segment: the old tail may be torn */
    return true;
}

/* ---------- appending ---------- */

static bool start_segment(ll_dq_t *q)
{
    if (q->nsegs >= q->max_segments) {
        /* Full: drop the oldest segment and count the batches that were never acknowledged. */
        uint32_t lost = 0;
        if (q->segs[0].max_seq > q->acked) {
            uint32_t saved = q->pending_count;
            q->pending_count = 0;
            scan_segment(q, &q->segs[0], true, 0);
            lost = q->pending_count;
            q->pending_count = saved;
        }
        q->dropped_count += lost;
        q->pending_count = q->pending_count > lost ? q->pending_count - lost : 0;
        drop_front(q, 1);
    }
    ll_dq_seg_t *seg = &q->segs[q->nsegs++];
    seg->id = q->next_id++;
    seg->bytes = 0;
    seg->max_seq = -1;
    q->tail_sealed = false;
    return true;
}

static bool append_record(ll_dq_t *q, size_t rec_len, int64_t batch_seq)
{
    /* The record is in q->rec; starting a segment may scan (and so overwrite) it, so it is saved first. */
    uint8_t saved[LL_DQ_MAX_RECORD];
    memcpy(saved, q->rec, rec_len);
    if (q->nsegs == 0 || q->tail_sealed || q->segs[q->nsegs - 1].bytes + rec_len > q->segment_bytes)
        start_segment(q);
    memcpy(q->rec, saved, rec_len);
    ll_dq_seg_t *seg = &q->segs[q->nsegs - 1];
    if (!q->io.append(q->io.ctx, seg->id, q->rec, rec_len)) {
        q->tail_sealed = true;   /* a partial record may be on disk: never append behind it */
        return false;
    }
    seg->bytes += (uint32_t)rec_len;
    if (batch_seq > seg->max_seq) seg->max_seq = batch_seq;
    return true;
}

bool ll_dq_append(ll_dq_t *q, const ll_batch_t *b)
{
    size_t len = encode_batch(q, b);
    if (!append_record(q, len, b->seq)) return false;
    q->pending_count++;
    if (b->seq > q->last_seq) q->last_seq = b->seq;
    return true;
}

/* ---------- reading and acknowledging ---------- */

bool ll_dq_next(ll_dq_t *q, ll_batch_t *out)
{
    while (q->rd_seg < q->nsegs) {
        const ll_dq_seg_t *seg = &q->segs[q->rd_seg];
        uint8_t type;
        size_t len;
        size_t total = read_record(q, seg, q->rd_off, &type, &len);
        if (total == 0) {
            if (q->rd_seg + 1 >= q->nsegs) return false;   /* caught up with the writer */
            q->rd_seg++;                                   /* end of an older segment (or a bad record in it) */
            q->rd_off = 0;
            continue;
        }
        q->rd_off += (uint32_t)total;
        if (type != REC_BATCH) continue;
        ll_batch_t b;
        if (!decode_batch(q->rec + 3, len, &b)) { q->corrupt_count++; continue; }
        if (b.seq <= q->acked) continue;
        *out = b;
        return true;
    }
    return false;
}

static void write_marker(ll_dq_t *q)
{
    put_i64(q->rec + 3, q->acked);
    size_t len = seal_record(q, REC_ACK, 8);
    if (append_record(q, len, -1)) {
        q->marked = q->acked;
        q->acks_since_mark = 0;
    }
}

void ll_dq_flush(ll_dq_t *q)
{
    if (q->acked > q->marked) write_marker(q);
}

void ll_dq_ack(ll_dq_t *q, int64_t seq)
{
    if (seq <= q->acked) return;
    bool jump = seq > q->acked + 1;   /* acknowledged out of the usual one-by-one order, e.g. by a resync baseline */
    q->acked = seq;
    if (seq >= q->last_seq) q->pending_count = 0;
    else if (q->pending_count > 0) q->pending_count--;
    collect_garbage(q);
    if (++q->acks_since_mark >= LL_DQ_ACK_MARK_EVERY || jump) ll_dq_flush(q);
}

/* ---------- ll_outbox_store_t adapter ---------- */

static bool st_append(void *c, const ll_batch_t *b) { return ll_dq_append(c, b); }
static bool st_next(void *c, ll_batch_t *out) { return ll_dq_next(c, out); }
static void st_ack(void *c, int64_t seq) { ll_dq_ack(c, seq); }
static void st_flush(void *c) { ll_dq_flush(c); }
static uint32_t st_pending(void *c) { return ((ll_dq_t *)c)->pending_count; }
static uint32_t st_dropped(void *c) { return ((ll_dq_t *)c)->dropped_count; }
static int64_t st_last_seq(void *c) { return ((ll_dq_t *)c)->last_seq; }

ll_outbox_store_t ll_dq_store(ll_dq_t *q)
{
    return (ll_outbox_store_t){st_append, st_next, st_ack, st_flush, st_pending, st_dropped, st_last_seq, q};
}
