/* Durable outbox: record format, recovery after power loss, size bound, and the session integration. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "fakes.h"
#include "ll_vfs_segio.h"
#include "lunalink/ll_dq.h"

/* ---------- in-memory segment storage with fault injection ---------- */

#define MEM_SEGS 80
#define MEM_CAP 16384
typedef struct {
    uint32_t id[MEM_SEGS];
    uint8_t data[MEM_SEGS][MEM_CAP];
    uint32_t len[MEM_SEGS];
    int n;
    long fail_append_after;   /* >= 0: the next append writes only this many bytes, then fails (power loss) */
    int appends;
} mem_t;

static mem_t mem;

static int mem_find(uint32_t id) {
    for (int i = 0; i < mem.n; i++) if (mem.id[i] == id) return i;
    return -1;
}
static bool m_list(void *c, uint32_t *ids, size_t cap, size_t *count) {
    (void)c;
    size_t n = 0;
    for (int i = 0; i < mem.n && n < cap; i++) ids[n++] = mem.id[i];
    for (size_t i = 1; i < n; i++)
        for (size_t j = i; j > 0 && ids[j - 1] > ids[j]; j--) { uint32_t t = ids[j]; ids[j] = ids[j - 1]; ids[j - 1] = t; }
    *count = n;
    return true;
}
static uint32_t m_size(void *c, uint32_t id) { (void)c; int i = mem_find(id); return i < 0 ? 0 : mem.len[i]; }
static int m_read(void *c, uint32_t id, uint32_t off, uint8_t *buf, size_t len) {
    (void)c;
    int i = mem_find(id);
    if (i < 0) return -1;
    if (off >= mem.len[i]) return 0;
    size_t n = mem.len[i] - off < len ? mem.len[i] - off : len;
    memcpy(buf, mem.data[i] + off, n);
    return (int)n;
}
static bool m_append(void *c, uint32_t id, const uint8_t *data, size_t len) {
    (void)c;
    mem.appends++;
    int i = mem_find(id);
    if (i < 0) {
        TEST_ASSERT_TRUE(mem.n < MEM_SEGS);
        i = mem.n++;
        mem.id[i] = id;
        mem.len[i] = 0;
    }
    size_t take = len;
    bool ok = true;
    if (mem.fail_append_after >= 0) { take = (size_t)mem.fail_append_after < len ? (size_t)mem.fail_append_after : len; ok = false; mem.fail_append_after = -1; }
    TEST_ASSERT_TRUE(mem.len[i] + take <= MEM_CAP);
    memcpy(mem.data[i] + mem.len[i], data, take);
    mem.len[i] += (uint32_t)take;
    return ok;
}
static bool m_remove(void *c, uint32_t id) {
    (void)c;
    int i = mem_find(id);
    if (i < 0) return true;
    for (int j = i; j + 1 < mem.n; j++) {
        mem.id[j] = mem.id[j + 1];
        mem.len[j] = mem.len[j + 1];
        memcpy(mem.data[j], mem.data[j + 1], mem.len[j]);
    }
    mem.n--;
    return true;
}
static ll_seg_io_t mem_io(void) { return (ll_seg_io_t){m_list, m_size, m_read, m_append, m_remove, NULL}; }

static ll_dq_t dq;
#define SEG_BYTES 2400   /* a handful of batches per segment, so tests cross segment boundaries */

static void open_dq(uint8_t max_segments) {
    TEST_ASSERT_TRUE(ll_dq_open(&dq, mem_io(), SEG_BYTES, max_segments));
}

static ll_batch_t make_batch(int64_t seq, int values) {
    ll_batch_t b;
    memset(&b, 0, sizeof b);
    b.seq = seq;
    b.created_ms = 1767225600000LL + seq;
    b.count = (uint8_t)values;
    for (int i = 0; i < values; i++) {
        b.items[i].tag_id[0] = (uint8_t)(i + 1);
        b.items[i].tag_id[15] = (uint8_t)seq;
        b.items[i].data_type = LL_DT_FLOAT64;
        ll_value_put_f64((double)seq + i, b.items[i].value);
        b.items[i].value_len = 8;
        b.items[i].quality = 1;
        b.items[i].ts_ms = b.created_ms - 3;
        b.items[i].name = "dropped by the store";
    }
    return b;
}

static void fill(int first, int last) {
    for (int s = first; s <= last; s++) {
        ll_batch_t b = make_batch(s, 3);
        TEST_ASSERT_TRUE(ll_dq_append(&dq, &b));
    }
}

/* Reads everything the queue still has, returns the sequences in order. */
static int drain(int64_t *seqs, int max) {
    int n = 0;
    ll_batch_t b;
    while (n < max && ll_dq_next(&dq, &b)) seqs[n++] = b.seq;
    return n;
}

void setUp(void) {
    fakes_reset();
    memset(&mem, 0, sizeof mem);
    mem.fail_append_after = -1;
}
void tearDown(void) {}

/* ---------- format ---------- */

void test_batch_roundtrip_keeps_every_field_except_the_name(void) {
    open_dq(4);
    ll_batch_t b = make_batch(42, 5);
    b.baseline = true;
    b.events[0] = (ll_event_t){.has_source = true, .severity = 700, .ts_ms = 99, .requires_ack = true, .active = true};
    b.events[0].event_id[3] = 0xEE;
    b.events[0].source_tag[0] = 0x22;
    snprintf(b.events[0].message, sizeof b.events[0].message, "Tank 3 high level");
    snprintf(b.events[0].category, sizeof b.events[0].category, "alarm");
    b.event_count = 1;
    TEST_ASSERT_TRUE(ll_dq_append(&dq, &b));
    ll_batch_t r;
    TEST_ASSERT_TRUE(ll_dq_next(&dq, &r));
    TEST_ASSERT_TRUE(r.seq == 42 && r.created_ms == b.created_ms);
    TEST_ASSERT_TRUE(r.baseline);
    TEST_ASSERT_EQUAL_UINT8(5, r.count);
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_EQUAL_MEMORY(b.items[i].tag_id, r.items[i].tag_id, 16);
        TEST_ASSERT_EQUAL_MEMORY(b.items[i].value, r.items[i].value, 8);
        TEST_ASSERT_TRUE(r.items[i].ts_ms == b.items[i].ts_ms);
        TEST_ASSERT_EQUAL_UINT8(1, r.items[i].quality);
        TEST_ASSERT_EQUAL_UINT8(8, r.items[i].value_len);
        TEST_ASSERT_NULL(r.items[i].name);
    }
    TEST_ASSERT_EQUAL_UINT8(1, r.event_count);
    TEST_ASSERT_EQUAL_UINT8(0xEE, r.events[0].event_id[3]);
    TEST_ASSERT_TRUE(r.events[0].has_source);
    TEST_ASSERT_EQUAL_UINT16(700, r.events[0].severity);
    TEST_ASSERT_TRUE(r.events[0].requires_ack && r.events[0].active);
    TEST_ASSERT_EQUAL_STRING("Tank 3 high level", r.events[0].message);
    TEST_ASSERT_EQUAL_STRING("alarm", r.events[0].category);
    TEST_ASSERT_FALSE(ll_dq_next(&dq, &r));
}

void test_batch_with_null_value_and_no_items(void) {
    open_dq(4);
    ll_batch_t b = make_batch(1, 1);
    b.items[0].value_len = 0;   /* null value */
    TEST_ASSERT_TRUE(ll_dq_append(&dq, &b));
    ll_batch_t empty;
    memset(&empty, 0, sizeof empty);
    empty.seq = 2;
    TEST_ASSERT_TRUE(ll_dq_append(&dq, &empty));
    ll_batch_t r;
    TEST_ASSERT_TRUE(ll_dq_next(&dq, &r));
    TEST_ASSERT_EQUAL_UINT8(0, r.items[0].value_len);
    TEST_ASSERT_TRUE(ll_dq_next(&dq, &r));
    TEST_ASSERT_EQUAL_UINT8(0, r.count);
}

/* ---------- recovery ---------- */

void test_recovery_returns_every_batch_in_order(void) {
    open_dq(8);
    fill(1, 20);
    TEST_ASSERT_TRUE(mem.n >= 2);   /* crossed a segment boundary */
    open_dq(8);                     /* power cycle */
    int64_t seqs[40];
    TEST_ASSERT_EQUAL_INT(20, drain(seqs, 40));
    for (int i = 0; i < 20; i++) TEST_ASSERT_TRUE(seqs[i] == i + 1);
    TEST_ASSERT_EQUAL_UINT32(20, dq.recovered_count);
    TEST_ASSERT_EQUAL_UINT32(20, dq.pending_count);
    TEST_ASSERT_TRUE(dq.last_seq == 20);
}

void test_recovery_of_an_empty_store(void) {
    open_dq(4);
    ll_batch_t b;
    TEST_ASSERT_FALSE(ll_dq_next(&dq, &b));
    TEST_ASSERT_EQUAL_UINT32(0, dq.pending_count);
    TEST_ASSERT_TRUE(dq.last_seq == -1);
}

void test_acknowledged_batches_are_not_replayed_after_a_flush(void) {
    open_dq(8);
    fill(1, 10);
    ll_dq_ack(&dq, 6);
    ll_dq_flush(&dq);
    open_dq(8);
    int64_t seqs[20];
    TEST_ASSERT_EQUAL_INT(4, drain(seqs, 20));
    TEST_ASSERT_TRUE(seqs[0] == 7);
}

void test_acks_without_marker_replay_as_duplicates(void) {
    open_dq(8);
    fill(1, 10);
    for (int s = 1; s <= 3; s++) ll_dq_ack(&dq, s);   /* fewer than LL_DQ_ACK_MARK_EVERY acks, no marker written: power is lost now */
    open_dq(8);
    int64_t seqs[20];
    TEST_ASSERT_EQUAL_INT(10, drain(seqs, 20));   /* the master recognises 1..3 as duplicates */
}

void test_a_marker_is_written_after_enough_acknowledgements(void) {
    open_dq(8);
    fill(1, 20);
    for (int s = 1; s <= LL_DQ_ACK_MARK_EVERY; s++) ll_dq_ack(&dq, s);
    open_dq(8);
    int64_t seqs[40];
    int n = drain(seqs, 40);
    TEST_ASSERT_EQUAL_INT(20 - LL_DQ_ACK_MARK_EVERY, n);
    TEST_ASSERT_TRUE(seqs[0] == LL_DQ_ACK_MARK_EVERY + 1);
}

void test_fully_acknowledged_segments_are_deleted(void) {
    open_dq(8);
    fill(1, 60);
    int before = mem.n;
    TEST_ASSERT_TRUE(before >= 3);
    ll_dq_ack(&dq, 50);
    TEST_ASSERT_TRUE(mem.n < before);
    int64_t seqs[40];
    TEST_ASSERT_EQUAL_INT(10, drain(seqs, 40));
}

void test_acknowledging_everything_empties_the_queue(void) {
    open_dq(8);
    fill(1, 12);
    ll_dq_ack(&dq, 12);
    TEST_ASSERT_EQUAL_UINT32(0, dq.pending_count);
    ll_batch_t b;
    TEST_ASSERT_FALSE(ll_dq_next(&dq, &b));
    open_dq(8);
    TEST_ASSERT_FALSE(ll_dq_next(&dq, &b));
}

/* ---------- power loss ---------- */

void test_power_loss_at_every_byte_of_the_last_record_loses_only_that_record(void) {
    open_dq(4);
    fill(1, 4);
    int last = mem.n - 1;
    uint32_t full = mem.len[last];
    ll_batch_t probe = make_batch(5, 3);
    TEST_ASSERT_TRUE(ll_dq_append(&dq, &probe));
    uint32_t with_five = mem.len[last];
    TEST_ASSERT_EQUAL_INT(last, mem.n - 1);
    TEST_ASSERT_TRUE(with_five > full);
    uint8_t saved[MEM_CAP];
    memcpy(saved, mem.data[last], with_five);
    for (uint32_t cut = full; cut < with_five; cut++) {   /* every torn length of record 5, including none */
        memcpy(mem.data[last], saved, with_five);
        mem.len[last] = cut;
        open_dq(4);
        int64_t seqs[10];
        TEST_ASSERT_EQUAL_INT_MESSAGE(4, drain(seqs, 10), "a torn record must be ignored");
        TEST_ASSERT_TRUE(seqs[3] == 4);
        TEST_ASSERT_EQUAL_UINT32(cut > full ? 1 : 0, dq.corrupt_count);
    }
}

void test_appends_after_recovery_are_not_hidden_behind_a_torn_tail(void) {
    open_dq(4);
    fill(1, 3);
    mem.len[mem.n - 1] -= 5;   /* tear the last record */
    open_dq(4);
    fill(10, 11);              /* new batches after the reboot */
    open_dq(4);
    int64_t seqs[10];
    int n = drain(seqs, 10);
    TEST_ASSERT_EQUAL_INT(4, n);
    TEST_ASSERT_TRUE(seqs[0] == 1 && seqs[1] == 2 && seqs[2] == 10 && seqs[3] == 11);
}

void test_corrupt_byte_in_the_middle_stops_reading_that_segment(void) {
    open_dq(4);
    fill(1, 3);
    mem.data[0][40] ^= 0x55;   /* inside record 1 */
    open_dq(4);
    int64_t seqs[10];
    TEST_ASSERT_EQUAL_INT(0, drain(seqs, 10));
    TEST_ASSERT_TRUE(dq.corrupt_count >= 1);
}

void test_corruption_in_one_segment_does_not_lose_the_next_segments(void) {
    open_dq(8);
    fill(1, 60);
    TEST_ASSERT_TRUE(mem.n >= 3);
    mem.data[0][10] ^= 0xFF;
    open_dq(8);
    int64_t seqs[80];
    int n = drain(seqs, 80);
    TEST_ASSERT_TRUE(n > 0 && n < 60);
    TEST_ASSERT_TRUE(seqs[n - 1] == 60);
}

void test_append_failure_in_the_middle_of_a_write_is_reported_and_isolated(void) {
    open_dq(4);
    fill(1, 2);
    mem.fail_append_after = 9;   /* power fails after 9 bytes of record 3 */
    ll_batch_t b = make_batch(3, 3);
    TEST_ASSERT_FALSE(ll_dq_append(&dq, &b));
    ll_batch_t again = make_batch(4, 3);
    TEST_ASSERT_TRUE(ll_dq_append(&dq, &again));   /* goes to a fresh segment, not behind the partial record */
    open_dq(4);
    int64_t seqs[10];
    TEST_ASSERT_EQUAL_INT(3, drain(seqs, 10));
    TEST_ASSERT_TRUE(seqs[2] == 4);
}

void test_garbage_segment_is_removed(void) {
    memset(mem.data[0], 0xA5, 100);
    mem.id[0] = 7;
    mem.len[0] = 100;
    mem.n = 1;
    open_dq(4);
    TEST_ASSERT_EQUAL_INT(0, mem.n);
}

void test_a_record_with_an_impossible_length_is_rejected(void) {
    open_dq(4);
    fill(1, 2);
    mem.data[0][0] = 0xFF;   /* length 0xFFxx exceeds the largest record */
    open_dq(4);
    int64_t seqs[4];
    TEST_ASSERT_EQUAL_INT(0, drain(seqs, 4));
}

/* ---------- bounded size ---------- */

void test_full_store_drops_the_oldest_segment_and_counts_it(void) {
    open_dq(3);
    fill(1, 200);
    TEST_ASSERT_TRUE(mem.n <= 3);
    TEST_ASSERT_TRUE(dq.dropped_count > 0);
    int64_t seqs[400];
    int n = drain(seqs, 400);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE(seqs[n - 1] == 200);
    TEST_ASSERT_TRUE(seqs[0] > 1);   /* the oldest batches are gone */
    for (int i = 1; i < n; i++) TEST_ASSERT_TRUE(seqs[i] == seqs[i - 1] + 1);
    TEST_ASSERT_EQUAL_UINT32(200, (uint32_t)n + dq.dropped_count);   /* nothing unaccounted for */
}

void test_dropped_batches_that_were_acknowledged_are_not_counted(void) {
    open_dq(3);
    for (int s = 1; s <= 200; s++) {
        ll_batch_t b = make_batch(s, 3);
        TEST_ASSERT_TRUE(ll_dq_append(&dq, &b));
        ll_dq_ack(&dq, s);
    }
    TEST_ASSERT_EQUAL_UINT32(0, dq.dropped_count);
    TEST_ASSERT_EQUAL_UINT32(0, dq.pending_count);
}

void test_size_stays_within_the_configured_bound(void) {
    open_dq(4);
    fill(1, 500);
    uint32_t total = 0;
    for (int i = 0; i < mem.n; i++) total += mem.len[i];
    TEST_ASSERT_TRUE(total <= 4u * (SEG_BYTES + LL_DQ_MAX_RECORD));
}

void test_read_cursor_survives_the_oldest_segment_being_dropped(void) {
    open_dq(3);
    fill(1, 5);
    ll_batch_t b;
    TEST_ASSERT_TRUE(ll_dq_next(&dq, &b));   /* cursor in the first segment */
    fill(6, 200);                            /* the first segments are dropped under the cursor */
    int64_t seqs[400];
    int n = drain(seqs, 400);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE(seqs[n - 1] == 200);
}

/* ---------- files on disk (the port used on the host and, over LittleFS, on the ESP32) ---------- */

void test_vfs_segio_survives_a_restart_and_a_truncated_file(void) {
    char dir[] = "/tmp/ll-dq-XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(dir));
    ll_vfs_segio_t v;
    ll_dq_t q;
    TEST_ASSERT_TRUE(ll_dq_open(&q, ll_vfs_segio_init(&v, dir), SEG_BYTES, 4));
    for (int s = 1; s <= 12; s++) { ll_batch_t b = make_batch(s, 2); TEST_ASSERT_TRUE(ll_dq_append(&q, &b)); }
    /* simulate power loss in the middle of the newest record */
    char path[200];
    uint32_t newest = q.segs[q.nsegs - 1].id;
    snprintf(path, sizeof path, "%s/seg%08u.lbq", dir, (unsigned)newest);
    struct stat st;
    TEST_ASSERT_EQUAL_INT(0, stat(path, &st));
    TEST_ASSERT_EQUAL_INT(0, truncate(path, st.st_size - 7));

    ll_dq_t q2;
    TEST_ASSERT_TRUE(ll_dq_open(&q2, ll_vfs_segio_init(&v, dir), SEG_BYTES, 4));
    int n = 0;
    ll_batch_t b;
    int64_t last = 0;
    while (ll_dq_next(&q2, &b)) { n++; last = b.seq; }
    TEST_ASSERT_EQUAL_INT(11, n);
    TEST_ASSERT_TRUE(last == 11);
    ll_dq_ack(&q2, 11);
    ll_dq_flush(&q2);
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    TEST_ASSERT_EQUAL_INT(0, system(cmd));
}

void test_vfs_list_fails_for_a_missing_directory(void) {
    ll_vfs_segio_t v;
    ll_seg_io_t io = ll_vfs_segio_init(&v, "/proc/definitely/not/here");
    uint32_t ids[4];
    size_t n;
    TEST_ASSERT_FALSE(io.list(io.ctx, ids, 4, &n));
    TEST_ASSERT_FALSE(ll_dq_open(&dq, io, SEG_BYTES, 4));
}

/* ---------- with a session ---------- */

static ll_outbox_store_t store;

static void session_with_store(void) {
    init_session();
    store = ll_dq_store(&dq);
    ll_session_set_outbox_store(&session, store);
}

static void establish_store(void) {
    session_with_store();
    ll_session_poll(&session, 0);
    master_hello_ack(true, true, 5, NULL);
    ll_session_poll(&session, 0);
    TEST_ASSERT_EQUAL(LL_ST_ESTABLISHED, ll_session_state(&session));
}

static ll_tag_value_t one(double v) {
    ll_tag_value_t t;
    make_tag(&t, 1, v, "demo.temperature");
    return t;
}

static int64_t delta_seq(int idx) {
    sent_t d = nth(LL_MSG_TAG_DELTA, idx);
    mpack_node_data_t pool[128];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)d.payload, d.len, pool, 128);
    mpack_tree_parse(&tree);
    int64_t seq = mpack_node_i64(mpack_node_array_at(mpack_tree_root(&tree), 2));
    mpack_tree_destroy(&tree);
    return seq;
}

/* Plays the master: acknowledges every TagDelta the node sends, one at a time, and returns the sequences in order. */
static int deliver_all(int64_t *seqs, int max) {
    int n = 0, idle = 0;
    while (n < max && idle < 3) {
        ll_session_poll(&session, 0);
        if (count_type(LL_MSG_TAG_DELTA) > n) {
            int64_t seq = delta_seq(n);
            seqs[n++] = seq;
            master_delta_ack(seq, true, seq + 1, false, 0);
            idle = 0;
        } else {
            idle++;
        }
    }
    return n;
}

void test_session_writes_every_batch_to_the_store_before_queueing(void) {
    open_dq(8);
    establish_store();
    ll_tag_value_t t = one(1.0);
    TEST_ASSERT_TRUE(ll_session_publish(&session, &t, 1));
    TEST_ASSERT_EQUAL_UINT32(1, dq.pending_count);
    TEST_ASSERT_EQUAL_UINT16(1, session.outbox.count);
}

void test_publish_is_refused_when_the_store_cannot_write(void) {
    open_dq(8);
    establish_store();
    mem.fail_append_after = 0;
    ll_tag_value_t t = one(1.0);
    TEST_ASSERT_FALSE(ll_session_publish(&session, &t, 1));
    TEST_ASSERT_NOT_NULL(strstr(last_log, "durable outbox write failed"));
    TEST_ASSERT_EQUAL_UINT16(0, session.outbox.count);
}

void test_backlog_beyond_the_ram_ring_is_delivered_in_order_without_overflow(void) {
    open_dq(32);
    establish_store();
    const int total = LL_OUTBOX_CAPACITY * 3;
    for (int i = 0; i < total; i++) { ll_tag_value_t t = one(i); TEST_ASSERT_TRUE(ll_session_publish(&session, &t, 1)); }
    TEST_ASSERT_FALSE(session.outbox.overflowed);
    TEST_ASSERT_EQUAL_UINT16(LL_OUTBOX_CAPACITY, session.outbox.count);
    TEST_ASSERT_TRUE(session.backlog);
    int64_t seqs[200];
    int n = deliver_all(seqs, 200);
    TEST_ASSERT_EQUAL_INT(total, n);
    for (int i = 0; i < n; i++) TEST_ASSERT_TRUE(seqs[i] == S(1) + i);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, count_type(LL_MSG_TAG_DELTA) - total, "no resync baseline was needed");
    TEST_ASSERT_EQUAL_UINT32(0, dq.pending_count);
}

void test_batches_survive_power_loss_and_are_sent_first_after_reboot(void) {
    open_dq(8);
    establish_store();
    for (int i = 0; i < 5; i++) { ll_tag_value_t t = one(i); TEST_ASSERT_TRUE(ll_session_publish(&session, &t, 1)); }
    /* power loss: RAM is gone, flash (mem, seq_mem) stays */
    memset(&net, 0, sizeof net);
    open_dq(8);
    establish_store();
    TEST_ASSERT_EQUAL_UINT16(5, session.outbox.count);   /* recovered at once */
    forget_sent();
    ll_tag_value_t t = one(99);
    TEST_ASSERT_TRUE(ll_session_publish(&session, &t, 1));
    int64_t seqs[10];
    int n = deliver_all(seqs, 10);
    TEST_ASSERT_EQUAL_INT(6, n);
    for (int i = 0; i < 5; i++) TEST_ASSERT_TRUE_MESSAGE(seqs[i] == S(1) + i, "recovered batches keep their sequences");
    TEST_ASSERT_TRUE_MESSAGE(seqs[5] > S(5), "the sequence is durable: it never goes back");
    sent_t d = nth(LL_MSG_TAG_DELTA, 5);
    mpack_node_data_t pool[128];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)d.payload, d.len, pool, 128);
    mpack_tree_parse(&tree);
    TEST_ASSERT_TRUE(mpack_node_bool(mpack_node_array_at(mpack_tree_root(&tree), 3)));   /* first new batch is a baseline */
    mpack_tree_destroy(&tree);
}

void test_recovered_batch_is_sent_without_a_tag_name(void) {
    open_dq(8);
    establish_store();
    ll_tag_value_t t = one(1.0);
    ll_session_publish(&session, &t, 1);
    memset(&net, 0, sizeof net);
    open_dq(8);
    establish_store();
    poll_n(1);
    sent_t d = nth(LL_MSG_TAG_DELTA, 0);
    mpack_node_data_t pool[128];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)d.payload, d.len, pool, 128);
    mpack_tree_parse(&tree);
    mpack_node_t item = mpack_node_array_at(mpack_node_array_at(mpack_tree_root(&tree), 0), 0);
    TEST_ASSERT_TRUE(mpack_node_is_nil(mpack_node_array_at(item, 5)));
    mpack_tree_destroy(&tree);
}

void test_power_loss_in_the_middle_of_a_publish_keeps_the_earlier_batches(void) {
    open_dq(8);
    establish_store();
    for (int i = 0; i < 3; i++) { ll_tag_value_t t = one(i); ll_session_publish(&session, &t, 1); }
    mem.fail_append_after = 11;
    ll_tag_value_t t = one(7);
    TEST_ASSERT_FALSE(ll_session_publish(&session, &t, 1));
    memset(&net, 0, sizeof net);
    open_dq(8);
    establish_store();
    TEST_ASSERT_EQUAL_UINT16(3, session.outbox.count);
}

void test_resync_baseline_clears_the_store_including_the_backlog(void) {
    open_dq(32);
    establish_store();
    const int total = LL_OUTBOX_CAPACITY + 10;
    for (int i = 0; i < total; i++) { ll_tag_value_t t = one(i); ll_session_publish(&session, &t, 1); }
    poll_n(1);
    TEST_ASSERT_TRUE(session.backlog);
    forget_sent();
    master_delta_ack(S(1), false, 1000000, false, 0);   /* the master expects something older: gap */
    poll_n(1);
    sent_t d = nth(LL_MSG_TAG_DELTA, 0);
    mpack_node_data_t pool[128];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)d.payload, d.len, pool, 128);
    mpack_tree_parse(&tree);
    mpack_node_t root = mpack_tree_root(&tree);
    TEST_ASSERT_TRUE(mpack_node_bool(mpack_node_array_at(root, 3)));
    TEST_ASSERT_TRUE_MESSAGE(mpack_node_i64(mpack_node_array_at(root, 2)) == S(total), "baseline sits at the newest stored sequence");
    mpack_tree_destroy(&tree);
    master_delta_ack(S(total), true, S(total) + 1, false, 0);
    poll_n(1);
    TEST_ASSERT_EQUAL_UINT16(0, session.outbox.count);
    TEST_ASSERT_EQUAL_UINT32(0, dq.pending_count);
    open_dq(32);
    ll_batch_t b;
    TEST_ASSERT_FALSE(ll_dq_next(&dq, &b));
}

void test_events_survive_power_loss_with_their_batch(void) {
    open_dq(8);
    CFG.features = LL_FEAT_EVENTS;
    init_session();
    store = ll_dq_store(&dq);
    ll_session_set_outbox_store(&session, store);
    ll_session_poll(&session, 0);
    master_hello_ack_caps(true, 5, NULL, (const char *[]){"caps-v1", "events-v1"}, 2, NULL, 0);
    ll_session_poll(&session, 0);
    ll_event_t e;
    memset(&e, 0, sizeof e);
    e.event_id[0] = 5;
    e.severity = 900;
    e.active = true;
    snprintf(e.message, sizeof e.message, "Smoke detected");
    TEST_ASSERT_TRUE(ll_session_publish_event(&session, &e));
    poll_n(1);
    memset(&net, 0, sizeof net);
    open_dq(8);
    ll_batch_t b;
    TEST_ASSERT_TRUE(ll_dq_next(&dq, &b));
    TEST_ASSERT_EQUAL_UINT8(1, b.event_count);
    TEST_ASSERT_EQUAL_STRING("Smoke detected", b.events[0].message);
}

void test_stop_flushes_acknowledgement_progress(void) {
    open_dq(8);
    establish_store();
    for (int i = 0; i < 3; i++) { ll_tag_value_t t = one(i); ll_session_publish(&session, &t, 1); }
    int64_t seqs[4];
    deliver_all(seqs, 3);
    poll_n(1);   /* processes the last acknowledgement */
    ll_session_stop(&session, NULL);
    open_dq(8);
    ll_batch_t b;
    TEST_ASSERT_FALSE_MESSAGE(ll_dq_next(&dq, &b), "acknowledged batches are not sent again after a planned stop");
}

void test_heartbeat_reports_the_store_backlog(void) {
    open_dq(32);
    establish_store();
    for (int i = 0; i < LL_OUTBOX_CAPACITY + 8; i++) { ll_tag_value_t t = one(i); ll_session_publish(&session, &t, 1); }
    forget_sent();
    mono += 5000;
    poll_n(1);
    sent_t h = nth(LL_MSG_HEARTBEAT, 0);
    mpack_node_data_t pool[32];
    mpack_tree_t tree;
    mpack_tree_init_pool(&tree, (const char *)h.payload, h.len, pool, 32);
    mpack_tree_parse(&tree);
    TEST_ASSERT_EQUAL_INT64(LL_OUTBOX_CAPACITY + 8, mpack_node_i64(mpack_node_array_at(mpack_tree_root(&tree), 4)));
    mpack_tree_destroy(&tree);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_batch_roundtrip_keeps_every_field_except_the_name);
    RUN_TEST(test_batch_with_null_value_and_no_items);
    RUN_TEST(test_recovery_returns_every_batch_in_order);
    RUN_TEST(test_recovery_of_an_empty_store);
    RUN_TEST(test_acknowledged_batches_are_not_replayed_after_a_flush);
    RUN_TEST(test_acks_without_marker_replay_as_duplicates);
    RUN_TEST(test_a_marker_is_written_after_enough_acknowledgements);
    RUN_TEST(test_fully_acknowledged_segments_are_deleted);
    RUN_TEST(test_acknowledging_everything_empties_the_queue);
    RUN_TEST(test_power_loss_at_every_byte_of_the_last_record_loses_only_that_record);
    RUN_TEST(test_appends_after_recovery_are_not_hidden_behind_a_torn_tail);
    RUN_TEST(test_corrupt_byte_in_the_middle_stops_reading_that_segment);
    RUN_TEST(test_corruption_in_one_segment_does_not_lose_the_next_segments);
    RUN_TEST(test_append_failure_in_the_middle_of_a_write_is_reported_and_isolated);
    RUN_TEST(test_garbage_segment_is_removed);
    RUN_TEST(test_a_record_with_an_impossible_length_is_rejected);
    RUN_TEST(test_full_store_drops_the_oldest_segment_and_counts_it);
    RUN_TEST(test_dropped_batches_that_were_acknowledged_are_not_counted);
    RUN_TEST(test_size_stays_within_the_configured_bound);
    RUN_TEST(test_read_cursor_survives_the_oldest_segment_being_dropped);
    RUN_TEST(test_vfs_segio_survives_a_restart_and_a_truncated_file);
    RUN_TEST(test_vfs_list_fails_for_a_missing_directory);
    RUN_TEST(test_session_writes_every_batch_to_the_store_before_queueing);
    RUN_TEST(test_publish_is_refused_when_the_store_cannot_write);
    RUN_TEST(test_backlog_beyond_the_ram_ring_is_delivered_in_order_without_overflow);
    RUN_TEST(test_batches_survive_power_loss_and_are_sent_first_after_reboot);
    RUN_TEST(test_recovered_batch_is_sent_without_a_tag_name);
    RUN_TEST(test_power_loss_in_the_middle_of_a_publish_keeps_the_earlier_batches);
    RUN_TEST(test_resync_baseline_clears_the_store_including_the_backlog);
    RUN_TEST(test_events_survive_power_loss_with_their_batch);
    RUN_TEST(test_stop_flushes_acknowledgement_progress);
    RUN_TEST(test_heartbeat_reports_the_store_backlog);
    return UNITY_END();
}
