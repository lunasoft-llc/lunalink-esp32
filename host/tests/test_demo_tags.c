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

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_restore_applies_saved_setpoint);
    RUN_TEST(test_restore_moves_temperature_with_setpoint);
    RUN_TEST(test_restore_rejects_corrupt_values);
    RUN_TEST(test_restore_does_not_count_as_write);
    RUN_TEST(test_led_off_at_or_below_30);
    RUN_TEST(test_led_on_above_30);
    return UNITY_END();
}
