#include "unity.h"
#include "lunalink/ll_crc16.h"

void setUp(void) {}
void tearDown(void) {}

/* PROTOCOL.md 3.3: CRC-16/CCITT-FALSE check value. */
void test_crc16_check_value(void) {
    TEST_ASSERT_EQUAL_HEX16(0x29B1, ll_crc16((const uint8_t *)"123456789", 9));
}

void test_crc16_empty(void) {
    TEST_ASSERT_EQUAL_HEX16(0xFFFF, ll_crc16(NULL, 0));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_crc16_check_value);
    RUN_TEST(test_crc16_empty);
    return UNITY_END();
}
