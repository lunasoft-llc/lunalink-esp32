#include <string.h>
#include "unity.h"
#include "lunalink/ll_frame.h"

void setUp(void) {}
void tearDown(void) {}

/* PROTOCOL.md Appendix A.4: Ping { TimestampMs = 1767225600000 }, transport sequence 1. */
static const uint8_t PING_FRAME[] = {
    0x4c, 0x4c, 0x4e, 0x4b, 0x01, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x0a,
    0x91, 0xcf, 0x00, 0x00, 0x01, 0x9b, 0x76, 0xda, 0xa8, 0x00, 0x84, 0xd2};
static const uint8_t *PING_PAYLOAD = PING_FRAME + LL_HEADER_SIZE;

void test_encode_matches_ping_vector(void) {
    uint8_t out[64];
    size_t n = ll_frame_encode(LL_MSG_PING, 0, 1, PING_PAYLOAD, 10, out, sizeof out);
    TEST_ASSERT_EQUAL_size_t(27, n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(PING_FRAME, out, sizeof PING_FRAME);
}

void test_decode_ping_header(void) {
    ll_header_t h;
    TEST_ASSERT_EQUAL(LL_HDR_OK, ll_header_decode(PING_FRAME, 1024, &h));
    TEST_ASSERT_EQUAL_UINT8(1, h.version);
    TEST_ASSERT_EQUAL_UINT8(LL_MSG_PING, h.type);
    TEST_ASSERT_EQUAL_UINT8(0, h.flags);
    TEST_ASSERT_EQUAL_UINT32(1, h.seq);
    TEST_ASSERT_EQUAL_UINT32(10, h.payload_len);
}

void test_crc_ok_on_vector_and_fails_on_flipped_byte(void) {
    uint8_t copy[sizeof PING_FRAME];
    memcpy(copy, PING_FRAME, sizeof copy);
    TEST_ASSERT_TRUE(ll_frame_crc_ok(copy, sizeof copy));
    copy[20] ^= 0x01;
    TEST_ASSERT_FALSE(ll_frame_crc_ok(copy, sizeof copy));
}

void test_bad_magic(void) {
    uint8_t copy[LL_HEADER_SIZE];
    memcpy(copy, PING_FRAME, sizeof copy);
    copy[0] = 0x00;
    ll_header_t h;
    TEST_ASSERT_EQUAL(LL_HDR_BAD_MAGIC, ll_header_decode(copy, 1024, &h));
}

void test_payload_over_limit(void) {
    uint8_t copy[LL_HEADER_SIZE];
    memcpy(copy, PING_FRAME, sizeof copy);
    copy[11] = 0x00; copy[12] = 0x00; copy[13] = 0x04; copy[14] = 0x01; /* 1025 */
    ll_header_t h;
    TEST_ASSERT_EQUAL(LL_HDR_TOO_LARGE, ll_header_decode(copy, 1024, &h));
    copy[14] = 0x00; /* exactly 1024 is allowed */
    TEST_ASSERT_EQUAL(LL_HDR_OK, ll_header_decode(copy, 1024, &h));
}

void test_encode_cap_too_small_returns_0(void) {
    uint8_t out[26];
    TEST_ASSERT_EQUAL_size_t(0, ll_frame_encode(LL_MSG_PING, 0, 1, PING_PAYLOAD, 10, out, sizeof out));
}

void test_crc_ok_rejects_frame_shorter_than_overhead(void) {
    TEST_ASSERT_FALSE(ll_frame_crc_ok(PING_FRAME, LL_FRAME_OVERHEAD - 1));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_encode_matches_ping_vector);
    RUN_TEST(test_decode_ping_header);
    RUN_TEST(test_crc_ok_on_vector_and_fails_on_flipped_byte);
    RUN_TEST(test_bad_magic);
    RUN_TEST(test_payload_over_limit);
    RUN_TEST(test_encode_cap_too_small_returns_0);
    RUN_TEST(test_crc_ok_rejects_frame_shorter_than_overhead);
    return UNITY_END();
}
