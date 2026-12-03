/*
 * libFuzzer: a whole node session fed with an arbitrary master byte stream.
 *
 * Input: [features][caps][mode][type][flags] then the stream.
 *   features  LL_FEAT_* bits the node offers
 *   caps      LL_FEAT_* bits the (fake) master returns in a valid HelloAck sent first
 *   mode      bit 0: wrap the stream as ONE frame of the given type and flags with a valid CRC (reaches the
 *             message decoders); bit 1: the transport is secure; bit 2: the master answers every delta with a
 *             valid TagDeltaAck; bits 4..7: receive chunk size (1 + n), so frames are split at odd places
 *   otherwise the stream is delivered raw after the HelloAck.
 * The node publishes values and events while it runs, so encoders and the outbox run against the same state.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpack.h"
#include "lunalink/ll_frame.h"
#include "lunalink/ll_session.h"
#include "lunalink/ll_value.h"

static uint8_t g_in[16384];
static size_t g_in_len, g_in_pos, g_chunk;
static uint32_t g_mono;
static bool g_secure;
static unsigned g_connects;

static int f_connect(void *c, const char *h, uint16_t p) { (void)c; (void)h; (void)p; g_connects++; return 0; }
static int f_send(void *c, const uint8_t *b, size_t n) { (void)c; (void)b; (void)n; return 0; }
static int f_recv(void *c, uint8_t *b, size_t cap, uint32_t t)
{
    (void)c; (void)t;
    if (g_in_pos >= g_in_len) return 0;
    size_t n = g_in_len - g_in_pos;
    if (n > cap) n = cap;
    if (g_chunk && n > g_chunk) n = g_chunk;
    memcpy(b, g_in + g_in_pos, n);
    g_in_pos += n;
    return (int)n;
}
static void f_close(void *c) { (void)c; }
static bool f_secure(void *c) { (void)c; return g_secure; }
static int64_t f_unix(void *c) { (void)c; return 1767225600000LL + g_mono; }
static uint32_t f_mono(void *c) { (void)c; return g_mono; }
static bool seq_load(void *c, uint64_t *h) { (void)c; *h = 1767225600000ULL; return true; }
static bool seq_save(void *c, uint64_t h) { (void)c; (void)h; return true; }
static bool cmd_find(void *c, const char *id, uint8_t *st) { (void)c; (void)id; (void)st; return false; }
static bool cmd_put(void *c, const char *id, uint8_t st) { (void)c; (void)id; (void)st; return true; }

static void make_tag(ll_tag_value_t *t, uint8_t id, double v, const char *name)
{
    memset(t, 0, sizeof *t);
    t->tag_id[0] = id;
    t->data_type = 6;
    ll_value_put_f64(v, t->value);
    t->value_len = 8;
    t->quality = 1;
    t->ts_ms = f_unix(NULL);
    t->name = name;
}
static size_t cb_snapshot(void *c, ll_tag_value_t *out, size_t cap)
{
    (void)c;
    if (cap < 2) return 0;
    make_tag(&out[0], 1, 24.1, "demo.temperature");
    make_tag(&out[1], 2, 2.5, "demo.pressure");
    return 2;
}
static uint8_t cb_write(void *c, const ll_write_cmd_t *cmd) { (void)c; (void)cmd; return LL_WRITE_SUCCEEDED; }
static void cb_log(void *c, const char *m) { (void)c; (void)m; }

static void on_remote(void *c, const ll_remote_value_t *v)
{
    (void)c;
    volatile uint8_t sink = 0;
    for (size_t i = 0; i < v->value_len; i++) sink = v->value[i];
    (void)sink;
}
static void on_event_ack(void *c, const ll_event_ack_t *a) { (void)c; (void)a; }
static bool tag_info(void *c, size_t i, ll_tag_info_t *out)
{
    (void)c;
    if (i >= 12) return false;
    memset(out, 0, sizeof *out);
    out->tag_id[0] = (uint8_t)i;
    out->name = "tag";
    out->description = "a tag with a description";
    out->unit = "C";
    out->path = "Site/Area/Tag";
    out->has_range = true;
    out->range_high = 100;
    return true;
}
static size_t subscriptions(void *c, uint8_t (*ids)[16], size_t cap)
{
    (void)c;
    size_t n = cap < 3 ? cap : 3;
    for (size_t i = 0; i < n; i++) { memset(ids[i], 0, 16); ids[i][0] = (uint8_t)i; }
    return n;
}

static void inject(uint8_t type, uint8_t flags, const uint8_t *payload, size_t len)
{
    static uint32_t seq;
    size_t n = ll_frame_encode(type, flags, ++seq, payload, len, g_in + g_in_len, sizeof g_in - g_in_len);
    g_in_len += n;
}

static void inject_hello_ack(uint32_t caps)
{
    uint8_t buf[256];
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)buf, sizeof buf);
    mpack_start_array(&w, 6);
    mpack_write_cstr(&w, "esp32-demo-node");
    mpack_write_i64(&w, f_unix(NULL));
    mpack_write_i32(&w, 5);
    mpack_write_bool(&w, true);
    mpack_write_nil(&w);
    static const struct { uint32_t bit; const char *token; } map[] = {
        {LL_FEAT_GOODBYE, "goodbye"}, {LL_FEAT_LZ4, "lz4-block"}, {LL_FEAT_NO_CRC, "no-crc"},
        {LL_FEAT_MASTER_DELTA, "master-delta"}, {LL_FEAT_BROWSE, "browse-v1"}, {LL_FEAT_EVENTS, "events-v1"}};
    uint32_t count = 1;
    for (size_t i = 0; i < 6; i++) if (caps & map[i].bit) count++;
    mpack_start_array(&w, count);
    mpack_write_cstr(&w, "caps-v1");
    for (size_t i = 0; i < 6; i++) if (caps & map[i].bit) mpack_write_cstr(&w, map[i].token);
    mpack_finish_array(&w);
    mpack_finish_array(&w);
    size_t n = mpack_writer_buffer_used(&w);
    if (mpack_writer_destroy(&w) == mpack_ok) inject(LL_MSG_HELLO_ACK, 0, buf, n);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 5) return 0;
    uint32_t features = data[0] & LL_FEAT_ALL, caps = data[1] & LL_FEAT_ALL;
    uint8_t mode = data[2], type = data[3], flags = data[4];
    const uint8_t *stream = data + 5;
    size_t n = size - 5;

    g_in_len = g_in_pos = 0;
    g_chunk = 1u + (mode >> 4);
    g_mono = 1000;
    g_secure = (mode & 2) != 0;
    g_connects = 0;
    inject_hello_ack(caps);
    if (mode & 1) {
        if (n > 3000) n = 3000;
        inject(type, flags, stream, n);
    } else {
        if (n > sizeof g_in - g_in_len) n = sizeof g_in - g_in_len;
        memcpy(g_in + g_in_len, stream, n);
        g_in_len += n;
    }

    ll_config_t cfg = {.host = "master", .port = 7788, .node_id = "esp32-demo-node", .node_name = "Fuzz node",
                       .auth_token = "token", .version = "0.2.0", .max_payload = 1024, .ack_timeout_ms = 5000,
                       .features = features};
    static ll_session_t s;   /* too large for a fuzzer stack */
    ll_session_init(&s, &cfg, (ll_transport_t){f_connect, f_send, f_recv, f_close, NULL, f_secure},
                    (ll_clock_t){f_unix, f_mono, NULL}, (ll_seq_store_t){seq_load, seq_save, NULL},
                    (ll_cmd_store_t){cmd_find, cmd_put, NULL}, (ll_callbacks_t){cb_snapshot, cb_write, cb_log, NULL});
    ll_session_set_feature_callbacks(&s, (ll_feature_callbacks_t){.on_remote = on_remote, .on_event_ack = on_event_ack,
                                                                  .tag_info = tag_info, .subscriptions = subscriptions});
    for (int i = 0; i < 60; i++) {
        g_mono += 100;
        ll_session_poll(&s, 0);
        if (i % 3 == 0) {
            ll_tag_value_t v[2];
            make_tag(&v[0], 1, (double)i, "demo.temperature");
            make_tag(&v[1], 2, 2.5, "demo.pressure");
            (void)ll_session_publish(&s, v, 2);
        }
        if (i % 7 == 0) {
            ll_event_t e = {0};
            e.event_id[0] = (uint8_t)i;
            e.severity = 100;
            e.active = true;
            snprintf(e.message, sizeof e.message, "event %d", i);
            e.ts_ms = f_unix(NULL);
            (void)ll_session_publish_event(&s, &e);
        }
    }
    (void)ll_session_stop(&s, "fuzz");
    return 0;
}
