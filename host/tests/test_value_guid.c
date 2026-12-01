#include "unity.h"
#include "lunalink/ll_guid.h"
#include "lunalink/ll_value.h"

void setUp(void) {}
void tearDown(void) {}

/* PROTOCOL.md Appendix A.2 */
void test_guid_dotnet_order(void) {
    static const uint8_t expected[16] = {0x33, 0x22, 0x11, 0x00, 0x55, 0x44, 0x77, 0x66,
                                         0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    uint8_t out[16];
    TEST_ASSERT_TRUE(ll_guid_parse("00112233-4455-6677-8899-aabbccddeeff", out));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, out, 16);
}

void test_guid_accepts_uppercase(void) {
    uint8_t lower[16], upper[16];
    TEST_ASSERT_TRUE(ll_guid_parse("a82dfaa9-b4aa-46ad-9b41-91a92f976003", lower));
    TEST_ASSERT_TRUE(ll_guid_parse("A82DFAA9-B4AA-46AD-9B41-91A92F976003", upper));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(lower, upper, 16);
}

void test_guid_rejects_malformed(void) {
    uint8_t out[16];
    TEST_ASSERT_FALSE(ll_guid_parse("", out));
    TEST_ASSERT_FALSE(ll_guid_parse("001122", out));
    TEST_ASSERT_FALSE(ll_guid_parse("zz112233-4455-6677-8899-aabbccddeeff", out));
    TEST_ASSERT_FALSE(ll_guid_parse("00112233-4455-6677-8899-aabbccddeeff0", out));
    TEST_ASSERT_FALSE(ll_guid_parse("0011223344556677-8899-aabbccddeeff", out));
    TEST_ASSERT_FALSE(ll_guid_parse(NULL, out));
}

void test_f64_roundtrip_and_bytes(void) {
    static const uint8_t expected[8] = {0x40, 0x35, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00};
    uint8_t bytes[8];
    ll_value_put_f64(21.5, bytes);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, bytes, 8);
    double v = 0;
    TEST_ASSERT_TRUE(ll_value_get_number(bytes, 8, LL_DT_FLOAT64, &v));
    TEST_ASSERT_EQUAL_DOUBLE(21.5, v);
}

/* PROTOCOL.md Appendix A.3 */
void test_f32_read(void) {
    static const uint8_t bytes[4] = {0x41, 0xac, 0x00, 0x00};
    double v = 0;
    TEST_ASSERT_TRUE(ll_value_get_number(bytes, 4, LL_DT_FLOAT32, &v));
    TEST_ASSERT_EQUAL_DOUBLE(21.5, v);
}

void test_number_rejects_wrong_length_or_type(void) {
    static const uint8_t bytes[8] = {0};
    double v = 0;
    TEST_ASSERT_FALSE(ll_value_get_number(bytes, 3, LL_DT_FLOAT32, &v));
    TEST_ASSERT_FALSE(ll_value_get_number(bytes, 4, LL_DT_FLOAT64, &v));
    TEST_ASSERT_FALSE(ll_value_get_number(bytes, 1, LL_DT_BOOL, &v));
    TEST_ASSERT_FALSE(ll_value_get_number(bytes, 0, LL_DT_FLOAT64, &v));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_guid_dotnet_order);
    RUN_TEST(test_guid_accepts_uppercase);
    RUN_TEST(test_guid_rejects_malformed);
    RUN_TEST(test_f64_roundtrip_and_bytes);
    RUN_TEST(test_f32_read);
    RUN_TEST(test_number_rejects_wrong_length_or_type);
    return UNITY_END();
}
