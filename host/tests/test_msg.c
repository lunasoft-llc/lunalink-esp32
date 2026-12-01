#include <string.h>
#include "mpack.h"
#include "unity.h"
#include "lunalink/ll_guid.h"
#include "lunalink/ll_msg.h"

void setUp(void) {}
void tearDown(void) {}

static const int64_t TS = 1767225600000LL;

/* PROTOCOL.md Appendix A.5 */
void test_hello_matches_vector(void) {
    static const uint8_t expected[] = {
        0x96, 0xa6, 'n', 'o', 'd', 'e', '-', '1', 0xa6, 'L', 'i', 'n', 'e', ' ', '1',
        0xa5, '1', '.', '0', '.', '0', 0x91, 0xa9, 't', 'a', 'g', '-', 'd', 'e', 'l', 't', 'a',
        0xcf, 0x00, 0x00, 0x01, 0x9b, 0x76, 0xda, 0xa8, 0x00, 0xa6, 's', 'e', 'c', 'r', 'e', 't'};
    static const char *const caps[] = {"tag-delta"};
    ll_hello_t h = {.node_id = "node-1", .node_name = "Line 1", .version = "1.0.0", .auth_token = "secret",
                    .caps = caps, .cap_count = 1, .ts_ms = TS};
    uint8_t out[128];
    size_t n = ll_msg_hello(out, sizeof out, &h);
    TEST_ASSERT_EQUAL_size_t(sizeof expected, n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, out, sizeof expected);
}

/* PROTOCOL.md Appendix A.6 */
void test_tag_delta_matches_vector(void) {
    static const uint8_t expected[] = {
        0x94, 0x91, 0x96, 0xc4, 0x10, 0x33, 0x22, 0x11, 0x00, 0x55, 0x44, 0x77, 0x66, 0x88, 0x99, 0xaa, 0xbb,
        0xcc, 0xdd, 0xee, 0xff, 0xc4, 0x04, 0x41, 0xac, 0x00, 0x00, 0x01,
        0xcf, 0x00, 0x00, 0x01, 0x9b, 0x76, 0xda, 0xa8, 0x00, 0x05, 0xa2, 'T', '1',
        0xcf, 0x00, 0x00, 0x01, 0x9b, 0x76, 0xda, 0xa8, 0x00, 0x2a, 0xc2};
    ll_tag_value_t item = {.data_type = 5, .value = {0x41, 0xac, 0x00, 0x00}, .value_len = 4,
                           .quality = 1, .ts_ms = TS, .name = "T1"};
    TEST_ASSERT_TRUE(ll_guid_parse("00112233-4455-6677-8899-aabbccddeeff", item.tag_id));
    uint8_t out[128];
    size_t n = ll_msg_tag_delta(out, sizeof out, &item, 1, TS, 42, false);
    TEST_ASSERT_EQUAL_size_t(sizeof expected, n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, out, sizeof expected);
}

/* PROTOCOL.md Appendix A.7 */
void test_ack_matches_vector(void) {
    static const uint8_t expected[] = {0x91, 0x07};
    uint8_t out[8];
    TEST_ASSERT_EQUAL_size_t(2, ll_msg_ack(out, sizeof out, 7));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, out, 2);
}

void test_write_ack_matches_vector(void) {
    static const uint8_t expected[] = {0x95, 0x01, 0xc3, 0xc0, 0xa2, 'c', '1', 0x01};
    uint8_t out[32];
    size_t n = ll_msg_write_ack(out, sizeof out, 1, LL_WRITE_SUCCEEDED, "c1", NULL);
    TEST_ASSERT_EQUAL_size_t(sizeof expected, n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, out, sizeof expected);
}

void test_heartbeat_has_eleven_elements_and_nil_sync(void) {
    ll_heartbeat_t hb = {.ts_ms = TS, .devices = 1, .cpu = 0.5f, .free_mem = 200000};
    uint8_t out[128];
    size_t n = ll_msg_heartbeat(out, sizeof out, &hb);
    TEST_ASSERT_TRUE(n > 0);
    mpack_node_data_t pool[32];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)out, n, pool, 32);
    mpack_tree_parse(&tree);
    mpack_node_t root = mpack_tree_root(&tree);
    TEST_ASSERT_EQUAL_size_t(11, mpack_node_array_length(root));
    TEST_ASSERT_TRUE(mpack_node_is_nil(mpack_node_array_at(root, 8)));
    TEST_ASSERT_EQUAL_INT64(200000, mpack_node_i64(mpack_node_array_at(root, 3)));
    TEST_ASSERT_EQUAL(mpack_ok, mpack_tree_destroy(&tree));
}

/* Builds a HelloAck with the given number of fields; field 5 carries the capabilities. */
static size_t build_hello_ack(uint8_t *out, size_t cap, uint32_t fields, bool accepted) {
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)out, cap);
    mpack_start_array(&w, fields);
    mpack_write_cstr(&w, "n");
    mpack_write_i64(&w, 0);
    mpack_write_i64(&w, 7);
    mpack_write_bool(&w, accepted);
    if (accepted) mpack_write_nil(&w); else mpack_write_cstr(&w, "Invalid authentication token.");
    if (fields > 5) {
        mpack_start_array(&w, 2);
        mpack_write_cstr(&w, "caps-v1");
        mpack_write_cstr(&w, "no-compression");
        mpack_finish_array(&w);
    }
    mpack_finish_array(&w);
    size_t n = mpack_writer_buffer_used(&w);
    TEST_ASSERT_EQUAL(mpack_ok, mpack_writer_destroy(&w));
    return n;
}

void test_parse_hello_ack_with_caps(void) {
    uint8_t buf[128];
    size_t n = build_hello_ack(buf, sizeof buf, 6, true);
    ll_hello_ack_t ack;
    TEST_ASSERT_TRUE(ll_msg_parse_hello_ack(buf, n, &ack));
    TEST_ASSERT_TRUE(ack.accepted);
    TEST_ASSERT_TRUE(ack.caps_v1);
    TEST_ASSERT_EQUAL_INT32(7, ack.heartbeat_s);
}

void test_parse_legacy_hello_ack(void) {
    uint8_t buf[128];
    size_t n = build_hello_ack(buf, sizeof buf, 5, true);
    ll_hello_ack_t ack;
    TEST_ASSERT_TRUE(ll_msg_parse_hello_ack(buf, n, &ack));
    TEST_ASSERT_TRUE(ack.accepted);
    TEST_ASSERT_FALSE(ack.caps_v1);
}

void test_parse_rejected_hello_ack_keeps_reason(void) {
    uint8_t buf[128];
    size_t n = build_hello_ack(buf, sizeof buf, 5, false);
    ll_hello_ack_t ack;
    TEST_ASSERT_TRUE(ll_msg_parse_hello_ack(buf, n, &ack));
    TEST_ASSERT_FALSE(ack.accepted);
    TEST_ASSERT_EQUAL_STRING("Invalid authentication token.", ack.reject_reason);
}

void test_parse_hello_ack_defaults_heartbeat_when_missing(void) {
    static const uint8_t two_fields[] = {0x92, 0xa1, 'n', 0x00};
    ll_hello_ack_t ack;
    TEST_ASSERT_TRUE(ll_msg_parse_hello_ack(two_fields, sizeof two_fields, &ack));
    TEST_ASSERT_EQUAL_INT32(5, ack.heartbeat_s);
    TEST_ASSERT_FALSE(ack.accepted);
}

void test_parse_ignores_extra_trailing_elements(void) {
    /* [NodeSequence 42, Accepted true, Expected 43, Duplicate false, Error nil, "extra"] */
    static const uint8_t buf[] = {0x96, 0x2a, 0xc3, 0x2b, 0xc2, 0xc0, 0xa5, 'e', 'x', 't', 'r', 'a'};
    ll_delta_ack_t ack;
    TEST_ASSERT_TRUE(ll_msg_parse_delta_ack(buf, sizeof buf, &ack));
    TEST_ASSERT_EQUAL_INT64(42, ack.seq);
    TEST_ASSERT_TRUE(ack.accepted);
    TEST_ASSERT_EQUAL_INT64(43, ack.expected);
    TEST_ASSERT_FALSE(ack.duplicate);
}

void test_parse_accepts_wide_integer_encodings(void) {
    /* NodeSequence 42 encoded as int64 (d3), Expected 43 as uint32 (ce) */
    static const uint8_t buf[] = {0x94, 0xd3, 0, 0, 0, 0, 0, 0, 0, 0x2a, 0xc3, 0xce, 0, 0, 0, 0x2b, 0xc3};
    ll_delta_ack_t ack;
    TEST_ASSERT_TRUE(ll_msg_parse_delta_ack(buf, sizeof buf, &ack));
    TEST_ASSERT_EQUAL_INT64(42, ack.seq);
    TEST_ASSERT_EQUAL_INT64(43, ack.expected);
    TEST_ASSERT_TRUE(ack.duplicate);
}

void test_parse_rejects_map(void) {
    static const uint8_t map[] = {0x81, 0xa1, 'a', 0x07};
    uint32_t seq = 0;
    TEST_ASSERT_FALSE(ll_msg_parse_ack(map, sizeof map, &seq));
}

void test_parse_rejects_truncated_input(void) {
    static const uint8_t truncated[] = {0x94, 0x2a, 0xc3};
    ll_delta_ack_t ack;
    TEST_ASSERT_FALSE(ll_msg_parse_delta_ack(truncated, sizeof truncated, &ack));
}

void test_parse_ack(void) {
    static const uint8_t buf[] = {0x91, 0x07};
    uint32_t seq = 0;
    TEST_ASSERT_TRUE(ll_msg_parse_ack(buf, sizeof buf, &seq));
    TEST_ASSERT_EQUAL_UINT32(7, seq);
}

static size_t build_write_cmd(uint8_t *out, size_t cap, bool query_only, size_t value_len, const char *command_id) {
    uint8_t value[16] = {0x40, 0x3e, 0, 0, 0, 0, 0, 0}; /* 30.0 */
    uint8_t tag[16] = {0};
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)out, cap);
    mpack_start_array(&w, 8);
    mpack_write_u32(&w, 9);
    mpack_write_bin(&w, (const char *)tag, 16);
    mpack_write_bin(&w, (const char *)value, (uint32_t)value_len);
    mpack_write_u8(&w, 6);
    mpack_write_cstr(&w, "demo.setpoint");
    mpack_write_cstr(&w, command_id);
    mpack_write_i64(&w, TS + 30000);
    mpack_write_bool(&w, query_only);
    mpack_finish_array(&w);
    size_t n = mpack_writer_buffer_used(&w);
    TEST_ASSERT_EQUAL(mpack_ok, mpack_writer_destroy(&w));
    return n;
}

void test_parse_write_cmd(void) {
    uint8_t buf[128];
    size_t n = build_write_cmd(buf, sizeof buf, false, 8, "3f2a9c1e");
    ll_write_cmd_t cmd;
    TEST_ASSERT_TRUE(ll_msg_parse_write_cmd(buf, n, &cmd));
    TEST_ASSERT_EQUAL_UINT32(9, cmd.seq_ref);
    TEST_ASSERT_EQUAL_UINT8(6, cmd.data_type);
    TEST_ASSERT_EQUAL_UINT8(8, cmd.value_len);
    TEST_ASSERT_EQUAL_HEX8(0x40, cmd.value[0]);
    TEST_ASSERT_EQUAL_STRING("3f2a9c1e", cmd.command_id);
    TEST_ASSERT_EQUAL_INT64(TS + 30000, cmd.expires_ms);
    TEST_ASSERT_FALSE(cmd.query_only);
}

void test_parse_write_cmd_query_only(void) {
    uint8_t buf[128];
    size_t n = build_write_cmd(buf, sizeof buf, true, 0, "abc");
    ll_write_cmd_t cmd;
    TEST_ASSERT_TRUE(ll_msg_parse_write_cmd(buf, n, &cmd));
    TEST_ASSERT_TRUE(cmd.query_only);
    TEST_ASSERT_EQUAL_UINT8(0, cmd.value_len);
    TEST_ASSERT_EQUAL_STRING("abc", cmd.command_id);
}

void test_parse_write_cmd_rejects_oversized_fields(void) {
    uint8_t buf[160];
    ll_write_cmd_t cmd;
    size_t n = build_write_cmd(buf, sizeof buf, false, 9, "abc");
    TEST_ASSERT_FALSE(ll_msg_parse_write_cmd(buf, n, &cmd));
    n = build_write_cmd(buf, sizeof buf, false, 8, "0123456789012345678901234567890123456789");
    TEST_ASSERT_FALSE(ll_msg_parse_write_cmd(buf, n, &cmd));
}

void test_encoders_return_0_when_cap_too_small(void) {
    static const char *const caps[] = {"tag-delta"};
    ll_hello_t h = {.node_id = "node-1", .node_name = "Line 1", .version = "1.0.0", .caps = caps, .cap_count = 1};
    ll_tag_value_t item = {.value_len = 8, .name = "T1"};
    ll_heartbeat_t hb = {0};
    uint8_t out[4];
    TEST_ASSERT_EQUAL_size_t(0, ll_msg_hello(out, sizeof out, &h));
    TEST_ASSERT_EQUAL_size_t(0, ll_msg_tag_delta(out, sizeof out, &item, 1, TS, 1, false));
    TEST_ASSERT_EQUAL_size_t(0, ll_msg_heartbeat(out, sizeof out, &hb));
    TEST_ASSERT_EQUAL_size_t(0, ll_msg_write_ack(out, sizeof out, 1, LL_WRITE_FAILED, "abc", "Failed"));
    TEST_ASSERT_EQUAL_size_t(0, ll_msg_ack(out, 1, 7));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_hello_matches_vector);
    RUN_TEST(test_tag_delta_matches_vector);
    RUN_TEST(test_ack_matches_vector);
    RUN_TEST(test_write_ack_matches_vector);
    RUN_TEST(test_heartbeat_has_eleven_elements_and_nil_sync);
    RUN_TEST(test_parse_hello_ack_with_caps);
    RUN_TEST(test_parse_legacy_hello_ack);
    RUN_TEST(test_parse_rejected_hello_ack_keeps_reason);
    RUN_TEST(test_parse_hello_ack_defaults_heartbeat_when_missing);
    RUN_TEST(test_parse_ignores_extra_trailing_elements);
    RUN_TEST(test_parse_accepts_wide_integer_encodings);
    RUN_TEST(test_parse_rejects_map);
    RUN_TEST(test_parse_rejects_truncated_input);
    RUN_TEST(test_parse_ack);
    RUN_TEST(test_parse_write_cmd);
    RUN_TEST(test_parse_write_cmd_query_only);
    RUN_TEST(test_parse_write_cmd_rejects_oversized_fields);
    RUN_TEST(test_encoders_return_0_when_cap_too_small);
    return UNITY_END();
}
