/* Revision 2.0 building blocks: CRC-32, GUID text, frame Version, LZ4 containers and the new message codecs. */
#include <string.h>
#include "mpack.h"
#include "unity.h"
#include "lz4.h"
#include "lunalink/ll_compress.h"
#include "lunalink/ll_crc32.h"
#include "lunalink/ll_frame.h"
#include "lunalink/ll_guid.h"
#include "lunalink/ll_msg.h"
#include "lunalink/ll_value.h"

void setUp(void) {}
void tearDown(void) {}

/* ---------- crc32, guid ---------- */

void test_crc32_check_value(void) {
    TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, ll_crc32((const uint8_t *)"123456789", 9));
    TEST_ASSERT_EQUAL_HEX32(0u, ll_crc32((const uint8_t *)"", 0));
}

void test_guid_format_matches_spec_example(void) {
    const uint8_t wire[16] = {0x33, 0x22, 0x11, 0x00, 0x55, 0x44, 0x77, 0x66, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    char text[37];
    ll_guid_format(wire, text);
    TEST_ASSERT_EQUAL_STRING("00112233-4455-6677-8899-aabbccddeeff", text);
    uint8_t back[16];
    TEST_ASSERT_TRUE(ll_guid_parse(text, back));
    TEST_ASSERT_EQUAL_MEMORY(wire, back, 16);
}

/* ---------- frame version and CRC ---------- */

void test_header_decode_checks_version(void) {
    uint8_t frame[LL_FRAME_OVERHEAD];
    size_t n = ll_frame_encode(LL_MSG_PING, 0, 1, NULL, 0, frame, sizeof frame);
    ll_header_t h;
    TEST_ASSERT_EQUAL(LL_HDR_OK, ll_header_decode(frame, 1024, &h));
    frame[4] = 2;
    TEST_ASSERT_EQUAL(LL_HDR_BAD_VERSION, ll_header_decode(frame, 1024, &h));
    frame[4] = 0;
    TEST_ASSERT_EQUAL(LL_HDR_BAD_VERSION, ll_header_decode(frame, 1024, &h));
    frame[0] = 0;   /* magic is checked first */
    TEST_ASSERT_EQUAL(LL_HDR_BAD_MAGIC, ll_header_decode(frame, 1024, &h));
    TEST_ASSERT_EQUAL_size_t(LL_FRAME_OVERHEAD, n);
}

void test_clear_crc_zeroes_the_field(void) {
    uint8_t frame[LL_FRAME_OVERHEAD + 3];
    size_t n = ll_frame_encode(LL_MSG_PING, 0, 1, (const uint8_t *)"abc", 3, frame, sizeof frame);
    TEST_ASSERT_TRUE(ll_frame_crc_ok(frame, n));
    ll_frame_clear_crc(frame, n);
    TEST_ASSERT_EQUAL_UINT8(0, frame[n - 1]);
    TEST_ASSERT_EQUAL_UINT8(0, frame[n - 2]);
    TEST_ASSERT_FALSE(ll_frame_crc_ok(frame, n));
}

/* ---------- decompression ---------- */

static size_t uleb(size_t v, uint8_t *out) {
    size_t n = 0;
    do { out[n++] = (uint8_t)((v & 0x7F) | (v > 0x7F ? 0x80 : 0)); v >>= 7; } while (v);
    return n;
}

void test_portable_container_roundtrip_with_multibyte_length(void) {
    static uint8_t raw[300], box[400], out[400];
    for (size_t i = 0; i < sizeof raw; i++) raw[i] = (uint8_t)(i % 7);
    size_t h = uleb(sizeof raw, box);
    TEST_ASSERT_EQUAL_size_t(2, h);
    int c = LZ4_compress_default((const char *)raw, (char *)box + h, sizeof raw, (int)(sizeof box - h));
    TEST_ASSERT_TRUE(c > 0);
    int n = ll_payload_decompress(box, h + (size_t)c, true, out, sizeof out);
    TEST_ASSERT_EQUAL_INT(300, n);
    TEST_ASSERT_EQUAL_MEMORY(raw, out, 300);
}

void test_pickler_container_spec_vector_300_zero_bytes(void) {
    /* PROTOCOL.md A.8: diff width 2, Diff = 0x0120 = 288, an LZ4 block of 12 bytes. */
    static uint8_t zeros[300], block[64], box[80], out[400];
    memset(zeros, 0, sizeof zeros);
    int c = LZ4_compress_default((const char *)zeros, (char *)block, sizeof zeros, sizeof block);
    TEST_ASSERT_EQUAL_INT(12, c);
    box[0] = 0x80;
    box[1] = 0x20;
    box[2] = 0x01;
    memcpy(box + 3, block, (size_t)c);
    TEST_ASSERT_EQUAL_INT(300, ll_payload_decompress(box, 3 + (size_t)c, false, out, sizeof out));
    TEST_ASSERT_EQUAL_UINT8(0, out[299]);
}

void test_pickler_four_byte_diff_width(void) {
    static uint8_t zeros[2000], block[64], box[80], out[2100];
    memset(zeros, 0, sizeof zeros);
    int c = LZ4_compress_default((const char *)zeros, (char *)block, sizeof zeros, sizeof block);
    TEST_ASSERT_TRUE(c > 0);
    uint32_t diff = (uint32_t)(sizeof zeros - (size_t)c);
    box[0] = 0xC0;
    box[1] = (uint8_t)diff; box[2] = (uint8_t)(diff >> 8); box[3] = (uint8_t)(diff >> 16); box[4] = (uint8_t)(diff >> 24);
    memcpy(box + 5, block, (size_t)c);
    TEST_ASSERT_EQUAL_INT(2000, ll_payload_decompress(box, 5 + (size_t)c, false, out, sizeof out));
}

void test_decompress_rejects_malformed_input(void) {
    static uint8_t raw[100], box[200], out[200];
    memset(raw, 5, sizeof raw);
    size_t h = uleb(sizeof raw, box);
    int c = LZ4_compress_default((const char *)raw, (char *)box + h, sizeof raw, (int)(sizeof box - h));
    size_t len = h + (size_t)c;
    TEST_ASSERT_EQUAL_INT(100, ll_payload_decompress(box, len, true, out, sizeof out));
    TEST_ASSERT_EQUAL_INT(-1, ll_payload_decompress(box, len, true, out, 99));          /* does not fit */
    TEST_ASSERT_EQUAL_INT(-1, ll_payload_decompress(box, len - 1, true, out, sizeof out)); /* truncated block */
    TEST_ASSERT_EQUAL_INT(-1, ll_payload_decompress(box, 0, true, out, sizeof out));
    TEST_ASSERT_EQUAL_INT(-1, ll_payload_decompress(box, 1, true, out, sizeof out));
    uint8_t zero_len[] = {0x00, 0x00};
    TEST_ASSERT_EQUAL_INT(-1, ll_payload_decompress(zero_len, 2, true, out, sizeof out));
    uint8_t too_big[] = {0x81, 0x80, 0x80, 0x02, 0x00};   /* 4 194 305 */
    TEST_ASSERT_EQUAL_INT(-1, ll_payload_decompress(too_big, 5, true, out, sizeof out));
    uint8_t endless[] = {0x80, 0x80, 0x80, 0x80, 0x80, 0x01};
    TEST_ASSERT_EQUAL_INT(-1, ll_payload_decompress(endless, 6, true, out, sizeof out));
    uint8_t unterminated[] = {0xFF, 0xFF};
    TEST_ASSERT_EQUAL_INT(-1, ll_payload_decompress(unterminated, 2, true, out, sizeof out));
    box[0] = 99;                                                                         /* announces fewer bytes */
    TEST_ASSERT_EQUAL_INT(-1, ll_payload_decompress(box, len, true, out, sizeof out));
    uint8_t bad_version[] = {0x01, 0x00};
    TEST_ASSERT_EQUAL_INT(-1, ll_payload_decompress(bad_version, 2, false, out, sizeof out));
    uint8_t short_diff[] = {0x80, 0x01};   /* two byte Diff announced, one present */
    TEST_ASSERT_EQUAL_INT(-1, ll_payload_decompress(short_diff, 2, false, out, sizeof out));
}

/* ---------- HelloAck ---------- */

typedef struct { mpack_writer_t w; uint8_t buf[512]; } wbuf_t;

void test_hello_ack_maps_every_capability_token(void) {
    wbuf_t m;
    mpack_writer_init(&m.w, (char *)m.buf, sizeof m.buf);
    mpack_start_array(&m.w, 7);
    mpack_write_cstr(&m.w, "node");
    mpack_write_i64(&m.w, 1);
    mpack_write_i32(&m.w, 9);
    mpack_write_bool(&m.w, true);
    mpack_write_nil(&m.w);
    static const char *caps[] = {"caps-v1", "GOODBYE", "lz4-block", "no-crc", "master-delta", "browse-v1", "events-v1",
                                 "window=16", "arrays-v1", "x-vendor-thing", "max-payload=1024"};
    mpack_start_array(&m.w, 11);
    for (int i = 0; i < 11; i++) mpack_write_cstr(&m.w, caps[i]);
    mpack_finish_array(&m.w);
    mpack_start_array(&m.w, 2);
    mpack_write_u8(&m.w, 1);
    mpack_write_u16(&m.w, 2);
    mpack_finish_array(&m.w);
    mpack_finish_array(&m.w);
    size_t n = mpack_writer_buffer_used(&m.w);
    TEST_ASSERT_EQUAL(mpack_ok, mpack_writer_destroy(&m.w));
    ll_hello_ack_t a;
    TEST_ASSERT_TRUE(ll_msg_parse_hello_ack(m.buf, n, &a));
    TEST_ASSERT_TRUE(a.accepted && a.caps_v1);
    TEST_ASSERT_EQUAL_INT32(9, a.heartbeat_s);
    TEST_ASSERT_EQUAL_HEX32(LL_FEAT_ALL, a.features);
    TEST_ASSERT_EQUAL_UINT8(2, a.supported_version_count);
    TEST_ASSERT_EQUAL_UINT8(2, a.supported_versions[1]);
}

void test_hello_ack_without_key_6_or_caps_has_defaults(void) {
    uint8_t p[] = {0x95, 0xa1, 'n', 0x01, 0x05, 0xc3, 0xc0};
    ll_hello_ack_t a;
    TEST_ASSERT_TRUE(ll_msg_parse_hello_ack(p, sizeof p, &a));
    TEST_ASSERT_FALSE(a.caps_v1);
    TEST_ASSERT_EQUAL_HEX32(0, a.features);
    TEST_ASSERT_EQUAL_UINT8(0, a.supported_version_count);
}

void test_hello_ack_with_many_versions_keeps_the_first_eight(void) {
    wbuf_t m;
    mpack_writer_init(&m.w, (char *)m.buf, sizeof m.buf);
    mpack_start_array(&m.w, 7);
    mpack_write_cstr(&m.w, "n");
    mpack_write_i64(&m.w, 1);
    mpack_write_i32(&m.w, 5);
    mpack_write_bool(&m.w, false);
    mpack_write_cstr(&m.w, "unsupported-version");
    mpack_start_array(&m.w, 0);
    mpack_finish_array(&m.w);
    mpack_start_array(&m.w, 12);
    for (int i = 0; i < 12; i++) mpack_write_u8(&m.w, (uint8_t)(i + 1));
    mpack_finish_array(&m.w);
    mpack_finish_array(&m.w);
    size_t n = mpack_writer_buffer_used(&m.w);
    mpack_writer_destroy(&m.w);
    ll_hello_ack_t a;
    TEST_ASSERT_TRUE(ll_msg_parse_hello_ack(m.buf, n, &a));
    TEST_ASSERT_FALSE(a.accepted);
    TEST_ASSERT_EQUAL_UINT8(8, a.supported_version_count);
    TEST_ASSERT_EQUAL_STRING("unsupported-version", a.reject_reason);
}

/* ---------- TagDelta with events, Error, Goodbye ---------- */

void test_tag_delta_without_events_keeps_four_fields(void) {
    uint8_t out[256];
    size_t n = ll_msg_tag_delta_ex(out, sizeof out, NULL, 0, NULL, 0, 1, 2, false);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_EQUAL_HEX8(0x94, out[0]);
}

void test_tag_delta_with_events_has_five_fields(void) {
    ll_event_t e;
    memset(&e, 0, sizeof e);
    e.severity = 1;
    e.active = true;
    uint8_t out[256];
    size_t n = ll_msg_tag_delta_ex(out, sizeof out, NULL, 0, &e, 1, 1, 2, false);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_EQUAL_HEX8(0x95, out[0]);
}

void test_error_message_roundtrip_and_truncation(void) {
    uint8_t out[400];
    size_t n = ll_msg_error(out, sizeof out, 7, "no frame within 15 s");
    int32_t code;
    char msg[201];
    TEST_ASSERT_TRUE(ll_msg_parse_error(out, n, &code, msg));
    TEST_ASSERT_EQUAL_INT32(7, code);
    TEST_ASSERT_EQUAL_STRING("no frame within 15 s", msg);
    char longtext[260];
    memset(longtext, 'a', sizeof longtext - 1);
    longtext[sizeof longtext - 1] = 0;
    n = ll_msg_error(out, sizeof out, 1, longtext);
    TEST_ASSERT_TRUE(ll_msg_parse_error(out, n, &code, msg));
    TEST_ASSERT_EQUAL_size_t(200, strlen(msg));
}

void test_error_truncation_never_splits_a_utf8_sequence(void) {
    char text[260];
    memset(text, 'a', 199);
    text[199] = (char)0xC3;   /* a two byte character straddling the limit */
    text[200] = (char)0xA9;
    text[201] = 0;
    uint8_t out[400];
    size_t n = ll_msg_error(out, sizeof out, 1, text);
    int32_t code;
    char msg[201];
    TEST_ASSERT_TRUE(ll_msg_parse_error(out, n, &code, msg));
    TEST_ASSERT_EQUAL_size_t(199, strlen(msg));
}

void test_parse_error_tolerates_missing_and_extra_fields(void) {
    int32_t code = -1;
    char msg[201];
    uint8_t only_code[] = {0x91, 0x03};
    TEST_ASSERT_TRUE(ll_msg_parse_error(only_code, sizeof only_code, &code, msg));
    TEST_ASSERT_EQUAL_INT32(3, code);
    TEST_ASSERT_EQUAL_STRING("", msg);
    uint8_t extra[] = {0x93, 0x04, 0xa1, 'x', 0xc0};
    TEST_ASSERT_TRUE(ll_msg_parse_error(extra, sizeof extra, &code, msg));
    TEST_ASSERT_EQUAL_STRING("x", msg);
    uint8_t not_array[] = {0x05};
    TEST_ASSERT_FALSE(ll_msg_parse_error(not_array, sizeof not_array, &code, msg));
}

/* ---------- BrowseReq, EventAck ---------- */

void test_browse_req_defaults_and_limits(void) {
    ll_browse_req_t r;
    uint8_t minimal[] = {0x91, 0xa2, 'i', 'd'};
    TEST_ASSERT_TRUE(ll_msg_parse_browse_req(minimal, sizeof minimal, &r));
    TEST_ASSERT_EQUAL_STRING("id", r.request_id);
    TEST_ASSERT_EQUAL_INT32(0, r.offset);
    TEST_ASSERT_FALSE(r.has_prefix);

    wbuf_t m;
    mpack_writer_init(&m.w, (char *)m.buf, sizeof m.buf);
    mpack_start_array(&m.w, 4);
    mpack_write_cstr(&m.w, "id");
    mpack_write_i32(&m.w, 7);
    mpack_write_i32(&m.w, 3);
    char prefix[100];
    memset(prefix, 'p', sizeof prefix - 1);
    prefix[sizeof prefix - 1] = 0;
    mpack_write_cstr(&m.w, prefix);
    mpack_finish_array(&m.w);
    size_t n = mpack_writer_buffer_used(&m.w);
    mpack_writer_destroy(&m.w);
    TEST_ASSERT_TRUE(ll_msg_parse_browse_req(m.buf, n, &r));
    TEST_ASSERT_TRUE(r.prefix_too_long);
    TEST_ASSERT_EQUAL_INT32(7, r.offset);
    TEST_ASSERT_EQUAL_INT32(3, r.max_items);

    uint8_t big_id[80];
    big_id[0] = 0x91;
    big_id[1] = 0xd9;
    big_id[2] = 70;
    memset(big_id + 3, 'x', 70);
    TEST_ASSERT_FALSE(ll_msg_parse_browse_req(big_id, 73, &r));
}

void test_event_ack_requires_a_16_byte_event_id(void) {
    ll_event_ack_t a;
    uint8_t good[1 + 2 + 16 + 1 + 2];
    good[0] = 0x92;
    good[1] = 0xc4;
    good[2] = 16;
    memset(good + 3, 7, 16);
    good[19] = 0xa2;
    good[20] = 'o';
    good[21] = 'k';
    TEST_ASSERT_TRUE(ll_msg_parse_event_ack(good, sizeof good, &a));
    TEST_ASSERT_EQUAL_UINT8(7, a.event_id[15]);
    TEST_ASSERT_EQUAL_STRING("ok", a.acked_by);
    uint8_t short_id[] = {0x91, 0xc4, 0x02, 1, 2};
    TEST_ASSERT_FALSE(ll_msg_parse_event_ack(short_id, sizeof short_id, &a));
}

/* ---------- master to node TagDelta ---------- */

static int delta_calls;
static ll_remote_value_t delta_seen[4];
static void collect(void *ctx, const ll_remote_value_t *v) { (void)ctx; if (delta_calls < 4) delta_seen[delta_calls] = *v; delta_calls++; }

void test_remote_delta_is_streamed_without_an_item_limit(void) {
    static uint8_t buf[4096];
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)buf, sizeof buf);
    mpack_start_array(&w, 4);
    mpack_start_array(&w, 60);
    for (int i = 0; i < 60; i++) {
        uint8_t id[16] = {(uint8_t)i};
        mpack_start_array(&w, 6);
        mpack_write_bin(&w, (const char *)id, 16);
        mpack_write_bin(&w, "\x41\xac\x00\x00", 4);
        mpack_write_u8(&w, 1);
        mpack_write_i64(&w, 1000 + i);
        mpack_write_u8(&w, LL_DT_FLOAT32);
        mpack_write_nil(&w);
        mpack_finish_array(&w);
    }
    mpack_finish_array(&w);
    mpack_write_i64(&w, 5);
    mpack_write_i64(&w, 0);
    mpack_write_bool(&w, false);
    mpack_finish_array(&w);
    size_t n = mpack_writer_buffer_used(&w);
    TEST_ASSERT_EQUAL(mpack_ok, mpack_writer_destroy(&w));
    delta_calls = 0;
    TEST_ASSERT_TRUE(ll_msg_parse_remote_delta(buf, n, collect, NULL));
    TEST_ASSERT_EQUAL_INT(60, delta_calls);
    TEST_ASSERT_EQUAL_UINT8(1, delta_seen[1].tag_id[0]);
    TEST_ASSERT_EQUAL_size_t(4, delta_seen[0].value_len);
    TEST_ASSERT_TRUE(delta_seen[1].ts_ms == 1001);
}

void test_remote_delta_skips_items_with_a_bad_tag_id_and_accepts_nil_value(void) {
    uint8_t buf[256];
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)buf, sizeof buf);
    mpack_start_array(&w, 1);
    mpack_start_array(&w, 2);
    mpack_start_array(&w, 2);
    mpack_write_bin(&w, "abc", 3);   /* not 16 bytes */
    mpack_write_bin(&w, "\x01", 1);
    mpack_finish_array(&w);
    mpack_start_array(&w, 2);
    uint8_t id[16] = {9};
    mpack_write_bin(&w, (const char *)id, 16);
    mpack_write_nil(&w);
    mpack_finish_array(&w);
    mpack_finish_array(&w);
    mpack_finish_array(&w);
    size_t n = mpack_writer_buffer_used(&w);
    mpack_writer_destroy(&w);
    delta_calls = 0;
    TEST_ASSERT_TRUE(ll_msg_parse_remote_delta(buf, n, collect, NULL));
    TEST_ASSERT_EQUAL_INT(1, delta_calls);
    TEST_ASSERT_EQUAL_size_t(0, delta_seen[0].value_len);
}

void test_remote_delta_rejects_garbage(void) {
    delta_calls = 0;
    uint8_t not_array[] = {0x07};
    TEST_ASSERT_FALSE(ll_msg_parse_remote_delta(not_array, sizeof not_array, collect, NULL));
    uint8_t truncated[] = {0x94, 0x91, 0x96, 0xc4, 0x10, 1, 2, 3};
    TEST_ASSERT_FALSE(ll_msg_parse_remote_delta(truncated, sizeof truncated, collect, NULL));
    TEST_ASSERT_FALSE(ll_msg_parse_remote_delta(NULL, 0, collect, NULL));
    TEST_ASSERT_EQUAL_INT(0, delta_calls);
}

/* ---------- BrowseResp encoder ---------- */

static bool one_tag(void *ctx, size_t i, ll_tag_info_t *t) {
    (void)ctx;
    TEST_ASSERT_EQUAL_size_t(0, i);
    t->tag_id[0] = 1;
    t->name = "n";
    return true;
}

void test_browse_resp_with_error_has_no_tags(void) {
    uint8_t out[128];
    size_t n = ll_msg_browse_resp(out, sizeof out, "r", one_tag, NULL, 1, false, 0, "boom");
    TEST_ASSERT_TRUE(n > 0);
    mpack_node_data_t pool[32];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)out, n, pool, 32);
    mpack_tree_parse(&tree);
    mpack_node_t root = mpack_tree_root(&tree);
    TEST_ASSERT_EQUAL_size_t(0, mpack_node_array_length(mpack_node_array_at(root, 1)));
    TEST_ASSERT_EQUAL(mpack_ok, mpack_tree_destroy(&tree));
}

void test_browse_resp_reports_overflow_as_zero(void) {
    uint8_t out[16];
    TEST_ASSERT_EQUAL_size_t(0, ll_msg_browse_resp(out, sizeof out, "r", one_tag, NULL, 1, false, 0, NULL));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_crc32_check_value);
    RUN_TEST(test_guid_format_matches_spec_example);
    RUN_TEST(test_header_decode_checks_version);
    RUN_TEST(test_clear_crc_zeroes_the_field);
    RUN_TEST(test_portable_container_roundtrip_with_multibyte_length);
    RUN_TEST(test_pickler_container_spec_vector_300_zero_bytes);
    RUN_TEST(test_pickler_four_byte_diff_width);
    RUN_TEST(test_decompress_rejects_malformed_input);
    RUN_TEST(test_hello_ack_maps_every_capability_token);
    RUN_TEST(test_hello_ack_without_key_6_or_caps_has_defaults);
    RUN_TEST(test_hello_ack_with_many_versions_keeps_the_first_eight);
    RUN_TEST(test_tag_delta_without_events_keeps_four_fields);
    RUN_TEST(test_tag_delta_with_events_has_five_fields);
    RUN_TEST(test_error_message_roundtrip_and_truncation);
    RUN_TEST(test_error_truncation_never_splits_a_utf8_sequence);
    RUN_TEST(test_parse_error_tolerates_missing_and_extra_fields);
    RUN_TEST(test_browse_req_defaults_and_limits);
    RUN_TEST(test_event_ack_requires_a_16_byte_event_id);
    RUN_TEST(test_remote_delta_is_streamed_without_an_item_limit);
    RUN_TEST(test_remote_delta_skips_items_with_a_bad_tag_id_and_accepts_nil_value);
    RUN_TEST(test_remote_delta_rejects_garbage);
    RUN_TEST(test_browse_resp_with_error_has_no_tags);
    RUN_TEST(test_browse_resp_reports_overflow_as_zero);
    return UNITY_END();
}
