#include <stdarg.h>
#include <stdio.h>
#include <string.h>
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
    back_off(s);
}

static bool send_frame(ll_session_t *s, uint8_t type, uint8_t flags, size_t payload_len)
{
    size_t n = ll_frame_encode(type, flags, ++s->tx_seq, s->payload, payload_len, s->tx, sizeof s->tx);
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
    const char *caps[] = {"tag-delta", "heartbeat", "write", "no-compression", s->cap_max_payload};
    ll_hello_t h = {.node_id = s->cfg.node_id, .node_name = s->cfg.node_name, .version = s->cfg.version,
                    .auth_token = s->cfg.auth_token, .caps = caps, .cap_count = 5, .ts_ms = wall(s)};
    size_t n = ll_msg_hello(s->payload, sizeof s->payload, &h);
    enter(s, LL_ST_WAIT_HELLO_ACK);
    if (n == 0) { drop(s, "Hello does not fit"); return; }
    send_frame(s, LL_MSG_HELLO, 0, n);
}

/* ---------- delivery ---------- */

static void send_delta(ll_session_t *s, const ll_tag_value_t *items, size_t count, int64_t batch_ts,
                       int64_t seq, bool baseline, bool is_resync)
{
    size_t n = ll_msg_tag_delta(s->payload, sizeof s->payload, items, count, batch_ts, seq, baseline);
    if (n == 0) { logf_(s, "LunaLink: batch %lld does not fit the payload buffer", (long long)seq); return; }
    if (!send_frame(s, LL_MSG_TAG_DELTA, 0, n)) return;
    s->in_flight = true;
    s->in_flight_is_resync = is_resync;
    s->in_flight_seq = seq;
    s->in_flight_since_ms = now(s);
}

/* Full-state baseline at the newest pending sequence (PROTOCOL.md 8.4). */
static void send_resync(ll_session_t *s)
{
    ll_tag_value_t snap[LL_MAX_BATCH_ITEMS];
    size_t count = s->cb.snapshot(s->cb.ctx, snap, LL_MAX_BATCH_ITEMS);
    int64_t seq = ll_outbox_latest_seq(&s->outbox);
    if (count == 0 || seq < 0) return;
    logf_(s, "LunaLink: sending full-state baseline at sequence %lld", (long long)seq);
    send_delta(s, snap, count, wall(s), seq, true, true);
}

static void send_next(ll_session_t *s)
{
    if (s->in_flight) return;
    if (s->retry_pending) {
        if (!reached(now(s), s->retry_at_ms)) return;
        s->retry_pending = false;
    }
    ll_batch_t *b = ll_outbox_peek(&s->outbox);
    if (b == NULL) return;
    if (s->outbox.overflowed) { send_resync(s); return; }
    send_delta(s, b->items, b->count, b->created_ms, b->seq, b->baseline, false);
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
            s->outbox.overflowed = false;
            s->resync_attempts = 0;
        } else {
            schedule_retry(s, ++s->resync_attempts);
        }
        return;
    }
    switch (ll_outbox_on_ack(&s->outbox, ack)) {
    case LL_ACT_NEXT:
        s->in_flight = false;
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

static void on_hello_ack(ll_session_t *s, const uint8_t *p, size_t n)
{
    ll_hello_ack_t ack;
    if (!ll_msg_parse_hello_ack(p, n, &ack)) { drop(s, "malformed HelloAck"); return; }
    if (!ack.accepted) {
        char why[96];
        snprintf(why, sizeof why, "master rejected the node: %s", ack.reject_reason);
        drop(s, why);
        return;
    }
    if (!ack.caps_v1) {
        drop(s, "master does not support capability negotiation (needs LunaLink 1.1 or later)");
        return;
    }
    enter(s, LL_ST_ESTABLISHED);
    s->connect_failures = 0;
    s->heartbeat_ms = (uint32_t)(ack.heartbeat_s > 0 ? ack.heartbeat_s : 5) * 1000u;
    s->last_heartbeat_ms = now(s);
    s->connected_at_ms = wall(s);
    if (s->was_established) s->reconnects++;
    s->was_established = true;
    s->retry_pending = false;
    s->last_rx_ms = now(s);
    logf_(s, "LunaLink: registered with master");
}

static void dispatch(ll_session_t *s, const ll_header_t *h, const uint8_t *p)
{
    if (h->flags & LL_FLAG_REQUIRES_ACK) {
        size_t len = ll_msg_ack(s->payload, sizeof s->payload, h->seq);
        if (!send_frame(s, LL_MSG_ACK, 0, len)) return;
    }
    if (h->flags & LL_FLAG_COMPRESSED) {
        logf_(s, "LunaLink: dropped a compressed frame (type 0x%02x); this node does not decompress", h->type);
        return;
    }
    if (s->state == LL_ST_WAIT_HELLO_ACK) {
        if (h->type == LL_MSG_HELLO_ACK) on_hello_ack(s, p, h->payload_len);
        return;
    }
    switch (h->type) {
    case LL_MSG_TAG_DELTA_ACK: {
        ll_delta_ack_t ack;
        if (ll_msg_parse_delta_ack(p, h->payload_len, &ack)) on_delta_ack(s, &ack);
        break;
    }
    case LL_MSG_TAG_WRITE_CMD:
        on_write(s, p, h->payload_len);
        break;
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
        if (r == LL_HDR_BAD_MAGIC) { drop(s, "invalid frame header"); return; }
        if (r == LL_HDR_TOO_LARGE) { drop(s, "frame larger than max-payload"); return; }
        size_t total = LL_FRAME_OVERHEAD + h.payload_len;
        if (s->rx_len < total) return;
        if (!ll_frame_crc_ok(s->rx, total)) {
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
    if (!reached(now(s), s->last_heartbeat_ms + s->heartbeat_ms)) return;
    s->last_heartbeat_ms = now(s);
    int64_t values = 0, oldest = 0;
    for (uint16_t i = 0; i < s->outbox.count; i++) {
        const ll_batch_t *b = &s->outbox.slots[(s->outbox.head + i) % LL_OUTBOX_CAPACITY];
        values += b->count;
        if (i == 0) oldest = b->created_ms;
    }
    ll_heartbeat_t hb = {.ts_ms = wall(s), .devices = 1, .pending_batches = s->outbox.count,
                         .pending_values = values, .oldest_age_s = oldest ? (double)(wall(s) - oldest) / 1000.0 : 0,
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
    s->state = LL_ST_DISCONNECTED;
}

bool ll_session_publish(ll_session_t *s, const ll_tag_value_t *items, size_t n)
{
    if (n == 0 || n > LL_MAX_BATCH_ITEMS || wall(s) < LL_MIN_VALID_UNIX_MS) return false;
    if (!s->seq_ready) {
        /* Deferred until the clock is valid: a fresh store is seeded from it (PROTOCOL.md 8.6). */
        s->seq_ready = true;
        s->seq_ok = ll_seq_init(&s->seq, s->seq_store, LL_SEQ_RESERVE, (uint64_t)wall(s));
        s->need_baseline = s->seq.needs_baseline;
        if (!s->seq_ok) logf_(s, "LunaLink: sequence store unavailable; publishing disabled");
    }
    if (!s->seq_ok) return false;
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
    if (b.count == 0) {
        memcpy(b.items, items, n * sizeof *items);
        b.count = (uint8_t)n;
    }
    ll_outbox_push(&s->outbox, &b);
    return true;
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
        break;
    }
}

ll_state_t ll_session_state(const ll_session_t *s) { return s->state; }
