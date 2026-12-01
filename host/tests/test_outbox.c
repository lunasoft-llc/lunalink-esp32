#include <string.h>
#include "unity.h"
#include "lunalink/ll_outbox.h"

static ll_outbox_t box;

void setUp(void) { memset(&box, 0, sizeof box); }
void tearDown(void) {}

static void push_seq(int64_t seq) {
    ll_batch_t b = {.seq = seq, .count = 1};
    ll_outbox_push(&box, &b);
}

static ll_delta_ack_t ack(int64_t seq, bool accepted, int64_t expected, bool duplicate) {
    return (ll_delta_ack_t){.seq = seq, .accepted = accepted, .expected = expected, .duplicate = duplicate};
}

void test_accepted_ack_pops_batch(void) {
    push_seq(1); push_seq(2);
    ll_delta_ack_t a = ack(1, true, 2, false);
    TEST_ASSERT_EQUAL(LL_ACT_NEXT, ll_outbox_on_ack(&box, &a));
    TEST_ASSERT_EQUAL_INT64(2, ll_outbox_peek(&box)->seq);
}

/* Review Focus 2: the master already had the batch from before a reconnect. */
void test_duplicate_ack_counts_as_delivered(void) {
    push_seq(5);
    ll_delta_ack_t a = ack(5, true, 9, true);
    TEST_ASSERT_EQUAL(LL_ACT_NEXT, ll_outbox_on_ack(&box, &a));
    TEST_ASSERT_NULL(ll_outbox_peek(&box));
}

void test_gap_ack_requests_resync(void) {
    push_seq(50);
    ll_delta_ack_t a = ack(50, false, 11, false);
    TEST_ASSERT_EQUAL(LL_ACT_RESYNC, ll_outbox_on_ack(&box, &a));
    TEST_ASSERT_EQUAL_INT64(50, ll_outbox_peek(&box)->seq);
}

void test_other_rejection_retries(void) {
    push_seq(3);
    ll_delta_ack_t a = ack(3, false, 3, false);
    TEST_ASSERT_EQUAL(LL_ACT_RETRY, ll_outbox_on_ack(&box, &a));
    TEST_ASSERT_EQUAL_UINT8(1, ll_outbox_peek(&box)->attempts);
}

void test_ack_for_other_sequence_is_ignored(void) {
    push_seq(3);
    ll_delta_ack_t a = ack(2, true, 3, false);
    TEST_ASSERT_EQUAL(LL_ACT_IGNORE, ll_outbox_on_ack(&box, &a));
    TEST_ASSERT_EQUAL_INT64(3, ll_outbox_peek(&box)->seq);
    TEST_ASSERT_EQUAL_UINT8(0, ll_outbox_peek(&box)->attempts);
}

void test_ack_on_empty_outbox_is_ignored(void) {
    ll_delta_ack_t a = ack(1, true, 2, false);
    TEST_ASSERT_EQUAL(LL_ACT_IGNORE, ll_outbox_on_ack(&box, &a));
}

/* Review Focus 5: a long outage fills the ring. */
void test_overflow_forces_baseline(void) {
    for (int64_t s = 1; s <= LL_OUTBOX_CAPACITY + 1; s++) push_seq(s);
    TEST_ASSERT_EQUAL_UINT16(LL_OUTBOX_CAPACITY, box.count);
    TEST_ASSERT_TRUE(box.overflowed);
    TEST_ASSERT_EQUAL_INT64(2, ll_outbox_peek(&box)->seq);
    TEST_ASSERT_EQUAL_INT64(LL_OUTBOX_CAPACITY + 1, ll_outbox_latest_seq(&box));
}

void test_clear_through_removes_older_batches(void) {
    push_seq(1); push_seq(2); push_seq(3);
    ll_outbox_clear_through(&box, 2);
    TEST_ASSERT_EQUAL_UINT16(1, box.count);
    TEST_ASSERT_EQUAL_INT64(3, ll_outbox_peek(&box)->seq);
    ll_outbox_clear_through(&box, 3);
    TEST_ASSERT_NULL(ll_outbox_peek(&box));
    TEST_ASSERT_EQUAL_INT64(-1, ll_outbox_latest_seq(&box));
}

void test_ring_wraps_around(void) {
    for (int64_t s = 1; s <= 20; s++) push_seq(s);
    ll_outbox_clear_through(&box, 20);
    for (int64_t s = 21; s <= 40; s++) push_seq(s);
    TEST_ASSERT_EQUAL_UINT16(20, box.count);
    TEST_ASSERT_EQUAL_INT64(21, ll_outbox_peek(&box)->seq);
    TEST_ASSERT_EQUAL_INT64(40, ll_outbox_latest_seq(&box));
    TEST_ASSERT_FALSE(box.overflowed);
}

void test_backoff_caps_at_60s(void) {
    TEST_ASSERT_EQUAL_UINT32(1000, ll_backoff_ms(0));
    TEST_ASSERT_EQUAL_UINT32(8000, ll_backoff_ms(3));
    TEST_ASSERT_EQUAL_UINT32(32000, ll_backoff_ms(5));
    TEST_ASSERT_EQUAL_UINT32(60000, ll_backoff_ms(6));
    TEST_ASSERT_EQUAL_UINT32(60000, ll_backoff_ms(10));
    TEST_ASSERT_EQUAL_UINT32(60000, ll_backoff_ms(255));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_accepted_ack_pops_batch);
    RUN_TEST(test_duplicate_ack_counts_as_delivered);
    RUN_TEST(test_gap_ack_requests_resync);
    RUN_TEST(test_other_rejection_retries);
    RUN_TEST(test_ack_for_other_sequence_is_ignored);
    RUN_TEST(test_ack_on_empty_outbox_is_ignored);
    RUN_TEST(test_overflow_forces_baseline);
    RUN_TEST(test_clear_through_removes_older_batches);
    RUN_TEST(test_ring_wraps_around);
    RUN_TEST(test_backoff_caps_at_60s);
    return UNITY_END();
}
