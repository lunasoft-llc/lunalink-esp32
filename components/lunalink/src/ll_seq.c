#include "lunalink/ll_seq.h"

bool ll_seq_init(ll_seq_t *s, ll_seq_store_t store, uint32_t reserve, uint64_t floor)
{
    s->store = store;
    s->reserve = reserve > 0 ? reserve : 1;
    uint64_t stored = 0;
    bool existing = store.load(store.ctx, &stored) && stored > 0;
    s->next = existing ? stored : (floor > 0 ? floor : 1);
    s->needs_baseline = existing;
    s->hwm = s->next + s->reserve;
    return store.save(store.ctx, s->hwm);
}

bool ll_seq_next(ll_seq_t *s, int64_t *out)
{
    if (s->next >= s->hwm) {
        uint64_t mark = s->next + s->reserve;
        if (!s->store.save(s->store.ctx, mark)) return false;
        s->hwm = mark;
    }
    *out = (int64_t)s->next++;
    return true;
}
