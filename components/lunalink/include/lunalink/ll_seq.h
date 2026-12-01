#ifndef LUNALINK_LL_SEQ_H
#define LUNALINK_LL_SEQ_H

#include <stdbool.h>
#include <stdint.h>
#include "lunalink/ll_port.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * NodeSequence allocator with a persisted high-water mark (PROTOCOL.md 14.3). Sequences are allocated
 * in RAM; the store is written once every `reserve` sequences. After a reboot allocation resumes at the
 * stored mark, so a sequence is never reused, and the first batch must be a resync baseline because the
 * jump looks like a gap to the master.
 */
typedef struct {
    ll_seq_store_t store;
    uint64_t next;
    uint64_t hwm;
    uint32_t reserve;
    bool needs_baseline;
} ll_seq_t;

/**
 * Loads the mark and persists next + reserve. False if that save fails. With no stored mark, allocation
 * starts at `floor` (at least 1): callers pass the wall clock in ms, so a node whose storage was wiped
 * still starts above every sequence it sent before (PROTOCOL.md 8.6).
 */
bool ll_seq_init(ll_seq_t *s, ll_seq_store_t store, uint32_t reserve, uint64_t floor);

/** Returns the next sequence, persisting a new mark first when the reserved range is used up. */
bool ll_seq_next(ll_seq_t *s, int64_t *out);

#ifdef __cplusplus
}
#endif

#endif
