#include <stddef.h>
#include "lunalink/ll_outbox.h"

static void pop(ll_outbox_t *o)
{
    o->head = (uint16_t)((o->head + 1) % LL_OUTBOX_CAPACITY);
    o->count--;
}

void ll_outbox_push(ll_outbox_t *o, const ll_batch_t *b)
{
    if (o->count == LL_OUTBOX_CAPACITY) {
        pop(o);
        o->overflowed = true;
    }
    o->slots[(o->head + o->count) % LL_OUTBOX_CAPACITY] = *b;
    o->count++;
}

ll_batch_t *ll_outbox_peek(ll_outbox_t *o)
{
    return o->count ? &o->slots[o->head] : NULL;
}

int64_t ll_outbox_latest_seq(const ll_outbox_t *o)
{
    return o->count ? o->slots[(o->head + o->count - 1) % LL_OUTBOX_CAPACITY].seq : -1;
}

void ll_outbox_clear_through(ll_outbox_t *o, int64_t seq)
{
    while (o->count && o->slots[o->head].seq <= seq) pop(o);
}

ll_action_t ll_outbox_on_ack(ll_outbox_t *o, const ll_delta_ack_t *ack)
{
    ll_batch_t *head = ll_outbox_peek(o);
    if (head == NULL || ack->seq != head->seq) return LL_ACT_IGNORE;
    if (ack->accepted) {
        pop(o);
        return LL_ACT_NEXT;
    }
    if (ack->expected < head->seq) return LL_ACT_RESYNC;
    if (head->attempts < UINT8_MAX) head->attempts++;
    return LL_ACT_RETRY;
}

uint32_t ll_backoff_ms(uint8_t attempts)
{
    uint32_t seconds = attempts >= 6 ? 60 : (1u << attempts);
    return (seconds > 60 ? 60 : seconds) * 1000u;
}
