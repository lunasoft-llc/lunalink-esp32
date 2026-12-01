#include <stdlib.h>
#include "unity.h"
#include "lunalink/ll_seq.h"

/* In-memory store standing in for NVS. */
typedef struct { bool has; uint64_t hwm; bool fail_save; int saves; } mem_store_t;

static bool mem_load(void *ctx, uint64_t *hwm) {
    mem_store_t *m = ctx;
    if (!m->has) return false;
    *hwm = m->hwm;
    return true;
}

static bool mem_save(void *ctx, uint64_t hwm) {
    mem_store_t *m = ctx;
    if (m->fail_save) return false;
    m->has = true;
    m->hwm = hwm;
    m->saves++;
    return true;
}

static ll_seq_store_t store_of(mem_store_t *m) { return (ll_seq_store_t){mem_load, mem_save, m}; }

void setUp(void) {}
void tearDown(void) {}

void test_fresh_store_starts_at_1_and_persists_reserve(void) {
    mem_store_t m = {0};
    ll_seq_t s;
    TEST_ASSERT_TRUE(ll_seq_init(&s, store_of(&m), 1000, 0));
    TEST_ASSERT_FALSE(s.needs_baseline);
    TEST_ASSERT_EQUAL_UINT64(1001, m.hwm);
    int64_t seq;
    TEST_ASSERT_TRUE(ll_seq_next(&s, &seq));
    TEST_ASSERT_EQUAL_INT64(1, seq);
}

void test_reboot_jumps_to_hwm_and_needs_baseline(void) {
    mem_store_t m = {.has = true, .hwm = 1001};
    ll_seq_t s;
    TEST_ASSERT_TRUE(ll_seq_init(&s, store_of(&m), 1000, 0));
    TEST_ASSERT_TRUE(s.needs_baseline);
    TEST_ASSERT_EQUAL_UINT64(2001, m.hwm);
    int64_t seq;
    TEST_ASSERT_TRUE(ll_seq_next(&s, &seq));
    TEST_ASSERT_EQUAL_INT64(1001, seq);
}

void test_persists_again_when_reaching_hwm(void) {
    mem_store_t m = {0};
    ll_seq_t s;
    TEST_ASSERT_TRUE(ll_seq_init(&s, store_of(&m), 3, 0));
    int64_t seq;
    for (int64_t expect = 1; expect <= 3; expect++) {
        TEST_ASSERT_TRUE(ll_seq_next(&s, &seq));
        TEST_ASSERT_EQUAL_INT64(expect, seq);
    }
    TEST_ASSERT_EQUAL_UINT64(4, m.hwm);
    TEST_ASSERT_TRUE(ll_seq_next(&s, &seq));
    TEST_ASSERT_EQUAL_INT64(4, seq);
    TEST_ASSERT_EQUAL_UINT64(7, m.hwm);
}

void test_never_reuses_across_reboots(void) {
    mem_store_t m = {0};
    int64_t last = 0;
    srand(7);
    for (int boot = 0; boot < 5; boot++) {
        ll_seq_t s;
        TEST_ASSERT_TRUE(ll_seq_init(&s, store_of(&m), 10, 0));
        int uses = rand() % 35;
        for (int i = 0; i < uses; i++) {
            int64_t seq;
            TEST_ASSERT_TRUE(ll_seq_next(&s, &seq));
            TEST_ASSERT_TRUE(seq > last);
            last = seq;
        }
    }
}

void test_next_fails_when_store_save_fails(void) {
    mem_store_t m = {0};
    ll_seq_t s;
    TEST_ASSERT_TRUE(ll_seq_init(&s, store_of(&m), 1, 0));
    int64_t seq;
    TEST_ASSERT_TRUE(ll_seq_next(&s, &seq)); /* 1, mark was 2 */
    m.fail_save = true;
    TEST_ASSERT_FALSE(ll_seq_next(&s, &seq)); /* 2 needs a new mark first */
}

void test_init_fails_when_store_save_fails(void) {
    mem_store_t m = {.fail_save = true};
    ll_seq_t s;
    TEST_ASSERT_FALSE(ll_seq_init(&s, store_of(&m), 1000, 0));
}

void test_fresh_store_starts_at_floor(void) {
    mem_store_t m = {0};
    ll_seq_t s;
    TEST_ASSERT_TRUE(ll_seq_init(&s, store_of(&m), 1000, 1767225600000ULL));
    int64_t v;
    TEST_ASSERT_TRUE(ll_seq_next(&s, &v));
    TEST_ASSERT_EQUAL_INT64(1767225600000LL, v);
    TEST_ASSERT_FALSE(s.needs_baseline);
}

void test_stored_mark_wins_over_floor(void) {
    mem_store_t m = {.has = true, .hwm = 1001};
    ll_seq_t s;
    TEST_ASSERT_TRUE(ll_seq_init(&s, store_of(&m), 1000, 1767225600000ULL));
    int64_t v;
    TEST_ASSERT_TRUE(ll_seq_next(&s, &v));
    TEST_ASSERT_EQUAL_INT64(1001, v);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_fresh_store_starts_at_floor);
    RUN_TEST(test_stored_mark_wins_over_floor);
    RUN_TEST(test_fresh_store_starts_at_1_and_persists_reserve);
    RUN_TEST(test_reboot_jumps_to_hwm_and_needs_baseline);
    RUN_TEST(test_persists_again_when_reaching_hwm);
    RUN_TEST(test_never_reuses_across_reboots);
    RUN_TEST(test_next_fails_when_store_save_fails);
    RUN_TEST(test_init_fails_when_store_save_fails);
    return UNITY_END();
}
