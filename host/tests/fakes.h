#ifndef LL_TEST_FAKES_H
#define LL_TEST_FAKES_H
/* Fake network, clock and stores shared by the protocol 2.0 session tests (same as test_session.c). */
#pragma GCC diagnostic ignored "-Wunused-function"
#include <string.h>
#include "mpack.h"
#include "unity.h"
#include "lunalink/ll_frame.h"
#include "lunalink/ll_session.h"
#include "lunalink/ll_value.h"

/* ---------- fakes ---------- */

typedef struct {
    uint8_t in[8192]; size_t in_len, in_pos; size_t chunk; bool remote_closed;
    uint8_t out[32768]; size_t out_len;
    int connects, closes; bool fail_connect;
} fake_net_t;

static fake_net_t net;
static uint32_t mono;
static int64_t unix_now;
static char last_log[256];
static int writes;
static uint8_t write_result;
static bool net_secure;

typedef struct { bool has; uint64_t hwm; } seq_mem_t;
static seq_mem_t seq_mem;
typedef struct { char id[40]; uint8_t status; bool used; } cmd_entry_t;
static cmd_entry_t cmd_mem[16];

static ll_session_t session;
static uint32_t master_seq;
static bool cmd_put_fails;

/* A fresh node seeds NodeSequence from the wall clock (ms), so batch n of a fresh test node is S(n). */
#define BASE 1767225600000LL
#define S(n) (BASE + (n) - 1)

static int f_connect(void *c, const char *h, uint16_t p) {
    (void)c; (void)h; (void)p;
    net.connects++;
    if (net.fail_connect) return -1;
    net.in_len = net.in_pos = 0;
    net.remote_closed = false;
    return 0;
}
static int f_send(void *c, const uint8_t *b, size_t n) {
    (void)c;
    TEST_ASSERT_TRUE(net.out_len + n <= sizeof net.out);
    memcpy(net.out + net.out_len, b, n);
    net.out_len += n;
    return 0;
}
static int f_recv(void *c, uint8_t *b, size_t cap, uint32_t timeout) {
    (void)c; (void)timeout;
    if (net.in_pos < net.in_len) {
        size_t n = net.in_len - net.in_pos;
        if (n > cap) n = cap;
        if (net.chunk && n > net.chunk) n = net.chunk;
        memcpy(b, net.in + net.in_pos, n);
        net.in_pos += n;
        return (int)n;
    }
    return net.remote_closed ? -1 : 0;
}
static void f_close(void *c) { (void)c; net.closes++; }
static bool f_secure(void *c) { (void)c; return net_secure; }
static int64_t f_unix(void *c) { (void)c; return unix_now; }
static uint32_t f_mono(void *c) { (void)c; return mono; }

static bool seq_load(void *c, uint64_t *h) { (void)c; if (!seq_mem.has) return false; *h = seq_mem.hwm; return true; }
static bool seq_save(void *c, uint64_t h) { (void)c; seq_mem.has = true; seq_mem.hwm = h; return true; }

static bool cmd_find(void *c, const char *id, uint8_t *st) {
    (void)c;
    for (int i = 0; i < 16; i++)
        if (cmd_mem[i].used && strcmp(cmd_mem[i].id, id) == 0) { *st = cmd_mem[i].status; return true; }
    return false;
}
static bool cmd_put(void *c, const char *id, uint8_t st) {
    if (cmd_put_fails) return false;
    (void)c;
    for (int i = 0; i < 16; i++)
        if (cmd_mem[i].used && strcmp(cmd_mem[i].id, id) == 0) { cmd_mem[i].status = st; return true; }
    for (int i = 0; i < 16; i++)
        if (!cmd_mem[i].used) { cmd_mem[i].used = true; strcpy(cmd_mem[i].id, id); cmd_mem[i].status = st; return true; }
    return false;
}

static void make_tag(ll_tag_value_t *t, uint8_t id, double v, const char *name) {
    memset(t, 0, sizeof *t);
    t->tag_id[0] = id;
    t->data_type = 6;
    ll_value_put_f64(v, t->value);
    t->value_len = 8;
    t->quality = 1;
    t->ts_ms = unix_now;
    t->name = name;
}
static size_t cb_snapshot(void *c, ll_tag_value_t *out, size_t cap) {
    (void)c;
    TEST_ASSERT_TRUE(cap >= 3);
    make_tag(&out[0], 1, 24.1, "demo.temperature");
    make_tag(&out[1], 2, 2.5, "demo.pressure");
    make_tag(&out[2], 3, 24.0, "demo.setpoint");
    return 3;
}
static uint8_t cb_write(void *c, const ll_write_cmd_t *cmd) { (void)c; (void)cmd; writes++; return write_result; }
static void cb_log(void *c, const char *m) { (void)c; strncpy(last_log, m, sizeof last_log - 1); }

static ll_config_t CFG;
static void reset_cfg(void) {
    CFG = (ll_config_t){.host = "master", .port = 7788, .node_id = "esp32-demo-node",
        .node_name = "ESP32 Demo Node", .auth_token = "change-me-local-only", .version = "0.1.0",
        .max_payload = 1024, .ack_timeout_ms = 5000};
}

static void init_session(void) {
    ll_session_init(&session, &CFG,
        (ll_transport_t){f_connect, f_send, f_recv, f_close, NULL, f_secure},
        (ll_clock_t){f_unix, f_mono, NULL},
        (ll_seq_store_t){seq_load, seq_save, NULL},
        (ll_cmd_store_t){cmd_find, cmd_put, NULL},
        (ll_callbacks_t){cb_snapshot, cb_write, cb_log, NULL});
}

static void fakes_reset(void) {
    reset_cfg();
    memset(&net, 0, sizeof net);
    memset(&seq_mem, 0, sizeof seq_mem);
    memset(cmd_mem, 0, sizeof cmd_mem);
    memset(last_log, 0, sizeof last_log);
    mono = 1000;
    unix_now = 1767225600000LL;
    writes = 0;
    write_result = LL_WRITE_SUCCEEDED;
    net_secure = false;
    master_seq = 0;
    cmd_put_fails = false;
}

/* ---------- master side helpers ---------- */

static void inject_frame(uint8_t type, uint8_t flags, const uint8_t *payload, size_t len) {
    size_t n = ll_frame_encode(type, flags, ++master_seq, payload, len, net.in + net.in_len, sizeof net.in - net.in_len);
    TEST_ASSERT_TRUE(n > 0);
    net.in_len += n;
}

typedef struct { mpack_writer_t w; uint8_t buf[512]; } msg_t;
static void msg_begin(msg_t *m, uint32_t fields) {
    mpack_writer_init(&m->w, (char *)m->buf, sizeof m->buf);
    mpack_start_array(&m->w, fields);
}
static void msg_send(msg_t *m, uint8_t type, uint8_t flags) {
    mpack_finish_array(&m->w);
    size_t n = mpack_writer_buffer_used(&m->w);
    TEST_ASSERT_EQUAL(mpack_ok, mpack_writer_destroy(&m->w));
    inject_frame(type, flags, m->buf, n);
}

static void master_hello_ack(bool accepted, bool caps, int32_t hb_s, const char *reason) {
    msg_t m;
    msg_begin(&m, caps ? 6 : 5);
    mpack_write_cstr(&m.w, "esp32-demo-node");
    mpack_write_i64(&m.w, unix_now);
    mpack_write_i32(&m.w, hb_s);
    mpack_write_bool(&m.w, accepted);
    if (reason) mpack_write_cstr(&m.w, reason); else mpack_write_nil(&m.w);
    if (caps) {
        mpack_start_array(&m.w, 3);
        mpack_write_cstr(&m.w, "caps-v1");
        mpack_write_cstr(&m.w, "no-compression");
        mpack_write_cstr(&m.w, "max-payload=1024");
        mpack_finish_array(&m.w);
    }
    msg_send(&m, LL_MSG_HELLO_ACK, 0);
}

static void master_delta_ack(int64_t seq, bool accepted, int64_t expected, bool duplicate, uint8_t flags) {
    msg_t m;
    msg_begin(&m, 5);
    mpack_write_i64(&m.w, seq);
    mpack_write_bool(&m.w, accepted);
    mpack_write_i64(&m.w, expected);
    mpack_write_bool(&m.w, duplicate);
    mpack_write_nil(&m.w);
    msg_send(&m, LL_MSG_TAG_DELTA_ACK, flags);
}

static void master_write(uint32_t seq_ref, uint8_t tag, double value, const char *id, int64_t expires, bool query) {
    uint8_t tag_id[16] = {tag};
    uint8_t v[8];
    ll_value_put_f64(value, v);
    msg_t m;
    msg_begin(&m, 8);
    mpack_write_u32(&m.w, seq_ref);
    mpack_write_bin(&m.w, (const char *)tag_id, 16);
    mpack_write_bin(&m.w, (const char *)v, query ? 0 : 8);
    mpack_write_u8(&m.w, 6);
    mpack_write_cstr(&m.w, "demo.setpoint");
    mpack_write_cstr(&m.w, id);
    mpack_write_i64(&m.w, expires);
    mpack_write_bool(&m.w, query);
    msg_send(&m, LL_MSG_TAG_WRITE_CMD, 0);
}

static void master_ping(uint8_t flags) {
    msg_t m;
    msg_begin(&m, 1);
    mpack_write_i64(&m.w, unix_now);
    msg_send(&m, LL_MSG_PING, flags);
}

/* ---------- node side inspection ---------- */

typedef struct { uint8_t type, flags; uint32_t seq; const uint8_t *payload; uint32_t len; } sent_t;

static bool check_crc = true;
static int sent_frames(sent_t *out, int max) {
    int count = 0;
    size_t pos = 0;
    while (pos + LL_FRAME_OVERHEAD <= net.out_len && count < max) {
        ll_header_t h;
        TEST_ASSERT_EQUAL(LL_HDR_OK, ll_header_decode(net.out + pos, 1024, &h));
        if (check_crc) TEST_ASSERT_TRUE(ll_frame_crc_ok(net.out + pos, LL_FRAME_OVERHEAD + h.payload_len));
        out[count++] = (sent_t){h.type, h.flags, h.seq, net.out + pos + LL_HEADER_SIZE, h.payload_len};
        pos += LL_FRAME_OVERHEAD + h.payload_len;
    }
    return count;
}

static int count_type(uint8_t type) {
    sent_t f[512];
    int n = sent_frames(f, 512), c = 0;
    for (int i = 0; i < n; i++) if (f[i].type == type) c++;
    return c;
}

/* The idx-th frame of a type (0-based), or fails the test. */
static sent_t nth(uint8_t type, int idx) {
    sent_t f[512];
    int n = sent_frames(f, 512);
    for (int i = 0; i < n; i++) if (f[i].type == type && idx-- == 0) return f[i];
    TEST_FAIL_MESSAGE("frame not sent");
    return f[0];
}

typedef struct { int64_t seq; bool baseline; size_t items; } delta_info_t;
static delta_info_t parse_delta(sent_t f) {
    mpack_node_data_t pool[128];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)f.payload, f.len, pool, 128);
    mpack_tree_parse(&tree);
    mpack_node_t root = mpack_tree_root(&tree);
    delta_info_t d = {mpack_node_i64(mpack_node_array_at(root, 2)), mpack_node_bool(mpack_node_array_at(root, 3)),
                      mpack_node_array_length(mpack_node_array_at(root, 0))};
    TEST_ASSERT_EQUAL(mpack_ok, mpack_tree_destroy(&tree));
    return d;
}

typedef struct { uint32_t seq_ref; bool success; uint8_t status; } write_ack_info_t;
static write_ack_info_t parse_write_ack(sent_t f) {
    mpack_node_data_t pool[16];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)f.payload, f.len, pool, 16);
    mpack_tree_parse(&tree);
    mpack_node_t root = mpack_tree_root(&tree);
    write_ack_info_t w = {mpack_node_u32(mpack_node_array_at(root, 0)), mpack_node_bool(mpack_node_array_at(root, 1)),
                          mpack_node_u8(mpack_node_array_at(root, 4))};
    TEST_ASSERT_EQUAL(mpack_ok, mpack_tree_destroy(&tree));
    return w;
}

static void poll_n(int n) { for (int i = 0; i < n; i++) ll_session_poll(&session, 0); }

static void establish(void) {
    init_session();
    poll_n(1);                         /* connect + Hello */
    master_hello_ack(true, true, 5, NULL);
    poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));
}

static ll_tag_value_t one_item(double v) {
    ll_tag_value_t t;
    make_tag(&t, 1, v, "demo.temperature");
    return t;
}


/* ---------- additions for protocol 2.0 ---------- */

static void master_hello_ack_caps(bool accepted, int32_t hb_s, const char *reason, const char *const *caps, size_t ncaps,
                                  const uint8_t *versions, size_t nversions) {
    msg_t m;
    msg_begin(&m, versions ? 7 : 6);
    mpack_write_cstr(&m.w, "esp32-demo-node");
    mpack_write_i64(&m.w, unix_now);
    mpack_write_i32(&m.w, hb_s);
    mpack_write_bool(&m.w, accepted);
    if (reason) mpack_write_cstr(&m.w, reason); else mpack_write_nil(&m.w);
    mpack_start_array(&m.w, (uint32_t)ncaps);
    for (size_t i = 0; i < ncaps; i++) mpack_write_cstr(&m.w, caps[i]);
    mpack_finish_array(&m.w);
    if (versions) {
        mpack_start_array(&m.w, (uint32_t)nversions);
        for (size_t i = 0; i < nversions; i++) mpack_write_u8(&m.w, versions[i]);
        mpack_finish_array(&m.w);
    }
    msg_send(&m, LL_MSG_HELLO_ACK, 0);
}

/* Establishes with the config in CFG and the master honouring exactly `caps` (caps-v1 is added). */
static void establish_with(const char *const *caps, size_t ncaps) {
    const char *all[16] = {"caps-v1"};
    for (size_t i = 0; i < ncaps; i++) all[1 + i] = caps[i];
    init_session();
    ll_session_poll(&session, 0);
    master_hello_ack_caps(true, 5, NULL, all, 1 + ncaps, NULL, 0);
    ll_session_poll(&session, 0);
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));
}

/* Clears what the node has sent so far, so a test only looks at what follows. */
static void forget_sent(void) { net.out_len = 0; }

static bool mpack_str_is(mpack_node_t n, const char *lit) {
    char buf[64];
    if (mpack_node_type(n) != mpack_type_str || mpack_node_strlen(n) >= sizeof buf) return false;
    mpack_node_copy_cstr(n, buf, sizeof buf);
    return strcmp(buf, lit) == 0;
}

#endif
