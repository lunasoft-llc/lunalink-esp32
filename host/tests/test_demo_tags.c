#include <math.h>
#include "unity.h"
#include "demo_tags.h"
#include "lunalink/ll_value.h"

void setUp(void) { demo_init(7); }
void tearDown(void) {}

void test_restore_applies_saved_setpoint(void)
{
    TEST_ASSERT_TRUE(demo_restore_setpoint(31.5));
    TEST_ASSERT_EQUAL_DOUBLE(31.5, demo_setpoint());
}

void test_restore_moves_temperature_with_setpoint(void)
{
    ll_tag_value_t v[DEMO_TAG_COUNT];
    demo_restore_setpoint(60.0);
    demo_sample(1, v);
    double t;
    TEST_ASSERT_TRUE(ll_value_get_number(v[0].value, v[0].value_len, v[0].data_type, &t));
    TEST_ASSERT_DOUBLE_WITHIN(0.8, 60.0, t);
}

void test_restore_rejects_corrupt_values(void)
{
    TEST_ASSERT_FALSE(demo_restore_setpoint(NAN));
    TEST_ASSERT_FALSE(demo_restore_setpoint(-1.0));
    TEST_ASSERT_FALSE(demo_restore_setpoint(100.5));
    TEST_ASSERT_EQUAL_DOUBLE(DEMO_DEFAULT_SETPOINT, demo_setpoint());
}

void test_restore_does_not_count_as_write(void)
{
    demo_restore_setpoint(40.0);
    TEST_ASSERT_EQUAL_UINT(0, demo_write_count());
}

void test_led_off_at_or_below_30(void)
{
    TEST_ASSERT_FALSE(demo_led_on());          /* default 24 */
    demo_restore_setpoint(30.0);
    TEST_ASSERT_FALSE(demo_led_on());
}

void test_led_on_above_30(void)
{
    demo_restore_setpoint(30.5);
    TEST_ASSERT_TRUE(demo_led_on());
}

void test_tag_info_lists_three_tags_and_stops(void)
{
    ll_tag_info_t t;
    for (size_t i = 0; i < DEMO_TAG_COUNT; i++) {
        TEST_ASSERT_TRUE(demo_tag_info(NULL, i, &t));
        TEST_ASSERT_NOT_NULL(t.name);
        TEST_ASSERT_NOT_NULL(t.path);
    }
    TEST_ASSERT_FALSE(demo_tag_info(NULL, DEMO_TAG_COUNT, &t));
}

void test_tag_info_only_setpoint_is_writable_with_its_range(void)
{
    ll_tag_info_t t;
    int writable = 0;
    for (size_t i = 0; i < DEMO_TAG_COUNT; i++) {
        TEST_ASSERT_TRUE(demo_tag_info(NULL, i, &t));
        if (t.writable) {
            writable++;
            TEST_ASSERT_TRUE(t.has_range);
            TEST_ASSERT_EQUAL_DOUBLE(DEMO_SETPOINT_MIN, t.range_low);
            TEST_ASSERT_EQUAL_DOUBLE(DEMO_SETPOINT_MAX, t.range_high);
        }
    }
    TEST_ASSERT_EQUAL_INT(1, writable);
}

void test_tag_info_ids_match_the_samples(void)
{
    ll_tag_value_t v[DEMO_TAG_COUNT];
    demo_sample(1700000000000LL, v);
    for (size_t i = 0; i < DEMO_TAG_COUNT; i++) {
        ll_tag_info_t t;
        TEST_ASSERT_TRUE(demo_tag_info(NULL, i, &t));
        TEST_ASSERT_EQUAL_MEMORY(v[i].tag_id, t.tag_id, 16);
        TEST_ASSERT_EQUAL_UINT8(LL_Q_GOOD, t.quality);
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_restore_applies_saved_setpoint);
    RUN_TEST(test_restore_moves_temperature_with_setpoint);
    RUN_TEST(test_restore_rejects_corrupt_values);
    RUN_TEST(test_restore_does_not_count_as_write);
    RUN_TEST(test_led_off_at_or_below_30);
    RUN_TEST(test_led_on_above_30);
    RUN_TEST(test_tag_info_lists_three_tags_and_stops);
    RUN_TEST(test_tag_info_only_setpoint_is_writable_with_its_range);
    RUN_TEST(test_tag_info_ids_match_the_samples);
    return UNITY_END();
}
