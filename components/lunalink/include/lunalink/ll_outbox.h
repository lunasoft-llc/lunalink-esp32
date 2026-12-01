#ifndef LUNALINK_LL_OUTBOX_H
#define LUNALINK_LL_OUTBOX_H

#include <stdbool.h>
#include <stdint.h>
#include "lunalink/ll_msg.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LL_MAX_BATCH_ITEMS 8
#define LL_OUTBOX_CAPACITY 32

/** One TagDelta batch waiting for its TagDeltaAck. Item names point to strings owned by the caller. */
typedef struct {
    int64_t seq;
    int64_t created_ms;
    ll_tag_value_t items[LL_MAX_BATCH_ITEMS];
    uint8_t count;
    bool baseline;
    uint8_t attempts;
} ll_batch_t;

/** Fixed ring of pending batches in RAM. When full the oldest is dropped and `overflowed` is set. */
typedef struct {
    ll_batch_t slots[LL_OUTBOX_CAPACITY];
    uint16_t head;
    uint16_t count;
    bool overflowed;
} ll_outbox_t;

typedef enum { LL_ACT_NEXT, LL_ACT_RETRY, LL_ACT_RESYNC, LL_ACT_IGNORE } ll_action_t;

void ll_outbox_push(ll_outbox_t *o, const ll_batch_t *b);
ll_batch_t *ll_outbox_peek(ll_outbox_t *o);
int64_t ll_outbox_latest_seq(const ll_outbox_t *o);   /* -1 if empty */
void ll_outbox_clear_through(ll_outbox_t *o, int64_t seq);

/**
 * Applies a TagDeltaAck to the oldest batch (PROTOCOL.md 8.2, 8.4):
 * accepted or duplicate -> pops it, LL_ACT_NEXT; rejected with expected < its sequence -> LL_ACT_RESYNC;
 * any other rejection -> attempts++, LL_ACT_RETRY; ack for another sequence -> LL_ACT_IGNORE.
 */
ll_action_t ll_outbox_on_ack(ll_outbox_t *o, const ll_delta_ack_t *ack);

/** min(2^attempts, 60) seconds, in milliseconds. */
uint32_t ll_backoff_ms(uint8_t attempts);

#ifdef __cplusplus
}
#endif

#endif
