#ifndef LUNALINK_LL_DQ_H
#define LUNALINK_LL_DQ_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lunalink/ll_outbox.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Durable outbox: an append-only log split into segment files, used as the ll_outbox_store_t of a session.
 *
 * Layout. Segments are numbered files written strictly by appending. A record is
 *   [len:2 BE][type:1][body:len][crc32:4 BE]      (crc32 over len, type and body)
 * type 1 is a batch, type 2 an acknowledgement marker (highest acknowledged NodeSequence). A torn write (power
 * loss) leaves a short or corrupt record at the end of the newest segment; recovery stops reading that segment
 * at the first bad record, and a new segment is started on every boot, so garbage is never appended to.
 *
 * Bounded size. At most max_segments segments of about segment_bytes each exist. When a new segment is needed
 * and the limit is reached, the OLDEST segment is deleted and the batches in it that were not acknowledged are
 * counted in `dropped` (policy "drop oldest, with a counter", the same as the RAM outbox). The master then sees
 * a sequence gap and the node answers with a full-state baseline (PROTOCOL.md 8.4).
 *
 * Flash wear. A batch is one append plus one sync. Acknowledgements are not written one by one: a marker is
 * appended after every LL_DQ_ACK_MARK_EVERY acknowledged batches, after an acknowledgement that skips sequences
 * (a resync baseline) and on flush. If power is lost between markers,
 * some acknowledged batches are sent again after the reboot; the master recognises them as duplicates.
 */

#define LL_DQ_MAX_SEGMENTS 32
#define LL_DQ_ACK_MARK_EVERY 8
/* Largest record: header 3 + body (seq, time, flags, counts, 8 values, events) + crc 4. */
#define LL_DQ_MAX_BODY (8 + 8 + 1 + 1 + 35 * LL_MAX_BATCH_ITEMS + 1 + 125 * LL_MAX_BATCH_EVENTS)
#define LL_DQ_MAX_RECORD (3 + LL_DQ_MAX_BODY + 4)

/** Storage of segments. Implementations: port/vfs (files, used on ESP-IDF with LittleFS and on the host). */
typedef struct {
    /** Writes the ids of all segments in ascending order. False on error. */
    bool (*list)(void *ctx, uint32_t *ids, size_t cap, size_t *count);
    /** Size in bytes of an existing segment. */
    uint32_t (*size)(void *ctx, uint32_t id);
    /** Reads up to len bytes at offset. Returns the bytes read (0 at the end), or < 0 on error. */
    int (*read)(void *ctx, uint32_t id, uint32_t offset, uint8_t *buf, size_t len);
    /** Appends to the segment, creating it. True only when the data is durable. */
    bool (*append)(void *ctx, uint32_t id, const uint8_t *data, size_t len);
    bool (*remove)(void *ctx, uint32_t id);
    void *ctx;
} ll_seg_io_t;

typedef struct {
    uint32_t id;
    uint32_t bytes;      /* valid bytes */
    int64_t max_seq;     /* highest batch sequence in the segment, -1 if none */
} ll_dq_seg_t;

typedef struct {
    ll_seg_io_t io;
    uint32_t segment_bytes;
    uint8_t max_segments;
    ll_dq_seg_t segs[LL_DQ_MAX_SEGMENTS];   /* oldest first */
    uint8_t nsegs;
    bool tail_sealed;           /* the newest segment must not be appended to (a write failed) */
    uint32_t next_id;
    int64_t acked;              /* highest acknowledged sequence, 0 if none */
    int64_t marked;             /* highest sequence covered by a marker record */
    int64_t last_seq;
    uint8_t rd_seg;
    uint32_t rd_off;
    uint32_t pending_count, dropped_count, recovered_count, corrupt_count;
    uint16_t acks_since_mark;
    uint8_t rec[LL_DQ_MAX_RECORD];
} ll_dq_t;

/**
 * Recovers the log: scans every segment, deletes fully acknowledged ones and positions the read cursor at the
 * oldest unacknowledged batch. max_segments is 2..LL_DQ_MAX_SEGMENTS. False if the storage cannot be listed.
 */
bool ll_dq_open(ll_dq_t *q, ll_seg_io_t io, uint32_t segment_bytes, uint8_t max_segments);

/** Store interface for ll_session_set_outbox_store. q must outlive the session. */
ll_outbox_store_t ll_dq_store(ll_dq_t *q);

bool ll_dq_append(ll_dq_t *q, const ll_batch_t *b);
bool ll_dq_next(ll_dq_t *q, ll_batch_t *out);
void ll_dq_ack(ll_dq_t *q, int64_t seq);
void ll_dq_flush(ll_dq_t *q);

#ifdef __cplusplus
}
#endif

#endif
