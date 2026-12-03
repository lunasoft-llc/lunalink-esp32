#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "lunalink/ll_compress.h"
#include "lunalink/ll_session.h"

static void logf_(ll_session_t *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void logf_(ll_session_t *s, const char *fmt, ...)
{
    if (s->cb.log == NULL) return;
    char msg[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    s->cb.log(s->cb.ctx, msg);
}

static uint32_t now(ll_session_t *s) { return s->clock.mono_ms(s->clock.ctx); }
static int64_t wall(ll_session_t *s) { return s->clock.unix_ms(s->clock.ctx); }
/* Wrap-safe "a is at or after b" for the 32-bit monotonic counter. */
static bool reached(uint32_t a, uint32_t b) { return (int32_t)(a - b) >= 0; }

/* Clock readings before the first SNTP sync are not timestamps: 0 means "no clock" (PROTOCOL.md 7.7). */
static int64_t wall_or_zero(ll_session_t *s)
{
    int64_t t = wall(s);
    return t >= LL_MIN_VALID_UNIX_MS ? t : 0;
}

static bool store_on(const ll_session_t *s) { return s->store.append != NULL; }

/* ---------- connection lifecycle ---------- */

static void enter(ll_session_t *s, ll_state_t st)
{
    s->state = st;
    s->state_since_ms = now(s);
}

static void back_off(ll_session_t *s)
{
    s->backoff_until_ms = now(s) + ll_backoff_ms(s->connect_failures);
    if (s->connect_failures < UINT8_MAX) s->connect_failures++;
    enter(s, LL_ST_BACKOFF);
}

static void drop(ll_session_t *s, const char *why)
{
    logf_(s, "LunaLink: connection closed: %s", why);
    s->t.close(s->t.ctx);
    s->in_flight = false;
    s->rx_len = 0;
    s->peer_error = false;
    s->active = 0;
    s->no_crc = false;
    back_off(s);
}

/* Best-effort Error frame (PROTOCOL.md 13), then drop. Only after establishment: before it a node sends only Hello. */
static void fail_with_error(ll_session_t *s, int32_t code, const char *message, const char *why)
{
    if (s->state == LL_ST_ESTABLISHED) {
        size_t len = ll_msg_error(s->payload, sizeof s->payload, code, message);
        size_t n = len ? ll_frame_encode(LL_MSG_ERROR, 0, ++s->tx_seq, s->payload, len, s->tx, sizeof s->tx) : 0;
        if (n) {
            if (s->no_crc) ll_frame_clear_crc(s->tx, n);
            s->t.send(s->t.ctx, s->tx, n);
        }
    }
    drop(s, why);
}

static bool send_frame(ll_session_t *s, uint8_t type, uint8_t flags, size_t payload_len)
{
    size_t n = ll_frame_encode(type, flags, ++s->tx_seq, s->payload, payload_len, s->tx, sizeof s->tx);
    if (n != 0 && s->no_crc && type != LL_MSG_HELLO) ll_frame_clear_crc(s->tx, n);
    if (n == 0 || s->t.send(s->t.ctx, s->tx, n) != 0) {
        drop(s, "send failed");
        return false;
    }
    return true;
}

static void start_connection(ll_session_t *s)
{
    if (s->t.connect(s->t.ctx, s->cfg.host, s->cfg.port) != 0) {
        logf_(s, "LunaLink: master %s:%u not reachable", s->cfg.host, (unsigned)s->cfg.port);
        back_off(s);
        return;
    }
    s->rx_len = 0;
    s->tx_seq = 0;
    s->in_flight = false;
    s->active = 0;
    s->no_crc = false;
    s->peer_error = false;

    /* Offer only what this node can do right now (PROTOCOL.md 6.4). */
    uint32_t want = s->cfg.features;
    if (!s->fcb.on_remote) want &= ~LL_FEAT_MASTER_DELTA;
    if (!s->fcb.tag_info) want &= ~LL_FEAT_BROWSE;
    if (!(s->t.is_secure && s->t.is_secure(s->t.ctx))) want &= ~LL_FEAT_NO_CRC;
    s->offered = want;
    const char *caps[12];
    size_t nc = 0;
    caps[nc++] = "tag-delta";
    caps[nc++] = "heartbeat";
    caps[nc++] = "write";
    caps[nc++] = (want & LL_FEAT_LZ4) ? "lz4-block" : "no-compression";
    caps[nc++] = s->cap_max_payload;
    if (want & LL_FEAT_GOODBYE) caps[nc++] = "goodbye";
    if (want & LL_FEAT_MASTER_DELTA) caps[nc++] = "master-delta";
    if (want & LL_FEAT_BROWSE) caps[nc++] = "browse-v1";
    if (want & LL_FEAT_EVENTS) caps[nc++] = "events-v1";
    if (want & LL_FEAT_NO_CRC) caps[nc++] = "no-crc";
    ll_hello_t h = {.node_id = s->cfg.node_id, .node_name = s->cfg.node_name, .version = s->cfg.version,
                    .auth_token = s->cfg.auth_token, .caps = caps, .cap_count = nc, .ts_ms = wall_or_zero(s)};
    size_t n = ll_msg_hello(s->payload, sizeof s->payload, &h);
    enter(s, LL_ST_WAIT_HELLO_ACK);
    if (n == 0) { drop(s, "Hello does not fit"); return; }
    send_frame(s, LL_MSG_HELLO, 0, n);
}

/* ---------- delivery ---------- */

/* Newest sequence queued. With a store this can be ahead of the RAM ring. */
static int64_t latest_queued(ll_session_t *s)
{
    int64_t latest = ll_outbox_latest_seq(&s->outbox);
    if (store_on(s) && s->backlog) {
        if (s->latest_seq > latest) latest = s->latest_seq;
        if (s->store.last_seq) {
            int64_t stored = s->store.last_seq(s->store.ctx);
            if (stored > latest) latest = stored;
        }
    }
    return latest;
}

/* Moves batches from the store into the RAM ring while it has room. */
static void refill(ll_session_t *s)
{
    while (store_on(s) && s->backlog && s->outbox.count < LL_OUTBOX_CAPACITY) {
        ll_batch_t b;
        if (!s->store.next(s->store.ctx, &b)) { s->backlog = false; break; }
        ll_outbox_push(&s->outbox, &b);
    }
}

/* Queues an event for a later batch. The oldest queued event is dropped when the queue is full. */
static void queue_event(ll_session_t *s, const ll_event_t *e)
{
    if (s->event_count == LL_EVENT_QUEUE) {
        memmove(s->events, s->events + 1, (LL_EVENT_QUEUE - 1) * sizeof s->events[0]);
        s->event_count--;
        s->events_dropped++;
        logf_(s, "LunaLink: event queue full, oldest event dropped");
    }
    s->events[s->event_count++] = *e;
}

static bool ensure_seq(ll_session_t *s)
{
    if (!s->seq_ready) {
        /* Deferred until the clock is valid: a fresh store is seeded from it (PROTOCOL.md 8.6). */
        s->seq_ready = true;
        s->seq_ok = ll_seq_init(&s->seq, s->seq_store, LL_SEQ_RESERVE, (uint64_t)wall(s));
        s->need_baseline = s->seq.needs_baseline;
        if (!s->seq_ok) logf_(s, "LunaLink: sequence store unavailable; publishing disabled");
    }
    return s->seq_ok;
}

/* Allocates a sequence, persists the batch (with a store) and queues it. */
static bool enqueue_batch(ll_session_t *s, const ll_tag_value_t *items, size_t n, const ll_event_t *events, size_t ne)
{
    if (!ensure_seq(s)) return false;
    ll_batch_t b;
    memset(&b, 0, sizeof b);
    if (!ll_seq_next(&s->seq, &b.seq)) return false;
    b.created_ms = wall(s);
    if (s->need_baseline) {
        /* First batch after a reboot: the sequence jumped, so send every tag (PROTOCOL.md 14.3). */
        b.count = (uint8_t)s->cb.snapshot(s->cb.ctx, b.items, LL_MAX_BATCH_ITEMS);
        b.baseline = true;
        s->need_baseline = false;
    }
    if (b.count == 0 && n > 0) {
        memcpy(b.items, items, n * sizeof *items);
        b.count = (uint8_t)n;
    }
    for (size_t i = 0; i < ne && i < LL_MAX_BATCH_EVENTS; i++) b.events[b.event_count++] = events[i];
    if (store_on(s)) {
        if (!s->store.append(s->store.ctx, &b)) {
            logf_(s, "LunaLink: durable outbox write failed, batch %lld refused", (long long)b.seq);
            return false;
        }
        /* One path for every batch: the store hands it back in order, so the RAM ring and the store's read
         * position never disagree about what has been queued. */
        s->latest_seq = b.seq;
        s->backlog = true;
        refill(s);
        return true;
    }
    ll_outbox_push(&s->outbox, &b);
    return true;
}

/* Events go into batches only once the master returned events-v1 (PROTOCOL.md 8.7). */
static void flush_events(ll_session_t *s)
{
    while (s->event_count > 0 && (s->active & LL_FEAT_EVENTS) && wall(s) >= LL_MIN_VALID_UNIX_MS) {
        size_t take = s->event_count < LL_MAX_BATCH_EVENTS ? s->event_count : LL_MAX_BATCH_EVENTS;
        ll_event_t chunk[LL_MAX_BATCH_EVENTS];
        memcpy(chunk, s->events, take * sizeof chunk[0]);
        if (!enqueue_batch(s, NULL, 0, chunk, take)) return;
        memmove(s->events, s->events + take, (s->event_count - take) * sizeof s->events[0]);
        s->event_count = (uint8_t)(s->event_count - take);
    }
}

static void send_delta(ll_session_t *s, const ll_tag_value_t *items, size_t count, const ll_event_t *events,
                       size_t ne, int64_t batch_ts, int64_t seq, bool baseline, bool is_resync)
{
    size_t n = ll_msg_tag_delta_ex(s->payload, sizeof s->payload, items, count, events, ne, batch_ts, seq, baseline);
    if (n == 0) { logf_(s, "LunaLink: batch %lld does not fit the payload buffer", (long long)seq); return; }
    if (!send_frame(s, LL_MSG_TAG_DELTA, 0, n)) return;
    s->in_flight = true;
    s->in_flight_is_resync = is_resync;
    s->in_flight_seq = seq;
    s->in_flight_since_ms = now(s);
}

/*
 * Full-state baseline at the newest pending sequence (PROTOCOL.md 8.4). It replaces every batch up to that
 * sequence, so the events in them travel with it (8.7): up to LL_BASELINE_EVENTS fit, the rest go back to the
 * event queue and follow in later batches. Events in batches that were only in the store are re-queued too.
 */
static void send_resync(ll_session_t *s)
{
    ll_tag_value_t snap[LL_MAX_BATCH_ITEMS];
    size_t count = s->cb.snapshot(s->cb.ctx, snap, LL_MAX_BATCH_ITEMS);
    int64_t seq = latest_queued(s);
    if (count == 0 || seq < 0) return;

    ll_event_t carried[LL_BASELINE_EVENTS];
    size_t ne = 0;
    bool with_events = (s->active & LL_FEAT_EVENTS) != 0;
    for (uint16_t i = 0; i < s->outbox.count; i++) {
        const ll_batch_t *b = &s->outbox.slots[(s->outbox.head + i) % LL_OUTBOX_CAPACITY];
        for (uint8_t k = 0; k < b->event_count; k++) {
            if (with_events && ne < LL_BASELINE_EVENTS) carried[ne++] = b->events[k];
            else queue_event(s, &b->events[k]);
        }
    }
    if (store_on(s) && s->backlog) {
        ll_batch_t tmp;
        while (s->store.next(s->store.ctx, &tmp))
            for (uint8_t k = 0; k < tmp.event_count; k++) queue_event(s, &tmp.events[k]);
        s->backlog = false;
    }
    logf_(s, "LunaLink: sending full-state baseline at sequence %lld", (long long)seq);
    send_delta(s, snap, count, carried, ne, wall(s), seq, true, true);
}

static void send_next(ll_session_t *s)
{
    if (s->in_flight || s->peer_error) return;
    flush_events(s);
    refill(s);
    if (s->retry_pending) {
        if (!reached(now(s), s->retry_at_ms)) return;
        s->retry_pending = false;
    }
    ll_batch_t *b = ll_outbox_peek(&s->outbox);
    if (b == NULL) return;
    if (s->outbox.overflowed) { send_resync(s); return; }
    if (b->event_count > 0 && !(s->active & LL_FEAT_EVENTS)) {
        /* A recovered batch with events, but this master has no events-v1: keep the events for a better master. */
        for (uint8_t k = 0; k < b->event_count; k++) queue_event(s, &b->events[k]);
        b->event_count = 0;
        logf_(s, "LunaLink: master lacks events-v1, events kept in the queue");
    }
    send_delta(s, b->items, b->count, b->events, b->event_count, b->created_ms, b->seq, b->baseline, false);
}

static void schedule_retry(ll_session_t *s, uint8_t attempts)
{
    s->retry_at_ms = now(s) + ll_backoff_ms(attempts);
    s->retry_pending = true;
}

static void check_ack_timeout(ll_session_t *s)
{
    if (!s->in_flight || !reached(now(s), s->in_flight_since_ms + s->cfg.ack_timeout_ms)) return;
    s->in_flight = false;
    uint8_t attempts;
    if (s->in_flight_is_resync) {
        attempts = ++s->resync_attempts;
    } else {
        ll_batch_t *b = ll_outbox_peek(&s->outbox);
        if (b && b->attempts < UINT8_MAX) b->attempts++;
        attempts = b ? b->attempts : 1;
    }
    schedule_retry(s, attempts);
    logf_(s, "LunaLink: no ack for sequence %lld, retrying", (long long)s->in_flight_seq);
}

static void on_delta_ack(ll_session_t *s, const ll_delta_ack_t *ack)
{
    if (s->in_flight_is_resync && s->in_flight && ack->seq == s->in_flight_seq) {
        s->in_flight = false;
        if (ack->accepted) {
            ll_outbox_clear_through(&s->outbox, ack->seq);
            if (store_on(s)) s->store.ack(s->store.ctx, ack->seq);
            s->outbox.overflowed = false;
            s->resync_attempts = 0;
            refill(s);
        } else {
            schedule_retry(s, ++s->resync_attempts);
        }
        return;
    }
    switch (ll_outbox_on_ack(&s->outbox, ack)) {
    case LL_ACT_NEXT:
        s->in_flight = false;
        if (store_on(s)) s->store.ack(s->store.ctx, ack->seq);
        refill(s);
        break;
    case LL_ACT_RETRY: {
        s->in_flight = false;
        ll_batch_t *b = ll_outbox_peek(&s->outbox);
        schedule_retry(s, b ? b->attempts : 1);
        logf_(s, "LunaLink: master rejected sequence %lld (expects %lld), retrying", (long long)ack->seq,
              (long long)ack->expected);
        break;
    }
    case LL_ACT_RESYNC:
        s->in_flight = false;
        logf_(s, "LunaLink: master expects sequence %lld; resyncing", (long long)ack->expected);
        send_resync(s);
        break;
    case LL_ACT_IGNORE:
        break;
    }
}

/* ---------- incoming frames ---------- */

static const char *status_name(uint8_t status)
{
    switch (status) {
    case LL_WRITE_SUCCEEDED: return NULL;
    case LL_WRITE_FAILED: return "Failed";
    case LL_WRITE_EXPIRED: return "Expired";
    default: return "Unknown";
    }
}

static void on_write(ll_session_t *s, const uint8_t *p, size_t n)
{
    ll_write_cmd_t cmd;
    if (!ll_msg_parse_write_cmd(p, n, &cmd)) { logf_(s, "LunaLink: malformed write command ignored"); return; }

    uint8_t status = LL_WRITE_UNKNOWN;
    bool has_id = cmd.command_id[0] != '\0';
    if (cmd.query_only) {
        if (!has_id || !s->cmds.find(s->cmds.ctx, cmd.command_id, &status)) status = LL_WRITE_UNKNOWN;
    } else if (!has_id || cmd.expires_ms == 0) {
        /* PROTOCOL.md 9: a write needs a CommandId, and ExpiresAtMs 0 is already expired, never "no limit" */
        status = LL_WRITE_FAILED;
        logf_(s, "LunaLink: write refused, %s", has_id ? "no expiry time" : "no CommandId");
    } else if (has_id && s->cmds.find(s->cmds.ctx, cmd.command_id, &status)) {
        /* already handled: report the stored result, never execute twice */
    } else if (cmd.expires_ms != 0 && wall(s) < LL_MIN_VALID_UNIX_MS) {
        status = LL_WRITE_FAILED; /* expiry cannot be judged yet; not recorded, so a later retry can run */
        logf_(s, "LunaLink: write refused, clock not set yet");
    } else if (cmd.expires_ms != 0 && cmd.expires_ms <= wall(s)) {
        status = LL_WRITE_EXPIRED;
        if (has_id) s->cmds.put(s->cmds.ctx, cmd.command_id, status);
    } else {
        if (has_id && !s->cmds.put(s->cmds.ctx, cmd.command_id, LL_WRITE_UNKNOWN)) {
            status = LL_WRITE_FAILED; /* without a record a retry could run it twice (PROTOCOL.md 9.2) */
            logf_(s, "LunaLink: write refused, command store unavailable");
        } else {
            status = s->cb.write(s->cb.ctx, &cmd);
            if (has_id) s->cmds.put(s->cmds.ctx, cmd.command_id, status);
        }
    }

    size_t len = ll_msg_write_ack(s->payload, sizeof s->payload, cmd.seq_ref, status,
                                  has_id ? cmd.command_id : NULL, status_name(status));
    if (len) send_frame(s, LL_MSG_TAG_WRITE_ACK, 0, len);
}

static void send_subscription(ll_session_t *s)
{
    if (!(s->active & LL_FEAT_MASTER_DELTA) || !s->fcb.subscriptions) return;
    uint8_t ids[32][16];
    size_t n = s->fcb.subscriptions(s->fcb.ctx, ids, 32);
    if (n == 0) return;
    if (n > 32) n = 32;
    size_t len = ll_msg_subscribe(s->payload, sizeof s->payload, (const uint8_t (*)[16])ids, n);
    if (len) send_frame(s, LL_MSG_SUBSCRIBE, 0, len);
}

static void on_hello_ack(ll_session_t *s, const uint8_t *p, size_t n)
{
    ll_hello_ack_t ack;
    if (!ll_msg_parse_hello_ack(p, n, &ack)) { drop(s, "malformed HelloAck"); return; }
    if (!ack.accepted) {
        char why[128];
        int len = snprintf(why, sizeof why, "master rejected the node: %s", ack.reject_reason);
        if (ack.supported_version_count > 0 && len > 0 && (size_t)len < sizeof why) {
            len += snprintf(why + len, sizeof why - (size_t)len, " (master supports frame version");
            for (uint8_t i = 0; i < ack.supported_version_count && len > 0 && (size_t)len < sizeof why; i++)
                len += snprintf(why + len, sizeof why - (size_t)len, " %u", (unsigned)ack.supported_versions[i]);
            if (len > 0 && (size_t)len < sizeof why) snprintf(why + len, sizeof why - (size_t)len, ")");
        }
        drop(s, why);
        return;
    }
    if (!ack.caps_v1) {
        drop(s, "master does not support capability negotiation (needs LunaLink 1.1 or later)");
        return;
    }
    enter(s, LL_ST_ESTABLISHED);
    s->active = ack.features & s->offered;   /* a token the node did not offer is ignored */
    s->no_crc = (s->active & LL_FEAT_NO_CRC) != 0;
    s->connect_failures = 0;
    s->heartbeat_ms = (uint32_t)(ack.heartbeat_s > 0 ? ack.heartbeat_s : 5) * 1000u;
    s->last_heartbeat_ms = now(s);
    s->connected_at_ms = wall(s);
    if (s->was_established) s->reconnects++;
    s->was_established = true;
    s->retry_pending = false;
    s->last_rx_ms = now(s);
    logf_(s, "LunaLink: registered with master");
    send_subscription(s);
}

static const char *error_name(int32_t code)
{
    static const char *const NAMES[] = {"unknown", "bad-magic", "frame-too-large", "not-authenticated",
                                        "unsupported-version", "decode-failed", "rate-limited", "heartbeat-timeout",
                                        "shutting-down", "unauthorized-tag"};
    return code >= 1 && code <= 9 ? NAMES[code] : NAMES[0];
}

/* PROTOCOL.md 7.12: log it and wait for the master to close; never answer. */
static void on_error_frame(ll_session_t *s, const uint8_t *p, size_t n)
{
    int32_t code = 0;
    char message[201];
    if (!ll_msg_parse_error(p, n, &code, message)) { logf_(s, "LunaLink: malformed Error from master ignored"); return; }
    logf_(s, "LunaLink: master sent Error %d (%s): %s", (int)code, error_name(code), message);
    if (!s->peer_error) {
        s->peer_error = true;
        s->peer_error_ms = now(s);
    }
}

static bool browse_match(const ll_browse_req_t *r, const ll_tag_info_t *t)
{
    if (!r->has_prefix) return true;
    return t->path != NULL && strncmp(t->path, r->path_prefix, strlen(r->path_prefix)) == 0;
}

#define LL_BROWSE_PAGE_MAX 24

typedef struct {
    ll_session_t *s;
    uint16_t index[LL_BROWSE_PAGE_MAX];
} browse_page_t;

static bool browse_tag(void *ctx, size_t i, ll_tag_info_t *out)
{
    browse_page_t *page = ctx;
    return page->s->fcb.tag_info(page->s->fcb.ctx, page->index[i], out);
}

/* PROTOCOL.md 7.18, 7.19: one response per request, paged by MaxItems and by what fits the transmit buffer. */
static void on_browse(ll_session_t *s, const uint8_t *p, size_t n)
{
    if (!(s->active & LL_FEAT_BROWSE)) { logf_(s, "LunaLink: BrowseReq ignored, browse-v1 was not negotiated"); return; }
    ll_browse_req_t req;
    if (!ll_msg_parse_browse_req(p, n, &req)) { logf_(s, "LunaLink: malformed BrowseReq ignored"); return; }

    browse_page_t page = {.s = s};
    size_t count = 0;
    bool more = false;
    const char *error = NULL;
    if (!s->fcb.tag_info) error = "browse-not-supported";
    else if (req.prefix_too_long) error = "path-prefix-too-long";
    else if (req.offset < 0) error = "bad-offset";
    else {
        size_t limit = req.max_items > 0 && req.max_items < LL_BROWSE_PAGE_MAX ? (size_t)req.max_items : LL_BROWSE_PAGE_MAX;
        size_t budget = sizeof s->payload - (24 + strlen(req.request_id));   /* envelope: array, ids, flags, offset */
        size_t used = 0;
        int64_t matched = 0;
        ll_tag_info_t info;
        for (size_t t = 0; s->fcb.tag_info(s->fcb.ctx, t, &info); t++) {
            if (!browse_match(&req, &info)) continue;
            if (matched++ < req.offset) continue;
            size_t size = count < limit ? ll_msg_tag_info(s->tx, sizeof s->tx, &info) : 0;
            if (count == limit || size == 0 || used + size > budget) { more = true; break; }
            used += size;
            page.index[count++] = (uint16_t)t;
        }
        if (count == 0 && more) error = "tag-too-large";
    }
    int32_t next = req.offset + (int32_t)count;
    size_t len = ll_msg_browse_resp(s->payload, sizeof s->payload, req.request_id, browse_tag, &page, count, more, next, error);
    if (len == 0) len = ll_msg_browse_resp(s->payload, sizeof s->payload, req.request_id, browse_tag, &page, 0, false,
                                           req.offset, "response-too-large");
    if (len) send_frame(s, LL_MSG_BROWSE_RESP, 0, len);
}

static void remote_value(void *ctx, const ll_remote_value_t *v)
{
    ll_session_t *s = ctx;
    s->fcb.on_remote(s->fcb.ctx, v);
}

static void dispatch(ll_session_t *s, const ll_header_t *h, const uint8_t *p)
{
    if (h->flags & LL_FLAG_REQUIRES_ACK) {
        size_t len = ll_msg_ack(s->payload, sizeof s->payload, h->seq);
        if (!send_frame(s, LL_MSG_ACK, 0, len)) return;
    }
    size_t plen = h->payload_len;
    if (h->flags & LL_FLAG_COMPRESSED) {
        if (s->state != LL_ST_ESTABLISHED || !(s->offered & LL_FEAT_LZ4)) {
            logf_(s, "LunaLink: dropped a compressed frame (type 0x%02x); this node does not decompress", h->type);
            return;
        }
        /* The decoded payload replaces the received one. Handlers copy what they need before they reply. */
        int out = ll_payload_decompress(p, plen, (s->active & LL_FEAT_LZ4) != 0, s->payload, sizeof s->payload);
        if (out < 0) { logf_(s, "LunaLink: undecodable compressed frame (type 0x%02x) ignored", h->type); return; }
        p = s->payload;
        plen = (size_t)out;
    }
    if (h->type == LL_MSG_ERROR) { on_error_frame(s, p, plen); return; }
    if (s->state != LL_ST_ESTABLISHED) {   /* before the session is accepted only HelloAck (and Error, above) count */
        if (s->state == LL_ST_WAIT_HELLO_ACK && h->type == LL_MSG_HELLO_ACK) on_hello_ack(s, p, plen);
        return;
    }
    switch (h->type) {
    case LL_MSG_TAG_DELTA_ACK: {
        ll_delta_ack_t ack;
        if (ll_msg_parse_delta_ack(p, plen, &ack)) on_delta_ack(s, &ack);
        break;
    }
    case LL_MSG_TAG_WRITE_CMD:
        on_write(s, p, plen);
        break;
    case LL_MSG_TAG_DELTA: /* master to node (PROTOCOL.md 7.3); acknowledged by nothing */
        if (s->fcb.on_remote && !ll_msg_parse_remote_delta(p, plen, remote_value, s))
            logf_(s, "LunaLink: malformed master TagDelta");
        break;
    case LL_MSG_BROWSE_REQ:
        on_browse(s, p, plen);
        break;
    case LL_MSG_EVENT_ACK: {
        ll_event_ack_t ack;
        if (ll_msg_parse_event_ack(p, plen, &ack)) {
            if (s->fcb.on_event_ack) s->fcb.on_event_ack(s->fcb.ctx, &ack);
        } else {
            logf_(s, "LunaLink: malformed EventAck ignored");
        }
        break;
    }
    default:
        break; /* HeartbeatAck, Pong, Ack and unknown types need no action */
    }
}

static void consume(ll_session_t *s, size_t n)
{
    memmove(s->rx, s->rx + n, s->rx_len - n);
    s->rx_len -= n;
}

static void process_rx(ll_session_t *s)
{
    while (s->rx_len >= LL_HEADER_SIZE && s->state != LL_ST_BACKOFF) {
        ll_header_t h;
        ll_hdr_result_t r = ll_header_decode(s->rx, s->cfg.max_payload, &h);
        if (r == LL_HDR_BAD_MAGIC) { fail_with_error(s, 1, "bad magic", "invalid frame header"); return; }
        if (r == LL_HDR_BAD_VERSION) {
            fail_with_error(s, 4, "unsupported frame version", "unsupported frame version");
            return;
        }
        if (r == LL_HDR_TOO_LARGE) { fail_with_error(s, 2, "frame larger than max-payload", "frame larger than max-payload"); return; }
        size_t total = LL_FRAME_OVERHEAD + h.payload_len;
        if (s->rx_len < total) return;
        if (!s->no_crc && !ll_frame_crc_ok(s->rx, total)) {
            logf_(s, "LunaLink: CRC mismatch, frame skipped");
        } else {
            s->last_rx_ms = now(s);
            dispatch(s, &h, s->rx + LL_HEADER_SIZE);
            if (s->state == LL_ST_BACKOFF) return; /* the handler dropped the connection */
        }
        consume(s, total);
    }
}

static void receive(ll_session_t *s, uint32_t max_wait_ms)
{
    int n = s->t.recv(s->t.ctx, s->rx + s->rx_len, sizeof s->rx - s->rx_len, max_wait_ms);
    if (n < 0) { drop(s, "closed by master"); return; }
    s->rx_len += (size_t)n;
    process_rx(s);
}

static void send_heartbeat(ll_session_t *s)
{
    if (s->peer_error || !reached(now(s), s->last_heartbeat_ms + s->heartbeat_ms)) return;
    s->last_heartbeat_ms = now(s);
    int64_t values = 0, oldest = 0;
    for (uint16_t i = 0; i < s->outbox.count; i++) {
        const ll_batch_t *b = &s->outbox.slots[(s->outbox.head + i) % LL_OUTBOX_CAPACITY];
        values += b->count;
        if (i == 0) oldest = b->created_ms;
    }
    int64_t pending = s->outbox.count;
    if (store_on(s)) {
        if (s->store.pending) pending = s->store.pending(s->store.ctx);
        if (s->store.dropped) {
            uint32_t dropped = s->store.dropped(s->store.ctx);
            if (dropped != s->store_dropped_seen) {
                logf_(s, "LunaLink: durable outbox full, %u batches dropped since boot",
                      (unsigned)dropped);
                s->store_dropped_seen = dropped;
            }
        }
    }
    int64_t t = wall_or_zero(s);
    ll_heartbeat_t hb = {.ts_ms = t, .devices = 1, .pending_batches = pending,
                         .pending_values = values, .oldest_age_s = oldest && t ? (double)(t - oldest) / 1000.0 : 0,
                         .connected_at_ms = s->connected_at_ms, .reconnects = s->reconnects};
    size_t len = ll_msg_heartbeat(s->payload, sizeof s->payload, &hb);
    if (len) send_frame(s, LL_MSG_HEARTBEAT, 0, len);
}

/* ---------- public API ---------- */

void ll_session_init(ll_session_t *s, const ll_config_t *cfg, ll_transport_t t, ll_clock_t c,
                     ll_seq_store_t seq, ll_cmd_store_t cmds, ll_callbacks_t cb)
{
    memset(s, 0, sizeof *s);
    s->cfg = *cfg;
    if (s->cfg.max_payload == 0 || s->cfg.max_payload > LL_SESSION_MAX_PAYLOAD) s->cfg.max_payload = LL_SESSION_MAX_PAYLOAD;
    if (s->cfg.max_payload < 512) s->cfg.max_payload = 512;
    if (s->cfg.ack_timeout_ms == 0) s->cfg.ack_timeout_ms = 5000;
    s->t = t;
    s->clock = c;
    s->cmds = cmds;
    s->cb = cb;
    snprintf(s->cap_max_payload, sizeof s->cap_max_payload, "max-payload=%u", (unsigned)s->cfg.max_payload);
    s->seq_store = seq;
    s->latest_seq = -1;
    s->state = LL_ST_DISCONNECTED;
}

void ll_session_set_feature_callbacks(ll_session_t *s, ll_feature_callbacks_t cb)
{
    s->fcb = cb;
}

void ll_session_set_outbox_store(ll_session_t *s, ll_outbox_store_t store)
{
    s->store = store;
    s->backlog = store.append != NULL;   /* the store may hold batches recovered after a power loss */
    refill(s);
}

bool ll_session_publish(ll_session_t *s, const ll_tag_value_t *items, size_t n)
{
    if (n == 0 || n > LL_MAX_BATCH_ITEMS || wall(s) < LL_MIN_VALID_UNIX_MS) return false;
    return enqueue_batch(s, items, n, NULL, 0);
}

bool ll_session_publish_event(ll_session_t *s, const ll_event_t *e)
{
    if (!(s->cfg.features & LL_FEAT_EVENTS) || e->severity == 0 || e->severity > 1000) return false;
    ll_event_t copy = *e;
    copy.message[sizeof copy.message - 1] = '\0';
    copy.category[sizeof copy.category - 1] = '\0';
    queue_event(s, &copy);
    return true;
}

bool ll_session_stop(ll_session_t *s, const char *reason)
{
    bool sent = false;
    if (s->state == LL_ST_ESTABLISHED && (s->active & LL_FEAT_GOODBYE)) {
        size_t len = ll_msg_goodbye(s->payload, sizeof s->payload, reason);
        if (len) sent = send_frame(s, LL_MSG_GOODBYE, 0, len);
    }
    if (s->state == LL_ST_WAIT_HELLO_ACK || s->state == LL_ST_ESTABLISHED) {
        s->t.close(s->t.ctx);
        s->in_flight = false;
        s->rx_len = 0;
    }
    if (s->state != LL_ST_STOPPED) {
        if (store_on(s) && s->store.flush) s->store.flush(s->store.ctx);
        logf_(s, "LunaLink: stopped%s", sent ? " (Goodbye sent)" : "");
    }
    s->active = 0;
    s->no_crc = false;
    s->peer_error = false;
    enter(s, LL_ST_STOPPED);
    return sent;
}

void ll_session_start(ll_session_t *s)
{
    if (s->state == LL_ST_STOPPED) enter(s, LL_ST_DISCONNECTED);
}

void ll_session_poll(ll_session_t *s, uint32_t max_wait_ms)
{
    switch (s->state) {
    case LL_ST_DISCONNECTED:
        start_connection(s);
        break;
    case LL_ST_BACKOFF:
        if (reached(now(s), s->backoff_until_ms)) s->state = LL_ST_DISCONNECTED;
        break;
    case LL_ST_STOPPED:
        break;
    case LL_ST_WAIT_HELLO_ACK:
        if (reached(now(s), s->state_since_ms + LL_HELLO_TIMEOUT_MS)) { drop(s, "no HelloAck within 10 s"); break; }
        receive(s, max_wait_ms);
        break;
    case LL_ST_ESTABLISHED:
        check_ack_timeout(s);
        send_heartbeat(s);
        if (s->state == LL_ST_ESTABLISHED) send_next(s);
        if (s->state == LL_ST_ESTABLISHED) receive(s, max_wait_ms);
        if (s->state == LL_ST_ESTABLISHED) send_next(s);
        /* The master answers every Heartbeat, so silence for three intervals means a half-open link. */
        if (s->state == LL_ST_ESTABLISHED && reached(now(s), s->last_rx_ms + 3 * s->heartbeat_ms))
            drop(s, "no traffic from master for three heartbeat intervals");
        if (s->state == LL_ST_ESTABLISHED && s->peer_error && reached(now(s), s->peer_error_ms + LL_ERROR_CLOSE_MS))
            drop(s, "master did not close after Error");
        break;
    }
}

ll_state_t ll_session_state(const ll_session_t *s) { return s->state; }

uint32_t ll_session_active_features(const ll_session_t *s) { return s->state == LL_ST_ESTABLISHED ? s->active : 0; }
