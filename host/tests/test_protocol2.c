/* Protocol 2.0 node features at session level: each is negotiated by a capability token (PROTOCOL.md 6.4). */
#include "fakes.h"
#include "lz4.h"

/* ---------- application side ---------- */

#define TABLE 30
static int remote_count;
static ll_remote_value_t remote_last;
static uint8_t remote_value_copy[16];
static int event_acks;
static ll_event_ack_t event_ack_last;
static size_t table_size;
static bool long_desc = true;

static void on_remote(void *c, const ll_remote_value_t *v) {
    (void)c;
    remote_count++;
    remote_last = *v;
    memcpy(remote_value_copy, v->value, v->value_len < 16 ? v->value_len : 16);
}
static void on_event_ack(void *c, const ll_event_ack_t *a) { (void)c; event_acks++; event_ack_last = *a; }

static char name_buf[TABLE][24], path_buf[TABLE][40];
static const char *LONG_DESC = "A deliberately long description so that only a few tags fit into one BrowseResp "
                               "and the node has to page the answer by its transmit buffer";
static bool tag_info(void *c, size_t i, ll_tag_info_t *t) {
    (void)c;
    if (i >= table_size) return false;
    memset(t, 0, sizeof *t);
    t->tag_id[0] = (uint8_t)(i + 1);
    snprintf(name_buf[i], sizeof name_buf[i], "tag%02u", (unsigned)i);
    snprintf(path_buf[i], sizeof path_buf[i], "%s/Tag%02u", i < 10 ? "Site/A" : "Site/B", (unsigned)i);
    t->name = name_buf[i];
    t->description = long_desc ? LONG_DESC : "short";
    t->unit = "C";
    t->path = path_buf[i];
    snprintf(t->current_value, sizeof t->current_value, "%u.5", (unsigned)i);
    t->quality = 1;
    t->data_type = LL_DT_FLOAT64;
    t->ts_ms = unix_now;
    t->has_range = true;
    t->range_low = 0;
    t->range_high = 100;
    t->writable = (i == 3);
    t->has_deadband = (i == 4);
    t->deadband = 0.25;
    return true;
}
static size_t subscriptions(void *c, uint8_t (*ids)[16], size_t cap) {
    (void)c;
    TEST_ASSERT_TRUE(cap >= 2);
    memset(ids, 0, 2 * 16);
    ids[0][0] = 0xA1;
    ids[1][0] = 0xA2;
    return 2;
}

static void use_feature_callbacks(void) {
    ll_session_set_feature_callbacks(&session, (ll_feature_callbacks_t){NULL, on_remote, on_event_ack, tag_info, subscriptions});
}

void setUp(void) {
    fakes_reset();
    remote_count = 0;
    event_acks = 0;
    table_size = TABLE;
    long_desc = true;
    check_crc = true;
}
void tearDown(void) {}

/* Starts a session with the given features and callbacks, completes the handshake with the master honouring caps. */
static void establish_features(uint32_t features, const char *const *caps, size_t ncaps) {
    CFG.features = features;
    init_session();
    use_feature_callbacks();
    ll_session_poll(&session, 0);
    const char *all[16] = {"caps-v1"};
    for (size_t i = 0; i < ncaps; i++) all[1 + i] = caps[i];
    master_hello_ack_caps(true, 5, NULL, all, 1 + ncaps, NULL, 0);
    ll_session_poll(&session, 0);
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));
}

static size_t hello_caps(char caps[16][32]) {
    sent_t f = nth(LL_MSG_HELLO, 0);
    mpack_node_data_t pool[64];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)f.payload, f.len, pool, 64);
    mpack_tree_parse(&tree);
    mpack_node_t c = mpack_node_array_at(mpack_tree_root(&tree), 3);
    size_t n = mpack_node_array_length(c);
    for (size_t i = 0; i < n; i++) mpack_node_copy_cstr(mpack_node_array_at(c, i), caps[i], 32);
    TEST_ASSERT_EQUAL(mpack_ok, mpack_tree_destroy(&tree));
    return n;
}

static bool has_cap(char caps[16][32], size_t n, const char *tok) {
    for (size_t i = 0; i < n; i++) if (strcmp(caps[i], tok) == 0) return true;
    return false;
}

/* ---------- capabilities in Hello ---------- */

void test_default_config_offers_nothing_new(void) {
    init_session();
    ll_session_poll(&session, 0);
    char caps[16][32];
    size_t n = hello_caps(caps);
    TEST_ASSERT_EQUAL_size_t(5, n);
    TEST_ASSERT_TRUE(has_cap(caps, n, "no-compression"));
}

void test_all_features_offered_with_callbacks(void) {
    CFG.features = LL_FEAT_ALL;
    init_session();
    use_feature_callbacks();
    ll_session_poll(&session, 0);
    char caps[16][32];
    size_t n = hello_caps(caps);
    TEST_ASSERT_TRUE(has_cap(caps, n, "lz4-block"));
    TEST_ASSERT_FALSE_MESSAGE(has_cap(caps, n, "no-compression"), "lz4-block replaces no-compression");
    TEST_ASSERT_TRUE(has_cap(caps, n, "goodbye"));
    TEST_ASSERT_TRUE(has_cap(caps, n, "master-delta"));
    TEST_ASSERT_TRUE(has_cap(caps, n, "browse-v1"));
    TEST_ASSERT_TRUE(has_cap(caps, n, "events-v1"));
    TEST_ASSERT_TRUE(has_cap(caps, n, "max-payload=1024"));
    TEST_ASSERT_FALSE_MESSAGE(has_cap(caps, n, "no-crc"), "no-crc is only offered on TLS");
}

void test_features_without_callbacks_are_not_offered(void) {
    CFG.features = LL_FEAT_ALL;
    init_session();   /* no feature callbacks */
    ll_session_poll(&session, 0);
    char caps[16][32];
    size_t n = hello_caps(caps);
    TEST_ASSERT_FALSE(has_cap(caps, n, "master-delta"));
    TEST_ASSERT_FALSE(has_cap(caps, n, "browse-v1"));
    TEST_ASSERT_TRUE(has_cap(caps, n, "goodbye"));
}

void test_no_crc_offered_only_when_transport_is_secure(void) {
    CFG.features = LL_FEAT_ALL;
    net_secure = true;
    init_session();
    use_feature_callbacks();
    ll_session_poll(&session, 0);
    char caps[16][32];
    size_t n = hello_caps(caps);
    TEST_ASSERT_TRUE(has_cap(caps, n, "no-crc"));
}

void test_master_token_that_was_not_offered_is_ignored(void) {
    static const char *caps[] = {"goodbye", "events-v1", "no-crc"};
    CFG.features = LL_FEAT_GOODBYE;   /* only goodbye is offered */
    init_session();
    ll_session_poll(&session, 0);
    master_hello_ack_caps(true, 5, NULL, (const char *[]){"caps-v1", caps[0], caps[1], caps[2]}, 4, NULL, 0);
    ll_session_poll(&session, 0);
    TEST_ASSERT_EQUAL_UINT32(LL_FEAT_GOODBYE, ll_session_active_features(&session));
}

void test_tokens_compare_case_insensitively(void) {
    static const char *caps[] = {"GoodBye"};
    establish_features(LL_FEAT_GOODBYE, caps, 1);
    TEST_ASSERT_EQUAL_UINT32(LL_FEAT_GOODBYE, ll_session_active_features(&session));
}

/* ---------- HelloAck key 6 and rejection by version ---------- */

void test_hello_ack_with_supported_versions_is_accepted(void) {
    init_session();
    ll_session_poll(&session, 0);
    uint8_t versions[] = {1, 2};
    master_hello_ack_caps(true, 5, NULL, (const char *[]){"caps-v1", "no-compression"}, 2, versions, 2);
    ll_session_poll(&session, 0);
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));
}

void test_unsupported_version_rejection_is_logged_with_versions(void) {
    init_session();
    ll_session_poll(&session, 0);
    uint8_t versions[] = {3};
    master_hello_ack_caps(false, 5, "unsupported-version", (const char *[]){"caps-v1"}, 1, versions, 1);
    ll_session_poll(&session, 0);
    TEST_ASSERT_EQUAL(LL_ST_BACKOFF, ll_session_state(&session));
    TEST_ASSERT_NOT_NULL(strstr(last_log, "unsupported-version"));
    TEST_ASSERT_NOT_NULL(strstr(last_log, "frame version 3"));
}

/* ---------- frame Version byte ---------- */

static void inject_with_version(uint8_t version) {
    size_t at = net.in_len;
    msg_t m;
    msg_begin(&m, 1);
    mpack_write_i64(&m.w, unix_now);
    mpack_finish_array(&m.w);
    size_t n = mpack_writer_buffer_used(&m.w);
    mpack_writer_destroy(&m.w);
    inject_frame(LL_MSG_PING, 0, m.buf, n);
    net.in[at + 4] = version;
}

void test_unknown_frame_version_sends_error_4_and_closes(void) {
    establish_features(0, NULL, 0);
    forget_sent();
    inject_with_version(2);
    ll_session_poll(&session, 0);
    TEST_ASSERT_EQUAL(LL_ST_BACKOFF, ll_session_state(&session));
    sent_t e = nth(LL_MSG_ERROR, 0);
    int32_t code;
    char msg[201];
    TEST_ASSERT_TRUE(ll_msg_parse_error(e.payload, e.len, &code, msg));
    TEST_ASSERT_EQUAL_INT32(4, code);
    TEST_ASSERT_EQUAL_INT(1, net.closes);
}

void test_bad_magic_and_oversize_send_errors_when_established(void) {
    establish_features(0, NULL, 0);
    forget_sent();
    memset(net.in + net.in_len, 0xAB, 20);
    net.in_len += 20;
    ll_session_poll(&session, 0);
    sent_t e = nth(LL_MSG_ERROR, 0);
    int32_t code;
    char msg[201];
    TEST_ASSERT_TRUE(ll_msg_parse_error(e.payload, e.len, &code, msg));
    TEST_ASSERT_EQUAL_INT32(1, code);
}

void test_bad_version_before_hello_ack_closes_without_sending_error(void) {
    init_session();
    ll_session_poll(&session, 0);
    forget_sent();
    inject_with_version(7);
    ll_session_poll(&session, 0);
    TEST_ASSERT_EQUAL(LL_ST_BACKOFF, ll_session_state(&session));
    TEST_ASSERT_EQUAL_size_t(0, net.out_len);   /* only Hello or Ping may precede HelloAck (PROTOCOL.md 6.2) */
}

/* ---------- Goodbye ---------- */

static ll_tag_value_t item(double v) {
    ll_tag_value_t t;
    make_tag(&t, 1, v, "demo.temperature");
    return t;
}

void test_goodbye_sent_on_planned_stop(void) {
    static const char *caps[] = {"goodbye"};
    establish_features(LL_FEAT_GOODBYE, caps, 1);
    ll_tag_value_t t = item(1.0);
    TEST_ASSERT_TRUE(ll_session_publish(&session, &t, 1));
    forget_sent();
    TEST_ASSERT_TRUE(ll_session_stop(&session, "service-stop"));
    sent_t g = nth(LL_MSG_GOODBYE, 0);
    mpack_node_data_t pool[8];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)g.payload, g.len, pool, 8);
    mpack_tree_parse(&tree);
    TEST_ASSERT_EQUAL_size_t(1, mpack_node_array_length(mpack_tree_root(&tree)));
    TEST_ASSERT_TRUE(mpack_str_is(mpack_node_array_at(mpack_tree_root(&tree), 0), "service-stop"));
    TEST_ASSERT_EQUAL(mpack_ok, mpack_tree_destroy(&tree));
    TEST_ASSERT_EQUAL_INT(1, net.closes);
    TEST_ASSERT_EQUAL(LL_ST_STOPPED, ll_session_state(&session));
    TEST_ASSERT_EQUAL_UINT16(1, session.outbox.count);   /* batches stay in the outbox */
}

void test_goodbye_not_sent_when_not_negotiated(void) {
    establish_features(LL_FEAT_GOODBYE, NULL, 0);   /* offered, master did not agree */
    forget_sent();
    TEST_ASSERT_FALSE(ll_session_stop(&session, "service-stop"));
    TEST_ASSERT_EQUAL_INT(0, count_type(LL_MSG_GOODBYE));
    TEST_ASSERT_EQUAL_INT(1, net.closes);
}

void test_stopped_session_does_not_reconnect_until_started(void) {
    static const char *caps[] = {"goodbye"};
    establish_features(LL_FEAT_GOODBYE, caps, 1);
    ll_session_stop(&session, NULL);
    int connects = net.connects;
    mono += 60000;
    poll_n(5);
    TEST_ASSERT_EQUAL_INT(connects, net.connects);
    ll_session_start(&session);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(connects + 1, net.connects);
}

void test_stop_before_established_just_closes(void) {
    init_session();
    ll_session_poll(&session, 0);
    TEST_ASSERT_FALSE(ll_session_stop(&session, "x"));
    TEST_ASSERT_EQUAL_INT(1, net.closes);
    TEST_ASSERT_EQUAL(LL_ST_STOPPED, ll_session_state(&session));
}

void test_goodbye_reason_is_limited_to_200_characters(void) {
    uint8_t buf[400];
    char reason[300];
    memset(reason, 'x', sizeof reason - 1);
    reason[sizeof reason - 1] = '\0';
    size_t n = ll_msg_goodbye(buf, sizeof buf, reason);
    mpack_node_data_t pool[8];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)buf, n, pool, 8);
    mpack_tree_parse(&tree);
    TEST_ASSERT_EQUAL_size_t(200, mpack_node_strlen(mpack_node_array_at(mpack_tree_root(&tree), 0)));
    mpack_tree_destroy(&tree);
}

/* ---------- Error from the master ---------- */

static void master_error(int32_t code, const char *text) {
    msg_t m;
    msg_begin(&m, 2);
    mpack_write_i32(&m.w, code);
    mpack_write_cstr(&m.w, text);
    msg_send(&m, LL_MSG_ERROR, 0);
}

void test_master_error_is_logged_and_not_answered(void) {
    establish_features(0, NULL, 0);
    forget_sent();
    master_error(7, "no frame within 15 s");
    poll_n(1);
    TEST_ASSERT_NOT_NULL(strstr(last_log, "Error 7"));
    TEST_ASSERT_NOT_NULL(strstr(last_log, "heartbeat-timeout"));
    TEST_ASSERT_NOT_NULL(strstr(last_log, "no frame within 15 s"));
    TEST_ASSERT_EQUAL_size_t(0, net.out_len);
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));   /* waits for the master to close */
}

void test_connection_is_dropped_when_master_closes_after_error(void) {
    establish_features(0, NULL, 0);
    master_error(8, "shutting down");
    net.remote_closed = true;
    poll_n(2);
    TEST_ASSERT_EQUAL(LL_ST_BACKOFF, ll_session_state(&session));
}

void test_node_closes_if_master_keeps_connection_open_after_error(void) {
    establish_features(0, NULL, 0);
    master_error(9, "unauthorized tag");
    poll_n(1);
    mono += LL_ERROR_CLOSE_MS - 1;
    poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));
    mono += 1;
    poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_BACKOFF, ll_session_state(&session));
}

void test_unknown_error_code_is_accepted(void) {
    establish_features(0, NULL, 0);
    master_error(4242, "future");
    poll_n(1);
    TEST_ASSERT_NOT_NULL(strstr(last_log, "Error 4242"));
}

void test_no_data_sent_after_master_error(void) {
    establish_features(0, NULL, 0);
    forget_sent();
    master_error(8, "shutting down");
    poll_n(1);
    ll_tag_value_t t = item(2.0);
    ll_session_publish(&session, &t, 1);
    mono += 6000;
    poll_n(2);
    TEST_ASSERT_EQUAL_size_t(0, net.out_len);
}

/* ---------- lz4-block ---------- */

static void inject_write_cmd_payload(uint8_t *out, size_t *len, const char *id) {
    uint8_t tag_id[16] = {3};
    uint8_t v[8];
    ll_value_put_f64(30.0, v);
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)out, 512);
    mpack_start_array(&w, 8);
    mpack_write_u32(&w, 1);
    mpack_write_bin(&w, (const char *)tag_id, 16);
    mpack_write_bin(&w, (const char *)v, 8);
    mpack_write_u8(&w, 6);
    mpack_write_cstr(&w, "demo.setpoint");
    mpack_write_cstr(&w, id);
    mpack_write_i64(&w, unix_now + 30000);
    mpack_write_bool(&w, false);
    mpack_finish_array(&w);
    *len = mpack_writer_buffer_used(&w);
    mpack_writer_destroy(&w);
}

/* A write command compressed in the portable container: ULEB128 length + raw LZ4 block. */
static size_t portable_container(const uint8_t *raw, size_t raw_len, uint8_t *out) {
    size_t n = 0;
    size_t v = raw_len;
    do { out[n++] = (uint8_t)((v & 0x7F) | (v > 0x7F ? 0x80 : 0)); v >>= 7; } while (v);
    int c = LZ4_compress_default((const char *)raw, (char *)out + n, (int)raw_len, 400);
    TEST_ASSERT_TRUE(c > 0);
    return n + (size_t)c;
}

void test_lz4_block_frame_is_decompressed(void) {
    static const char *caps[] = {"lz4-block"};
    establish_features(LL_FEAT_LZ4, caps, 1);
    uint8_t raw[512], packed[512];
    size_t raw_len, packed_len;
    inject_write_cmd_payload(raw, &raw_len, "lz4-cmd-1");
    packed_len = portable_container(raw, raw_len, packed);
    inject_frame(LL_MSG_TAG_WRITE_CMD, LL_FLAG_COMPRESSED, packed, packed_len);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(1, writes);
    TEST_ASSERT_EQUAL_UINT8(LL_WRITE_SUCCEEDED, parse_write_ack(nth(LL_MSG_TAG_WRITE_ACK, 0)).status);
}

void test_pickler_container_is_decompressed_when_master_lacks_lz4_block(void) {
    establish_features(LL_FEAT_LZ4, NULL, 0);   /* master did not return lz4-block: revision 1.x container */
    uint8_t raw[512], block[512], packed[520];
    size_t raw_len;
    inject_write_cmd_payload(raw, &raw_len, "lz4-cmd-2");
    int c = LZ4_compress_default((const char *)raw, (char *)block, (int)raw_len, sizeof block);
    TEST_ASSERT_TRUE(c > 0 && (size_t)c < raw_len);
    size_t diff = raw_len - (size_t)c;
    TEST_ASSERT_TRUE(diff < 256);
    packed[0] = 0x40;   /* version 0, Diff is 1 byte */
    packed[1] = (uint8_t)diff;
    memcpy(packed + 2, block, (size_t)c);
    inject_frame(LL_MSG_TAG_WRITE_CMD, LL_FLAG_COMPRESSED, packed, 2 + (size_t)c);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(1, writes);
}

void test_pickler_container_stored_uncompressed(void) {
    establish_features(LL_FEAT_LZ4, NULL, 0);
    uint8_t raw[512], packed[520];
    size_t raw_len;
    inject_write_cmd_payload(raw, &raw_len, "lz4-cmd-3");
    packed[0] = 0x00;   /* Diff width 0: data as is */
    memcpy(packed + 1, raw, raw_len);
    inject_frame(LL_MSG_TAG_WRITE_CMD, LL_FLAG_COMPRESSED, packed, 1 + raw_len);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(1, writes);
}

void test_undecodable_compressed_payload_is_ignored(void) {
    static const char *caps[] = {"lz4-block"};
    establish_features(LL_FEAT_LZ4, caps, 1);
    uint8_t raw[512], packed[512];
    size_t raw_len;
    inject_write_cmd_payload(raw, &raw_len, "lz4-cmd-4");
    size_t packed_len = portable_container(raw, raw_len, packed);
    packed[0] = (uint8_t)(packed[0] + 1);   /* announces one byte too many */
    inject_frame(LL_MSG_TAG_WRITE_CMD, LL_FLAG_COMPRESSED, packed, packed_len);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(0, writes);
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));   /* ignored, connection kept (PROTOCOL.md 13) */
    TEST_ASSERT_NOT_NULL(strstr(last_log, "undecodable"));
}

void test_compressed_frame_dropped_when_lz4_not_offered(void) {
    establish_features(0, NULL, 0);
    uint8_t raw[512], packed[512];
    size_t raw_len;
    inject_write_cmd_payload(raw, &raw_len, "lz4-cmd-5");
    size_t packed_len = portable_container(raw, raw_len, packed);
    inject_frame(LL_MSG_TAG_WRITE_CMD, LL_FLAG_COMPRESSED, packed, packed_len);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(0, writes);
    TEST_ASSERT_NOT_NULL(strstr(last_log, "dropped a compressed frame"));
}

void test_compressed_payload_larger_than_buffer_is_ignored(void) {
    static const char *caps[] = {"lz4-block"};
    establish_features(LL_FEAT_LZ4, caps, 1);
    static uint8_t big[3000];
    memset(big, 0, sizeof big);
    uint8_t packed[64];
    size_t n = 0, v = sizeof big;
    do { packed[n++] = (uint8_t)((v & 0x7F) | (v > 0x7F ? 0x80 : 0)); v >>= 7; } while (v);
    int c = LZ4_compress_default((const char *)big, (char *)packed + n, (int)sizeof big, (int)(sizeof packed - n));
    TEST_ASSERT_TRUE(c > 0);
    inject_frame(LL_MSG_TAG_WRITE_CMD, LL_FLAG_COMPRESSED, packed, n + (size_t)c);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(0, writes);
    TEST_ASSERT_NOT_NULL(strstr(last_log, "undecodable"));
}

/* ---------- no-crc ---------- */

static void inject_without_crc(uint8_t type, const uint8_t *payload, size_t len) {
    size_t at = net.in_len;
    inject_frame(type, 0, payload, len);
    ll_frame_clear_crc(net.in + at, net.in_len - at);
}

void test_no_crc_negotiated_on_tls(void) {
    static const char *caps[] = {"no-crc"};
    CFG.features = LL_FEAT_NO_CRC;
    net_secure = true;
    init_session();
    ll_session_poll(&session, 0);
    master_hello_ack_caps(true, 5, NULL, (const char *[]){"caps-v1", caps[0]}, 2, NULL, 0);
    ll_session_poll(&session, 0);
    TEST_ASSERT_EQUAL_UINT32(LL_FEAT_NO_CRC, ll_session_active_features(&session));
    /* Hello keeps its CRC, every later frame has 0x0000 */
    sent_t hello = nth(LL_MSG_HELLO, 0);
    TEST_ASSERT_TRUE(ll_frame_crc_ok(hello.payload - LL_HEADER_SIZE, LL_FRAME_OVERHEAD + hello.len));
    forget_sent();
    ll_tag_value_t t = item(1.0);
    ll_session_publish(&session, &t, 1);
    poll_n(1);
    check_crc = false;
    sent_t d = nth(LL_MSG_TAG_DELTA, 0);
    const uint8_t *crc = d.payload + d.len;
    TEST_ASSERT_EQUAL_UINT8(0, crc[0]);
    TEST_ASSERT_EQUAL_UINT8(0, crc[1]);
    /* an incoming frame with CRC 0x0000 is accepted */
    uint8_t raw[512];
    size_t raw_len;
    inject_write_cmd_payload(raw, &raw_len, "nocrc-1");
    inject_without_crc(LL_MSG_TAG_WRITE_CMD, raw, raw_len);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(1, writes);
}

void test_no_crc_ignored_without_tls(void) {
    CFG.features = LL_FEAT_NO_CRC;
    net_secure = false;
    init_session();
    ll_session_poll(&session, 0);
    master_hello_ack_caps(true, 5, NULL, (const char *[]){"caps-v1", "no-crc"}, 2, NULL, 0);
    ll_session_poll(&session, 0);
    TEST_ASSERT_EQUAL_UINT32(0, ll_session_active_features(&session));
    uint8_t raw[512];
    size_t raw_len;
    inject_write_cmd_payload(raw, &raw_len, "nocrc-2");
    inject_without_crc(LL_MSG_TAG_WRITE_CMD, raw, raw_len);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(0, writes);
    TEST_ASSERT_NOT_NULL(strstr(last_log, "CRC mismatch"));
}

void test_no_crc_not_applied_when_master_does_not_return_it(void) {
    CFG.features = LL_FEAT_NO_CRC;
    net_secure = true;
    init_session();
    ll_session_poll(&session, 0);
    master_hello_ack_caps(true, 5, NULL, (const char *[]){"caps-v1"}, 1, NULL, 0);
    ll_session_poll(&session, 0);
    forget_sent();
    ll_tag_value_t t = item(1.0);
    ll_session_publish(&session, &t, 1);
    poll_n(1);
    sent_t d = nth(LL_MSG_TAG_DELTA, 0);   /* sent_frames checks the CRC */
    TEST_ASSERT_TRUE(d.len > 0);
}

void test_no_crc_resets_on_reconnect(void) {
    CFG.features = LL_FEAT_NO_CRC;
    net_secure = true;
    init_session();
    ll_session_poll(&session, 0);
    master_hello_ack_caps(true, 5, NULL, (const char *[]){"caps-v1", "no-crc"}, 2, NULL, 0);
    ll_session_poll(&session, 0);
    net.remote_closed = true;
    poll_n(1);
    TEST_ASSERT_EQUAL(LL_ST_BACKOFF, ll_session_state(&session));
    mono += 120000;
    poll_n(2);   /* leave backoff, reconnect */
    TEST_ASSERT_EQUAL(LL_ST_WAIT_HELLO_ACK, ll_session_state(&session));
    TEST_ASSERT_EQUAL_UINT32(0, ll_session_active_features(&session));
}

/* ---------- heartbeat timestamp ---------- */

static int64_t heartbeat_ts(void) {
    sent_t h = nth(LL_MSG_HEARTBEAT, 0);
    mpack_node_data_t pool[32];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)h.payload, h.len, pool, 32);
    mpack_tree_parse(&tree);
    int64_t ts = mpack_node_i64(mpack_node_array_at(mpack_tree_root(&tree), 0));
    mpack_tree_destroy(&tree);
    return ts;
}

void test_heartbeat_carries_current_unix_ms(void) {
    establish_features(0, NULL, 0);
    mono += 5000;
    unix_now += 5000;
    poll_n(1);
    TEST_ASSERT_TRUE(heartbeat_ts() == unix_now);
}

void test_heartbeat_timestamp_is_zero_without_clock(void) {
    unix_now = 3000;   /* the clock has not been set */
    establish_features(0, NULL, 0);
    mono += 5000;
    poll_n(1);
    TEST_ASSERT_TRUE(heartbeat_ts() == 0);
}

/* ---------- master-delta ---------- */

static void master_tag_delta(int items) {
    msg_t m;
    msg_begin(&m, 4);
    mpack_start_array(&m.w, (uint32_t)items);
    for (int i = 0; i < items; i++) {
        uint8_t id[16] = {(uint8_t)(0x40 + i)};
        uint8_t v[8];
        ll_value_put_f64(10.0 + i, v);
        mpack_start_array(&m.w, 6);
        mpack_write_bin(&m.w, (const char *)id, 16);
        mpack_write_bin(&m.w, (const char *)v, 8);
        mpack_write_u8(&m.w, 1);
        mpack_write_i64(&m.w, unix_now - 5);
        mpack_write_u8(&m.w, 6);
        mpack_write_nil(&m.w);
        mpack_finish_array(&m.w);
    }
    mpack_finish_array(&m.w);
    mpack_write_i64(&m.w, unix_now);
    mpack_write_i64(&m.w, 0);
    mpack_write_bool(&m.w, false);
    msg_send(&m, LL_MSG_TAG_DELTA, 0);
}

void test_master_delta_values_reach_the_application(void) {
    static const char *caps[] = {"master-delta"};
    establish_features(LL_FEAT_MASTER_DELTA, caps, 1);
    master_tag_delta(2);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(2, remote_count);
    TEST_ASSERT_EQUAL_UINT8(0x41, remote_last.tag_id[0]);
    TEST_ASSERT_EQUAL_UINT8(LL_DT_FLOAT64, remote_last.data_type);
    TEST_ASSERT_EQUAL_UINT8(1, remote_last.quality);
    TEST_ASSERT_EQUAL_size_t(8, remote_last.value_len);
    double v;
    TEST_ASSERT_TRUE(ll_value_get_number(remote_value_copy, 8, LL_DT_FLOAT64, &v));
    TEST_ASSERT_TRUE(v == 11.0);
    TEST_ASSERT_TRUE(remote_last.ts_ms == unix_now - 5);
}

void test_master_delta_is_not_answered_and_does_not_touch_the_outbox(void) {
    static const char *caps[] = {"master-delta"};
    establish_features(LL_FEAT_MASTER_DELTA, caps, 1);
    forget_sent();
    master_tag_delta(1);
    poll_n(1);
    TEST_ASSERT_EQUAL_size_t(0, net.out_len);
    TEST_ASSERT_EQUAL_UINT16(0, session.outbox.count);
}

void test_subscribe_sent_after_master_delta_is_negotiated(void) {
    static const char *caps[] = {"master-delta"};
    establish_features(LL_FEAT_MASTER_DELTA, caps, 1);
    sent_t s = nth(LL_MSG_SUBSCRIBE, 0);
    mpack_node_data_t pool[16];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)s.payload, s.len, pool, 16);
    mpack_tree_parse(&tree);
    mpack_node_t ids = mpack_node_array_at(mpack_tree_root(&tree), 0);
    TEST_ASSERT_EQUAL_size_t(2, mpack_node_array_length(ids));
    TEST_ASSERT_EQUAL_UINT8(0xA2, (uint8_t)mpack_node_bin_data(mpack_node_array_at(ids, 1))[0]);
    mpack_tree_destroy(&tree);
}

void test_no_subscribe_when_master_did_not_agree(void) {
    establish_features(LL_FEAT_MASTER_DELTA, NULL, 0);
    TEST_ASSERT_EQUAL_INT(0, count_type(LL_MSG_SUBSCRIBE));
}

void test_master_delta_ignored_without_callback(void) {
    CFG.features = LL_FEAT_MASTER_DELTA;
    init_session();   /* no feature callbacks */
    poll_n(1);
    master_hello_ack_caps(true, 5, NULL, (const char *[]){"caps-v1"}, 1, NULL, 0);
    poll_n(1);
    master_tag_delta(1);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(0, remote_count);
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));
}

/* ---------- browse-v1 ---------- */

static void master_browse_req(const char *id, int32_t offset, int32_t max_items, const char *prefix) {
    msg_t m;
    msg_begin(&m, 4);
    mpack_write_cstr(&m.w, id);
    mpack_write_i32(&m.w, offset);
    mpack_write_i32(&m.w, max_items);
    if (prefix) mpack_write_cstr(&m.w, prefix); else mpack_write_nil(&m.w);
    msg_send(&m, LL_MSG_BROWSE_REQ, 0);
}

typedef struct { size_t tags; bool has_more; int32_t next; char error[40]; char id[24]; char first_name[24]; uint8_t first_id0; } browse_info_t;

/* Decodes the idx-th BrowseResp and checks every TagInventory has the 13 keys of PROTOCOL.md 7.7. */
static browse_info_t parse_browse(int idx) {
    sent_t f = nth(LL_MSG_BROWSE_RESP, idx);
    static mpack_node_data_t pool[600];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)f.payload, f.len, pool, 600);
    mpack_tree_parse(&tree);
    mpack_node_t root = mpack_tree_root(&tree);
    TEST_ASSERT_EQUAL_size_t(5, mpack_node_array_length(root));
    browse_info_t b = {0};
    mpack_node_copy_cstr(mpack_node_array_at(root, 0), b.id, sizeof b.id);
    mpack_node_t tags = mpack_node_array_at(root, 1);
    b.tags = mpack_node_array_length(tags);
    b.has_more = mpack_node_bool(mpack_node_array_at(root, 2));
    b.next = mpack_node_i32(mpack_node_array_at(root, 3));
    if (!mpack_node_is_nil(mpack_node_array_at(root, 4))) mpack_node_copy_cstr(mpack_node_array_at(root, 4), b.error, sizeof b.error);
    for (size_t i = 0; i < b.tags; i++) {
        mpack_node_t t = mpack_node_array_at(tags, i);
        TEST_ASSERT_EQUAL_size_t(13, mpack_node_array_length(t));
        if (i == 0) mpack_node_copy_cstr(mpack_node_array_at(t, 1), b.first_name, sizeof b.first_name);
    }
    TEST_ASSERT_EQUAL(mpack_ok, mpack_tree_destroy(&tree));
    return b;
}

void test_browse_returns_tag_inventory_layout(void) {
    static const char *caps[] = {"browse-v1"};
    establish_features(LL_FEAT_BROWSE, caps, 1);
    long_desc = false;
    table_size = 5;
    master_browse_req("req-1", 0, 0, NULL);
    poll_n(1);
    sent_t f = nth(LL_MSG_BROWSE_RESP, 0);
    mpack_node_data_t pool[200];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)f.payload, f.len, pool, 200);
    mpack_tree_parse(&tree);
    mpack_node_t root = mpack_tree_root(&tree);
    mpack_node_t tags = mpack_node_array_at(root, 1);
    TEST_ASSERT_EQUAL_size_t(5, mpack_node_array_length(tags));
    TEST_ASSERT_FALSE(mpack_node_bool(mpack_node_array_at(root, 2)));
    mpack_node_t t = mpack_node_array_at(tags, 3);   /* the writable tag */
    TEST_ASSERT_TRUE(mpack_str_is(mpack_node_array_at(t, 0), "00000004-0000-0000-0000-000000000000"));
    TEST_ASSERT_TRUE(mpack_str_is(mpack_node_array_at(t, 1), "tag03"));
    TEST_ASSERT_TRUE(mpack_str_is(mpack_node_array_at(t, 3), "C"));
    TEST_ASSERT_TRUE(mpack_str_is(mpack_node_array_at(t, 4), "3.5"));
    TEST_ASSERT_EQUAL_UINT8(1, mpack_node_u8(mpack_node_array_at(t, 5)));
    TEST_ASSERT_TRUE(mpack_str_is(mpack_node_array_at(t, 6), "Float64"));
    TEST_ASSERT_TRUE(mpack_str_is(mpack_node_array_at(t, 8), "Site/A/Tag03"));
    TEST_ASSERT_TRUE(mpack_node_double(mpack_node_array_at(t, 9)) == 0.0);
    TEST_ASSERT_TRUE(mpack_node_double(mpack_node_array_at(t, 10)) == 100.0);
    TEST_ASSERT_TRUE(mpack_node_bool(mpack_node_array_at(t, 11)));
    TEST_ASSERT_TRUE(mpack_node_is_nil(mpack_node_array_at(t, 12)));
    mpack_node_t t4 = mpack_node_array_at(tags, 4);
    TEST_ASSERT_FALSE(mpack_node_bool(mpack_node_array_at(t4, 11)));
    TEST_ASSERT_TRUE(mpack_node_double(mpack_node_array_at(t4, 12)) == 0.25);
    TEST_ASSERT_EQUAL(mpack_ok, mpack_tree_destroy(&tree));
}

void test_browse_pages_by_max_items(void) {
    static const char *caps[] = {"browse-v1"};
    establish_features(LL_FEAT_BROWSE, caps, 1);
    table_size = 7;
    master_browse_req("p", 0, 3, NULL);
    master_browse_req("p", 3, 3, NULL);
    master_browse_req("p", 6, 3, NULL);
    poll_n(1);
    browse_info_t a = parse_browse(0), b = parse_browse(1), c = parse_browse(2);
    TEST_ASSERT_EQUAL_size_t(3, a.tags);
    TEST_ASSERT_TRUE(a.has_more);
    TEST_ASSERT_EQUAL_INT32(3, a.next);
    TEST_ASSERT_EQUAL_STRING("tag03", b.first_name);
    TEST_ASSERT_EQUAL_INT32(6, b.next);
    TEST_ASSERT_EQUAL_size_t(1, c.tags);
    TEST_ASSERT_FALSE(c.has_more);
    TEST_ASSERT_EQUAL_STRING("p", c.id);
}

void test_browse_pages_by_transmit_buffer(void) {
    static const char *caps[] = {"browse-v1"};
    establish_features(LL_FEAT_BROWSE, caps, 1);
    table_size = TABLE;
    int32_t offset = 0;
    size_t total = 0;
    int pages = 0;
    for (;;) {
        forget_sent();
        master_browse_req("big", offset, 0, NULL);
        poll_n(1);
        browse_info_t b = parse_browse(0);
        sent_t f = nth(LL_MSG_BROWSE_RESP, 0);
        TEST_ASSERT_TRUE_MESSAGE(f.len <= 1024, "response within the node's transmit buffer");
        TEST_ASSERT_TRUE(b.tags >= 1);
        total += b.tags;
        pages++;
        TEST_ASSERT_EQUAL_INT32(offset + (int32_t)b.tags, b.next);
        if (!b.has_more) break;
        offset = b.next;
        TEST_ASSERT_TRUE(pages < 40);
    }
    TEST_ASSERT_EQUAL_size_t(TABLE, total);
    TEST_ASSERT_TRUE_MESSAGE(pages > 3, "the long descriptions must force several pages");
}

void test_browse_filters_by_path_prefix(void) {
    static const char *caps[] = {"browse-v1"};
    establish_features(LL_FEAT_BROWSE, caps, 1);
    table_size = TABLE;
    master_browse_req("pre", 0, 100, "Site/B/");
    poll_n(1);
    browse_info_t b = parse_browse(0);
    TEST_ASSERT_TRUE(b.tags >= 1);
    TEST_ASSERT_EQUAL_STRING("tag10", b.first_name);
    /* offset counts matching tags only */
    forget_sent();
    master_browse_req("pre", 1, 100, "Site/B/");
    poll_n(1);
    TEST_ASSERT_EQUAL_STRING("tag11", parse_browse(0).first_name);
}

void test_browse_offset_past_end_returns_empty(void) {
    static const char *caps[] = {"browse-v1"};
    establish_features(LL_FEAT_BROWSE, caps, 1);
    table_size = 4;
    master_browse_req("end", 99, 0, NULL);
    poll_n(1);
    browse_info_t b = parse_browse(0);
    TEST_ASSERT_EQUAL_size_t(0, b.tags);
    TEST_ASSERT_FALSE(b.has_more);
    TEST_ASSERT_EQUAL_STRING("", b.error);
}

void test_browse_with_empty_table(void) {
    static const char *caps[] = {"browse-v1"};
    establish_features(LL_FEAT_BROWSE, caps, 1);
    table_size = 0;
    master_browse_req("none", 0, 0, NULL);
    poll_n(1);
    TEST_ASSERT_EQUAL_size_t(0, parse_browse(0).tags);
}

void test_browse_negative_offset_is_an_error_response(void) {
    static const char *caps[] = {"browse-v1"};
    establish_features(LL_FEAT_BROWSE, caps, 1);
    master_browse_req("neg", -5, 0, NULL);
    poll_n(1);
    TEST_ASSERT_EQUAL_STRING("bad-offset", parse_browse(0).error);
}

void test_browse_request_ignored_when_not_negotiated(void) {
    establish_features(LL_FEAT_BROWSE, NULL, 0);
    forget_sent();
    master_browse_req("x", 0, 0, NULL);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(0, count_type(LL_MSG_BROWSE_RESP));
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));
}

void test_browse_response_for_a_compressed_request(void) {
    static const char *caps[] = {"browse-v1", "lz4-block"};
    establish_features(LL_FEAT_BROWSE | LL_FEAT_LZ4, caps, 2);
    table_size = 2;
    msg_t m;
    msg_begin(&m, 4);
    mpack_write_cstr(&m.w, "zip");
    mpack_write_i32(&m.w, 0);
    mpack_write_i32(&m.w, 0);
    mpack_write_nil(&m.w);
    mpack_finish_array(&m.w);
    size_t raw_len = mpack_writer_buffer_used(&m.w);
    mpack_writer_destroy(&m.w);
    uint8_t packed[128];
    size_t n = portable_container(m.buf, raw_len, packed);
    inject_frame(LL_MSG_BROWSE_REQ, LL_FLAG_COMPRESSED, packed, n);
    poll_n(1);
    TEST_ASSERT_EQUAL_size_t(2, parse_browse(0).tags);
}

/* ---------- events-v1 ---------- */

static ll_event_t make_event(uint8_t id0, const char *text) {
    ll_event_t e;
    memset(&e, 0, sizeof e);
    e.event_id[0] = id0;
    e.severity = 500;
    snprintf(e.message, sizeof e.message, "%s", text);
    e.ts_ms = unix_now;
    snprintf(e.category, sizeof e.category, "alarm");
    e.requires_ack = true;
    e.active = true;
    return e;
}

typedef struct { size_t fields, items, events; } delta_shape_t;

static delta_shape_t delta_shape(sent_t f, mpack_node_t *event0_out, mpack_tree_t *tree, mpack_node_data_t *pool, size_t pool_n) {
    mpack_tree_init_pool(tree, (const char *)f.payload, f.len, pool, pool_n);
    mpack_tree_parse(tree);
    mpack_node_t root = mpack_tree_root(tree);
    delta_shape_t d = {mpack_node_array_length(root), mpack_node_array_length(mpack_node_array_at(root, 0)), 0};
    if (d.fields >= 5 && !mpack_node_is_nil(mpack_node_array_at(root, 4))) {
        d.events = mpack_node_array_length(mpack_node_array_at(root, 4));
        if (event0_out && d.events) *event0_out = mpack_node_array_at(mpack_node_array_at(root, 4), 0);
    }
    return d;
}

void test_event_travels_in_tag_delta_key_4(void) {
    static const char *caps[] = {"events-v1"};
    establish_features(LL_FEAT_EVENTS, caps, 1);
    ll_event_t e = make_event(7, "Door open");
    e.has_source = true;
    e.source_tag[0] = 0x33;
    TEST_ASSERT_TRUE(ll_session_publish_event(&session, &e));
    poll_n(1);
    mpack_tree_t tree;
    static mpack_node_data_t pool[128];
    mpack_node_t ev;
    delta_shape_t d = delta_shape(nth(LL_MSG_TAG_DELTA, 0), &ev, &tree, pool, 128);
    TEST_ASSERT_EQUAL_size_t(5, d.fields);
    TEST_ASSERT_EQUAL_size_t(0, d.items);
    TEST_ASSERT_EQUAL_size_t(1, d.events);
    TEST_ASSERT_EQUAL_size_t(8, mpack_node_array_length(ev));
    TEST_ASSERT_EQUAL_UINT8(7, (uint8_t)mpack_node_bin_data(mpack_node_array_at(ev, 0))[0]);
    TEST_ASSERT_EQUAL_UINT8(0x33, (uint8_t)mpack_node_bin_data(mpack_node_array_at(ev, 1))[0]);
    TEST_ASSERT_EQUAL_UINT16(500, mpack_node_u16(mpack_node_array_at(ev, 2)));
    TEST_ASSERT_TRUE(mpack_str_is(mpack_node_array_at(ev, 3), "Door open"));
    TEST_ASSERT_TRUE(mpack_node_i64(mpack_node_array_at(ev, 4)) == unix_now);
    TEST_ASSERT_TRUE(mpack_str_is(mpack_node_array_at(ev, 5), "alarm"));
    TEST_ASSERT_TRUE(mpack_node_bool(mpack_node_array_at(ev, 6)));
    TEST_ASSERT_TRUE(mpack_node_bool(mpack_node_array_at(ev, 7)));
    TEST_ASSERT_EQUAL(mpack_ok, mpack_tree_destroy(&tree));
    /* it is a normal batch: acknowledged by NodeSequence, then gone */
    master_delta_ack(S(1), true, S(1) + 1, false, 0);
    poll_n(1);
    TEST_ASSERT_EQUAL_UINT16(0, session.outbox.count);
}

void test_events_kept_queued_without_events_v1_and_never_batched(void) {
    establish_features(LL_FEAT_EVENTS, NULL, 0);   /* offered, master did not return events-v1 */
    ll_event_t e = make_event(1, "kept");
    TEST_ASSERT_TRUE(ll_session_publish_event(&session, &e));
    forget_sent();
    poll_n(2);
    TEST_ASSERT_EQUAL_INT(0, count_type(LL_MSG_TAG_DELTA));
    TEST_ASSERT_EQUAL_UINT8(1, session.event_count);
    /* values still flow, without the events key */
    ll_tag_value_t t = item(3.0);
    ll_session_publish(&session, &t, 1);
    poll_n(1);
    mpack_tree_t tree;
    static mpack_node_data_t pool[128];
    delta_shape_t d = delta_shape(nth(LL_MSG_TAG_DELTA, 0), NULL, &tree, pool, 128);
    TEST_ASSERT_EQUAL_size_t(4, d.fields);
    TEST_ASSERT_EQUAL_size_t(1, d.items);
    mpack_tree_destroy(&tree);
}

void test_queued_events_are_sent_after_reconnect_to_a_master_with_events_v1(void) {
    establish_features(LL_FEAT_EVENTS, NULL, 0);
    ll_event_t e = make_event(2, "waits");
    ll_session_publish_event(&session, &e);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(0, count_type(LL_MSG_TAG_DELTA));
    net.remote_closed = true;
    poll_n(1);
    mono += 120000;
    net.remote_closed = false;
    poll_n(2);   /* leave backoff, reconnect + Hello */
    master_hello_ack_caps(true, 5, NULL, (const char *[]){"caps-v1", "events-v1"}, 2, NULL, 0);
    forget_sent();
    poll_n(2);
    mpack_tree_t tree;
    static mpack_node_data_t pool[128];
    delta_shape_t d = delta_shape(nth(LL_MSG_TAG_DELTA, 0), NULL, &tree, pool, 128);
    TEST_ASSERT_EQUAL_size_t(1, d.events);
    mpack_tree_destroy(&tree);
}

void test_events_are_grouped_into_batches(void) {
    static const char *caps[] = {"events-v1"};
    establish_features(LL_FEAT_EVENTS, caps, 1);
    for (int i = 0; i < 3; i++) { ll_event_t e = make_event((uint8_t)(10 + i), "e"); ll_session_publish_event(&session, &e); }
    poll_n(1);
    TEST_ASSERT_EQUAL_UINT16(2, session.outbox.count);   /* 2 + 1 events */
    mpack_tree_t tree;
    static mpack_node_data_t pool[128];
    delta_shape_t d = delta_shape(nth(LL_MSG_TAG_DELTA, 0), NULL, &tree, pool, 128);
    TEST_ASSERT_EQUAL_size_t(LL_MAX_BATCH_EVENTS, d.events);
    mpack_tree_destroy(&tree);
}

void test_event_queue_drops_oldest_when_full(void) {
    establish_features(LL_FEAT_EVENTS, NULL, 0);
    for (int i = 0; i < LL_EVENT_QUEUE + 3; i++) { ll_event_t e = make_event((uint8_t)i, "e"); ll_session_publish_event(&session, &e); }
    TEST_ASSERT_EQUAL_UINT8(LL_EVENT_QUEUE, session.event_count);
    TEST_ASSERT_EQUAL_UINT32(3, session.events_dropped);
    TEST_ASSERT_EQUAL_UINT8(3, session.events[0].event_id[0]);
}

void test_invalid_events_are_refused(void) {
    establish_features(LL_FEAT_EVENTS, NULL, 0);
    ll_event_t e = make_event(1, "x");
    e.severity = 0;
    TEST_ASSERT_FALSE(ll_session_publish_event(&session, &e));
    e.severity = 1001;
    TEST_ASSERT_FALSE(ll_session_publish_event(&session, &e));
    CFG.features = 0;
    init_session();
    e.severity = 10;
    TEST_ASSERT_FALSE(ll_session_publish_event(&session, &e));
}

void test_resync_baseline_carries_the_events_of_the_batches_it_replaces(void) {
    static const char *caps[] = {"events-v1"};
    establish_features(LL_FEAT_EVENTS, caps, 1);
    for (int i = 0; i < 3; i++) { ll_event_t e = make_event((uint8_t)(20 + i), "e"); ll_session_publish_event(&session, &e); }
    poll_n(1);   /* batch S(1) with 2 events in flight, batch S(2) with 1 event waiting */
    forget_sent();
    master_delta_ack(S(1), false, 5, false, 0);   /* the master expects an older sequence: gap */
    poll_n(1);
    mpack_tree_t tree;
    static mpack_node_data_t pool[256];
    sent_t f = nth(LL_MSG_TAG_DELTA, 0);
    delta_shape_t d = delta_shape(f, NULL, &tree, pool, 256);
    TEST_ASSERT_EQUAL_size_t(3, d.events);
    mpack_node_t root = mpack_tree_root(&tree);
    TEST_ASSERT_TRUE(mpack_node_bool(mpack_node_array_at(root, 3)));
    TEST_ASSERT_TRUE(mpack_node_i64(mpack_node_array_at(root, 2)) == S(2));
    mpack_tree_destroy(&tree);
}

void test_resync_requeues_events_that_do_not_fit(void) {
    static const char *caps[] = {"events-v1"};
    establish_features(LL_FEAT_EVENTS, caps, 1);
    int total = 2 * LL_BASELINE_EVENTS;   /* more than one baseline can carry */
    for (int i = 0; i < total; i++) { ll_event_t e = make_event((uint8_t)i, "e"); ll_session_publish_event(&session, &e); }
    poll_n(1);
    master_delta_ack(S(1), false, 5, false, 0);
    forget_sent();
    poll_n(1);
    mpack_tree_t tree;
    static mpack_node_data_t pool[256];
    delta_shape_t d = delta_shape(nth(LL_MSG_TAG_DELTA, 0), NULL, &tree, pool, 256);
    mpack_tree_destroy(&tree);
    TEST_ASSERT_EQUAL_size_t(LL_BASELINE_EVENTS, d.events);
    TEST_ASSERT_EQUAL_UINT8(total - LL_BASELINE_EVENTS, session.event_count);   /* the rest wait for later batches */
}

void test_event_ack_reaches_the_application(void) {
    static const char *caps[] = {"events-v1"};
    establish_features(LL_FEAT_EVENTS, caps, 1);
    uint8_t id[16] = {9};
    msg_t m;
    msg_begin(&m, 4);
    mpack_write_bin(&m.w, (const char *)id, 16);
    mpack_write_cstr(&m.w, "operator1");
    mpack_write_i64(&m.w, unix_now);
    mpack_write_nil(&m.w);
    msg_send(&m, LL_MSG_EVENT_ACK, 0);
    poll_n(1);
    TEST_ASSERT_EQUAL_INT(1, event_acks);
    TEST_ASSERT_EQUAL_UINT8(9, event_ack_last.event_id[0]);
    TEST_ASSERT_EQUAL_STRING("operator1", event_ack_last.acked_by);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_default_config_offers_nothing_new);
    RUN_TEST(test_all_features_offered_with_callbacks);
    RUN_TEST(test_features_without_callbacks_are_not_offered);
    RUN_TEST(test_no_crc_offered_only_when_transport_is_secure);
    RUN_TEST(test_master_token_that_was_not_offered_is_ignored);
    RUN_TEST(test_tokens_compare_case_insensitively);
    RUN_TEST(test_hello_ack_with_supported_versions_is_accepted);
    RUN_TEST(test_unsupported_version_rejection_is_logged_with_versions);
    RUN_TEST(test_unknown_frame_version_sends_error_4_and_closes);
    RUN_TEST(test_bad_magic_and_oversize_send_errors_when_established);
    RUN_TEST(test_bad_version_before_hello_ack_closes_without_sending_error);
    RUN_TEST(test_goodbye_sent_on_planned_stop);
    RUN_TEST(test_goodbye_not_sent_when_not_negotiated);
    RUN_TEST(test_stopped_session_does_not_reconnect_until_started);
    RUN_TEST(test_stop_before_established_just_closes);
    RUN_TEST(test_goodbye_reason_is_limited_to_200_characters);
    RUN_TEST(test_master_error_is_logged_and_not_answered);
    RUN_TEST(test_connection_is_dropped_when_master_closes_after_error);
    RUN_TEST(test_node_closes_if_master_keeps_connection_open_after_error);
    RUN_TEST(test_unknown_error_code_is_accepted);
    RUN_TEST(test_no_data_sent_after_master_error);
    RUN_TEST(test_lz4_block_frame_is_decompressed);
    RUN_TEST(test_pickler_container_is_decompressed_when_master_lacks_lz4_block);
    RUN_TEST(test_pickler_container_stored_uncompressed);
    RUN_TEST(test_undecodable_compressed_payload_is_ignored);
    RUN_TEST(test_compressed_frame_dropped_when_lz4_not_offered);
    RUN_TEST(test_compressed_payload_larger_than_buffer_is_ignored);
    RUN_TEST(test_no_crc_negotiated_on_tls);
    RUN_TEST(test_no_crc_ignored_without_tls);
    RUN_TEST(test_no_crc_not_applied_when_master_does_not_return_it);
    RUN_TEST(test_no_crc_resets_on_reconnect);
    RUN_TEST(test_heartbeat_carries_current_unix_ms);
    RUN_TEST(test_heartbeat_timestamp_is_zero_without_clock);
    RUN_TEST(test_master_delta_values_reach_the_application);
    RUN_TEST(test_master_delta_is_not_answered_and_does_not_touch_the_outbox);
    RUN_TEST(test_subscribe_sent_after_master_delta_is_negotiated);
    RUN_TEST(test_no_subscribe_when_master_did_not_agree);
    RUN_TEST(test_master_delta_ignored_without_callback);
    RUN_TEST(test_browse_returns_tag_inventory_layout);
    RUN_TEST(test_browse_pages_by_max_items);
    RUN_TEST(test_browse_pages_by_transmit_buffer);
    RUN_TEST(test_browse_filters_by_path_prefix);
    RUN_TEST(test_browse_offset_past_end_returns_empty);
    RUN_TEST(test_browse_with_empty_table);
    RUN_TEST(test_browse_negative_offset_is_an_error_response);
    RUN_TEST(test_browse_request_ignored_when_not_negotiated);
    RUN_TEST(test_browse_response_for_a_compressed_request);
    RUN_TEST(test_event_travels_in_tag_delta_key_4);
    RUN_TEST(test_events_kept_queued_without_events_v1_and_never_batched);
    RUN_TEST(test_queued_events_are_sent_after_reconnect_to_a_master_with_events_v1);
    RUN_TEST(test_events_are_grouped_into_batches);
    RUN_TEST(test_event_queue_drops_oldest_when_full);
    RUN_TEST(test_invalid_events_are_refused);
    RUN_TEST(test_resync_baseline_carries_the_events_of_the_batches_it_replaces);
    RUN_TEST(test_resync_requeues_events_that_do_not_fit);
    RUN_TEST(test_event_ack_reaches_the_application);
    return UNITY_END();
}
