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

static const ll_config_t CFG = {.host = "master", .port = 7788, .node_id = "esp32-demo-node",
    .node_name = "ESP32 Demo Node", .auth_token = "change-me-local-only", .version = "0.1.0",
    .max_payload = 1024, .ack_timeout_ms = 5000};

static void init_session(void) {
    ll_session_init(&session, &CFG,
        (ll_transport_t){f_connect, f_send, f_recv, f_close, NULL, f_secure},
        (ll_clock_t){f_unix, f_mono, NULL},
        (ll_seq_store_t){seq_load, seq_save, NULL},
        (ll_cmd_store_t){cmd_find, cmd_put, NULL},
        (ll_callbacks_t){cb_snapshot, cb_write, cb_log, NULL});
}

void setUp(void) {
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
void tearDown(void) {}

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

static int sent_frames(sent_t *out, int max) {
    int count = 0;
    size_t pos = 0;
    while (pos + LL_FRAME_OVERHEAD <= net.out_len && count < max) {
        ll_header_t h;
        TEST_ASSERT_EQUAL(LL_HDR_OK, ll_header_decode(net.out + pos, 1024, &h));
        TEST_ASSERT_TRUE(ll_frame_crc_ok(net.out + pos, LL_FRAME_OVERHEAD + h.payload_len));
        out[count++] = (sent_t){h.type, h.flags, h.seq, net.out + pos + LL_HEADER_SIZE, h.payload_len};
        pos += LL_FRAME_OVERHEAD + h.payload_len;
    }
    return count;
}

static int count_type(uint8_t type) {
    sent_t f[64];
    int n = sent_frames(f, 64), c = 0;
    for (int i = 0; i < n; i++) if (f[i].type == type) c++;
    return c;
}

/* The idx-th frame of a type (0-based), or fails the test. */
static sent_t nth(uint8_t type, int idx) {
    sent_t f[64];
    int n = sent_frames(f, 64);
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

/* ---------- tests ---------- */

void test_first_frame_is_hello_with_caps(void) {
    init_session();
    poll_n(1);
    sent_t f[4];
    TEST_ASSERT_EQUAL_INT(1, sent_frames(f, 4));
    TEST_ASSERT_EQUAL_UINT8(LL_MSG_HELLO, f[0].type);
    mpack_node_data_t pool[32];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)f[0].payload, f[0].len, pool, 32);
    mpack_tree_parse(&tree);
    mpack_node_t root = mpack_tree_root(&tree);
    char node_id[32];
    mpack_node_copy_cstr(mpack_node_array_at(root, 0), node_id, sizeof node_id);
    TEST_ASSERT_EQUAL_STRING("esp32-demo-node", node_id);
    mpack_node_t caps = mpack_node_array_at(root, 3);
    static const char *expected[] = {"tag-delta", "heartbeat", "write", "no-compression", "max-payload=1024"};
    TEST_ASSERT_EQUAL_size_t(5, mpack_node_array_length(caps));
    for (size_t i = 0; i < 5; i++) {
        char c[32];
        mpack_node_copy_cstr(mpack_node_array_at(caps, i), c, sizeof c);
        TEST_ASSERT_EQUAL_STRING(expected[i], c);
    }
    TEST_ASSERT_EQUAL(mpack_ok, mpack_tree_destroy(&tree));
    TEST_ASSERT_EQUAL(LL_ST_WAIT_HELLO_ACK, ll_session_state(&session));
}

void test_established_after_hello_ack(void) {
    init_session();
    poll_n(1);
    master_hello_ack(true, true, 7, NULL);
    poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));
    mono += 6999; poll_n(1);
    TEST_ASSERT_EQUAL_INT(0, count_type(LL_MSG_HEARTBEAT));
    mono += 1; poll_n(1);
    TEST_ASSERT_EQUAL_INT(1, count_type(LL_MSG_HEARTBEAT));
}

/* Review Focus 3 */
void test_session_rejects_master_without_caps_v1(void) {
    init_session();
    poll_n(1);
    master_hello_ack(true, false, 5, NULL);
    poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_BACKOFF, ll_session_state(&session));
    TEST_ASSERT_EQUAL_INT(1, net.closes);
    TEST_ASSERT_NOT_NULL(strstr(last_log, "does not support capability negotiation"));
}

void test_rejected_hello_backs_off(void) {
    init_session();
    poll_n(1);
    master_hello_ack(false, true, 5, "Invalid authentication token.");
    poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_BACKOFF, ll_session_state(&session));
    TEST_ASSERT_NOT_NULL(strstr(last_log, "Invalid authentication token."));
}

void test_hello_ack_timeout(void) {
    init_session();
    poll_n(1);
    mono += LL_HELLO_TIMEOUT_MS - 1; poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_WAIT_HELLO_ACK, ll_session_state(&session));
    mono += 1; poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_BACKOFF, ll_session_state(&session));
    TEST_ASSERT_EQUAL_INT(1, net.closes);
}

void test_backoff_then_reconnect(void) {
    net.fail_connect = true;
    init_session();
    poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_BACKOFF, ll_session_state(&session));
    net.fail_connect = false;
    mono += 999; poll_n(2);
    TEST_ASSERT_EQUAL_INT(1, net.connects);
    mono += 1; poll_n(2);
    TEST_ASSERT_EQUAL_INT(2, net.connects);
    TEST_ASSERT_EQUAL(LL_ST_WAIT_HELLO_ACK, ll_session_state(&session));
}

void test_first_batch_after_reboot_is_baseline(void) {
    seq_mem = (seq_mem_t){true, 1001};
    establish();
    ll_tag_value_t t = one_item(24.2);
    TEST_ASSERT_TRUE(ll_session_publish(&session, &t, 1));
    poll_n(1);
    delta_info_t d = parse_delta(nth(LL_MSG_TAG_DELTA, 0));
    TEST_ASSERT_EQUAL_INT64(1001, d.seq);
    TEST_ASSERT_TRUE(d.baseline);
    TEST_ASSERT_EQUAL_size_t(3, d.items);
}

void test_fresh_node_first_batch_is_not_baseline(void) {
    establish();
    ll_tag_value_t t = one_item(24.2);
    TEST_ASSERT_TRUE(ll_session_publish(&session, &t, 1));
    poll_n(1);
    delta_info_t d = parse_delta(nth(LL_MSG_TAG_DELTA, 0));
    TEST_ASSERT_EQUAL_INT64(S(1), d.seq);
    TEST_ASSERT_FALSE(d.baseline);
    TEST_ASSERT_EQUAL_size_t(1, d.items);
}

void test_stop_and_wait(void) {
    establish();
    ll_tag_value_t t = one_item(1);
    ll_session_publish(&session, &t, 1);
    ll_session_publish(&session, &t, 1);
    poll_n(3);
    TEST_ASSERT_EQUAL_INT(1, count_type(LL_MSG_TAG_DELTA));
    master_delta_ack(S(1), true, S(2), false, 0);
    poll_n(2);
    TEST_ASSERT_EQUAL_INT(2, count_type(LL_MSG_TAG_DELTA));
    TEST_ASSERT_EQUAL_INT64(S(2), parse_delta(nth(LL_MSG_TAG_DELTA, 1)).seq);
}

void test_ack_timeout_resends_same_sequence(void) {
    establish();
    ll_tag_value_t t = one_item(1);
    ll_session_publish(&session, &t, 1);
    poll_n(1);
    mono += 5000; poll_n(1);              /* timeout: attempts 1, retry after 2 s */
    TEST_ASSERT_EQUAL_INT(1, count_type(LL_MSG_TAG_DELTA));
    mono += 1999; poll_n(1);
    TEST_ASSERT_EQUAL_INT(1, count_type(LL_MSG_TAG_DELTA));
    mono += 1; poll_n(1);
    TEST_ASSERT_EQUAL_INT(2, count_type(LL_MSG_TAG_DELTA));
    TEST_ASSERT_EQUAL_INT64(S(1), parse_delta(nth(LL_MSG_TAG_DELTA, 1)).seq);
}

void test_gap_triggers_resync_baseline(void) {
    establish();
    ll_tag_value_t t = one_item(1);
    for (int i = 0; i < 3; i++) ll_session_publish(&session, &t, 1);
    poll_n(1);
    master_delta_ack(S(1), true, S(2), false, 0);
    poll_n(2);                             /* seq 2 sent */
    master_delta_ack(S(2), false, S(1), false, 0); /* master lost seq 1 */
    poll_n(2);
    TEST_ASSERT_EQUAL_INT(3, count_type(LL_MSG_TAG_DELTA));
    delta_info_t d = parse_delta(nth(LL_MSG_TAG_DELTA, 2));
    TEST_ASSERT_EQUAL_INT64(S(3), d.seq);
    TEST_ASSERT_TRUE(d.baseline);
    TEST_ASSERT_EQUAL_size_t(3, d.items);
    master_delta_ack(S(3), true, S(4), false, 0);
    poll_n(3);
    TEST_ASSERT_EQUAL_INT(3, count_type(LL_MSG_TAG_DELTA)); /* nothing left */
    TEST_ASSERT_EQUAL_UINT16(0, session.outbox.count);
}

void test_overflow_sends_baseline(void) {
    init_session();                        /* offline */
    ll_tag_value_t t = one_item(1);
    for (int i = 0; i < LL_OUTBOX_CAPACITY + 1; i++) TEST_ASSERT_TRUE(ll_session_publish(&session, &t, 1));
    poll_n(1);
    master_hello_ack(true, true, 5, NULL);
    poll_n(2);
    delta_info_t d = parse_delta(nth(LL_MSG_TAG_DELTA, 0));
    TEST_ASSERT_EQUAL_INT64(S(LL_OUTBOX_CAPACITY + 1), d.seq);
    TEST_ASSERT_TRUE(d.baseline);
    master_delta_ack(d.seq, true, d.seq + 1, false, 0);
    poll_n(2);
    TEST_ASSERT_EQUAL_UINT16(0, session.outbox.count);
    TEST_ASSERT_FALSE(session.outbox.overflowed);
}

void test_requires_ack_is_acknowledged(void) {
    establish();
    master_ping(LL_FLAG_REQUIRES_ACK);
    poll_n(1);
    sent_t a = nth(LL_MSG_ACK, 0);
    TEST_ASSERT_EQUAL_HEX8(0x91, a.payload[0]);
    TEST_ASSERT_EQUAL_UINT8(master_seq, a.payload[1]);
}

void test_compressed_frame_dropped(void) {
    establish();
    ll_tag_value_t t = one_item(1);
    ll_session_publish(&session, &t, 1);
    poll_n(1);
    master_delta_ack(S(1), true, S(2), false, LL_FLAG_COMPRESSED);
    poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));
    TEST_ASSERT_EQUAL_UINT16(1, session.outbox.count);
    TEST_ASSERT_NOT_NULL(strstr(last_log, "compressed"));
}

void test_crc_mismatch_skipped(void) {
    establish();
    ll_tag_value_t t = one_item(1);
    ll_session_publish(&session, &t, 1);
    poll_n(1);
    master_delta_ack(S(1), true, S(2), false, 0);
    net.in[net.in_len - 1] ^= 0xFF;          /* corrupt the CRC */
    master_ping(LL_FLAG_REQUIRES_ACK);
    poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));
    TEST_ASSERT_EQUAL_UINT16(1, session.outbox.count); /* corrupted ack ignored */
    TEST_ASSERT_EQUAL_INT(1, count_type(LL_MSG_ACK));  /* following ping handled */
}

void test_bad_magic_closes(void) {
    establish();
    memset(net.in + net.in_len, 0x55, LL_HEADER_SIZE);
    net.in_len += LL_HEADER_SIZE;
    poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_BACKOFF, ll_session_state(&session));
}

void test_oversized_payload_closes(void) {
    establish();
    uint8_t hdr[LL_FRAME_OVERHEAD];
    uint8_t dummy = 0;
    ll_frame_encode(LL_MSG_PING, 0, 1, &dummy, 0, hdr, sizeof hdr);
    hdr[13] = 0x04; hdr[14] = 0x01;          /* declare 1025 bytes */
    memcpy(net.in + net.in_len, hdr, LL_HEADER_SIZE);
    net.in_len += LL_HEADER_SIZE;
    poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_BACKOFF, ll_session_state(&session));
}

/* Review Focus 1 */
void test_session_reassembles_byte_by_byte(void) {
    init_session();
    poll_n(1);
    net.chunk = 1;
    master_hello_ack(true, true, 5, NULL);
    size_t frame_len = net.in_len;
    poll_n((int)frame_len - 1);
    TEST_ASSERT_EQUAL(LL_ST_WAIT_HELLO_ACK, ll_session_state(&session));
    poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));
}

void test_session_handles_two_frames_in_one_read(void) {
    init_session();
    poll_n(1);
    master_hello_ack(true, true, 5, NULL);
    master_ping(LL_FLAG_REQUIRES_ACK);
    poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));
    TEST_ASSERT_EQUAL_INT(1, count_type(LL_MSG_ACK));
}

void test_write_executes_and_acks(void) {
    establish();
    master_write(9, 3, 30.0, "cmd-1", unix_now + 30000, false);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(1, writes);
    write_ack_info_t w = parse_write_ack(nth(LL_MSG_TAG_WRITE_ACK, 0));
    TEST_ASSERT_EQUAL_UINT32(9, w.seq_ref);
    TEST_ASSERT_TRUE(w.success);
    TEST_ASSERT_EQUAL_UINT8(LL_WRITE_SUCCEEDED, w.status);
    uint8_t stored = 0;
    TEST_ASSERT_TRUE(cmd_find(NULL, "cmd-1", &stored));
    TEST_ASSERT_EQUAL_UINT8(LL_WRITE_SUCCEEDED, stored);
}

void test_failed_write_reports_failed(void) {
    establish();
    write_result = LL_WRITE_FAILED;
    master_write(4, 3, 150.0, "cmd-f", unix_now + 30000, false);
    poll_n(1);
    write_ack_info_t w = parse_write_ack(nth(LL_MSG_TAG_WRITE_ACK, 0));
    TEST_ASSERT_FALSE(w.success);
    TEST_ASSERT_EQUAL_UINT8(LL_WRITE_FAILED, w.status);
}

void test_write_same_command_id_not_executed_twice(void) {
    establish();
    master_write(1, 3, 30.0, "cmd-2", unix_now + 30000, false);
    master_write(2, 3, 30.0, "cmd-2", unix_now + 30000, false);
    poll_n(2);
    TEST_ASSERT_EQUAL_INT(1, writes);
    TEST_ASSERT_EQUAL_INT(2, count_type(LL_MSG_TAG_WRITE_ACK));
    TEST_ASSERT_EQUAL_UINT8(LL_WRITE_SUCCEEDED, parse_write_ack(nth(LL_MSG_TAG_WRITE_ACK, 1)).status);
}

void test_expired_write_not_executed(void) {
    establish();
    master_write(3, 3, 30.0, "cmd-3", unix_now - 1, false);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(0, writes);
    TEST_ASSERT_EQUAL_UINT8(LL_WRITE_EXPIRED, parse_write_ack(nth(LL_MSG_TAG_WRITE_ACK, 0)).status);
}

void test_query_only(void) {
    establish();
    master_write(5, 0, 0, "cmd-4", 0, true);
    poll_n(1);
    TEST_ASSERT_EQUAL_UINT8(LL_WRITE_UNKNOWN, parse_write_ack(nth(LL_MSG_TAG_WRITE_ACK, 0)).status);
    master_write(6, 3, 30.0, "cmd-4", unix_now + 30000, false);
    master_write(7, 0, 0, "cmd-4", 0, true);
    poll_n(2);
    TEST_ASSERT_EQUAL_INT(1, writes);
    TEST_ASSERT_EQUAL_UINT8(LL_WRITE_SUCCEEDED, parse_write_ack(nth(LL_MSG_TAG_WRITE_ACK, 2)).status);
}

void test_heartbeat_interval(void) {
    establish();
    mono += 5000; poll_n(1);
    TEST_ASSERT_EQUAL_INT(1, count_type(LL_MSG_HEARTBEAT));
    mono += 1000; poll_n(1);
    TEST_ASSERT_EQUAL_INT(1, count_type(LL_MSG_HEARTBEAT));
    mono += 4000; poll_n(1);
    TEST_ASSERT_EQUAL_INT(2, count_type(LL_MSG_HEARTBEAT));
}

/* Review Focus 4 */
void test_publish_refused_before_clock_valid(void) {
    unix_now = 5000;
    init_session();
    ll_tag_value_t t = one_item(1);
    TEST_ASSERT_FALSE(ll_session_publish(&session, &t, 1));
    TEST_ASSERT_EQUAL_UINT16(0, session.outbox.count);
}

void test_publish_rejects_too_many_items(void) {
    init_session();
    ll_tag_value_t items[LL_MAX_BATCH_ITEMS + 1];
    for (int i = 0; i < LL_MAX_BATCH_ITEMS + 1; i++) items[i] = one_item(i);
    TEST_ASSERT_FALSE(ll_session_publish(&session, items, LL_MAX_BATCH_ITEMS + 1));
    TEST_ASSERT_FALSE(ll_session_publish(&session, items, 0));
}

void test_reconnect_keeps_outbox(void) {
    establish();
    ll_tag_value_t t = one_item(1);
    ll_session_publish(&session, &t, 1);
    ll_session_publish(&session, &t, 1);
    poll_n(1);
    net.remote_closed = true;
    poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_BACKOFF, ll_session_state(&session));
    mono += 1000; poll_n(2);
    TEST_ASSERT_EQUAL_INT(2, count_type(LL_MSG_HELLO));
    master_hello_ack(true, true, 5, NULL);
    poll_n(2);
    TEST_ASSERT_EQUAL_INT(2, count_type(LL_MSG_TAG_DELTA));
    TEST_ASSERT_EQUAL_INT64(S(1), parse_delta(nth(LL_MSG_TAG_DELTA, 1)).seq);
}

/* Final review 1: delivery must not depend on how long ago the last retry was scheduled. */
void test_delivery_continues_after_mono_passes_2_31(void) {
    establish();
    ll_tag_value_t t = one_item(1);
    ll_session_publish(&session, &t, 1);
    poll_n(1);
    master_delta_ack(S(1), true, S(2), false, 0);
    poll_n(2);
    mono += 0x80000001u;                   /* 24.8 days of healthy uptime */
    ll_session_publish(&session, &t, 1);
    master_ping(0);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(2, count_type(LL_MSG_TAG_DELTA));
}

/* Final review 2: a half-open link is detected by silence, not only by a socket error. */
void test_silent_master_drops_link(void) {
    establish();                           /* heartbeat 5 s */
    mono += 14999; poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));
    mono += 1; poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_BACKOFF, ll_session_state(&session));
    TEST_ASSERT_NOT_NULL(strstr(last_log, "no traffic"));
}

void test_master_traffic_keeps_link_alive(void) {
    establish();
    for (int i = 0; i < 3; i++) {
        mono += 10000;
        master_ping(0);
        poll_n(1);
        TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));
    }
}

/* Final review 4: a wiped store must not restart at 1 below what the master already has. */
void test_fresh_store_seeds_sequence_from_clock(void) {
    establish();
    ll_tag_value_t t = one_item(1);
    TEST_ASSERT_TRUE(ll_session_publish(&session, &t, 1));
    poll_n(1);
    TEST_ASSERT_EQUAL_INT64(unix_now, parse_delta(nth(LL_MSG_TAG_DELTA, 0)).seq);
    TEST_ASSERT_EQUAL_UINT64((uint64_t)unix_now + LL_SEQ_RESERVE, seq_mem.hwm);
}

void test_sequence_not_seeded_before_clock_valid(void) {
    unix_now = 5000;
    init_session();
    TEST_ASSERT_FALSE(seq_mem.has);        /* nothing persisted from a 1970 clock */
}

/* Final review 5: expiry cannot be judged without a valid clock, so the write does not run. */
void test_write_with_expiry_not_executed_before_clock_valid(void) {
    unix_now = 5000;
    establish();
    master_write(1, 3, 30.0, "cmd-9", 1767225630000LL, false);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(0, writes);
    TEST_ASSERT_EQUAL_UINT8(LL_WRITE_FAILED, parse_write_ack(nth(LL_MSG_TAG_WRITE_ACK, 0)).status);
    TEST_ASSERT_FALSE(cmd_mem[0].used);   /* not recorded, so a retry after SNTP can run */
}

/* PROTOCOL.md 9: ExpiresAtMs 0 is expired, not "no limit"; and a write needs a CommandId. */
void test_write_with_zero_expiry_is_refused(void) {
    establish();
    master_write(1, 3, 30.0, "cmd-10", 0, false);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(0, writes);
    TEST_ASSERT_EQUAL_UINT8(LL_WRITE_FAILED, parse_write_ack(nth(LL_MSG_TAG_WRITE_ACK, 0)).status);
    TEST_ASSERT_FALSE(cmd_mem[0].used);
}

void test_write_without_command_id_is_refused(void) {
    establish();
    master_write(1, 3, 30.0, "", unix_now + 30000, false);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(0, writes);
    TEST_ASSERT_EQUAL_UINT8(LL_WRITE_FAILED, parse_write_ack(nth(LL_MSG_TAG_WRITE_ACK, 0)).status);
}

/* Until HelloAck accepted the session, only HelloAck, Error and Pong count. */
void test_frames_before_hello_ack_are_ignored(void) {
    init_session();
    poll_n(1);   /* connect + Hello */
    master_write(1, 3, 30.0, "early", unix_now + 30000, false);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(0, writes);
    TEST_ASSERT_EQUAL_INT(0, count_type(LL_MSG_TAG_WRITE_ACK));
    TEST_ASSERT_EQUAL(LL_ST_WAIT_HELLO_ACK, ll_session_state(&session));
    master_hello_ack(true, true, 5, NULL);   /* a valid HelloAck after the junk still establishes */
    poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));
    TEST_ASSERT_EQUAL_INT(0, writes);
}

/* Final review 7: no idempotency record means no execution. */
void test_write_not_executed_when_command_store_fails(void) {
    establish();
    cmd_put_fails = true;
    master_write(1, 3, 30.0, "cmd-11", unix_now + 30000, false);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(0, writes);
    TEST_ASSERT_EQUAL_UINT8(LL_WRITE_FAILED, parse_write_ack(nth(LL_MSG_TAG_WRITE_ACK, 0)).status);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_first_frame_is_hello_with_caps);
    RUN_TEST(test_established_after_hello_ack);
    RUN_TEST(test_session_rejects_master_without_caps_v1);
    RUN_TEST(test_rejected_hello_backs_off);
    RUN_TEST(test_hello_ack_timeout);
    RUN_TEST(test_backoff_then_reconnect);
    RUN_TEST(test_first_batch_after_reboot_is_baseline);
    RUN_TEST(test_fresh_node_first_batch_is_not_baseline);
    RUN_TEST(test_stop_and_wait);
    RUN_TEST(test_ack_timeout_resends_same_sequence);
    RUN_TEST(test_gap_triggers_resync_baseline);
    RUN_TEST(test_overflow_sends_baseline);
    RUN_TEST(test_requires_ack_is_acknowledged);
    RUN_TEST(test_compressed_frame_dropped);
    RUN_TEST(test_crc_mismatch_skipped);
    RUN_TEST(test_bad_magic_closes);
    RUN_TEST(test_oversized_payload_closes);
    RUN_TEST(test_session_reassembles_byte_by_byte);
    RUN_TEST(test_session_handles_two_frames_in_one_read);
    RUN_TEST(test_write_executes_and_acks);
    RUN_TEST(test_failed_write_reports_failed);
    RUN_TEST(test_write_same_command_id_not_executed_twice);
    RUN_TEST(test_expired_write_not_executed);
    RUN_TEST(test_query_only);
    RUN_TEST(test_heartbeat_interval);
    RUN_TEST(test_publish_refused_before_clock_valid);
    RUN_TEST(test_publish_rejects_too_many_items);
    RUN_TEST(test_reconnect_keeps_outbox);
    RUN_TEST(test_delivery_continues_after_mono_passes_2_31);
    RUN_TEST(test_silent_master_drops_link);
    RUN_TEST(test_master_traffic_keeps_link_alive);
    RUN_TEST(test_fresh_store_seeds_sequence_from_clock);
    RUN_TEST(test_sequence_not_seeded_before_clock_valid);
    RUN_TEST(test_write_with_expiry_not_executed_before_clock_valid);
    RUN_TEST(test_write_with_zero_expiry_is_refused);
    RUN_TEST(test_write_without_command_id_is_refused);
    RUN_TEST(test_frames_before_hello_ack_are_ignored);
    RUN_TEST(test_write_not_executed_when_command_store_fails);
    return UNITY_END();
}
