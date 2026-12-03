/*
 * ll_flash_store over a RAM model of NOR flash: erase sets bytes to 0xFF, programming only clears bits and is
 * checked to hit erased bytes only (so a write over data is a test failure), and a fault can be injected at any
 * erase or program call, leaving a torn write behind (power loss).
 */
#include <stdio.h>
#include <string.h>
#include "ll_flash_store.h"
#include "unity.h"

#define SECTOR 2048u
#define BASE 0x08008000u

static uint8_t flash[2 * SECTOR];
static uint8_t unit;
static int ops;                 /* erase and program calls so far */
static int fault_at;            /* the call with this number fails, 0 = never */
static bool dead;               /* after a fault every call fails until the "reboot" */
static int overwrites;          /* programming bytes that were not erased */

static bool f_read(void *c, uint32_t addr, uint8_t *buf, size_t len)
{
    (void)c;
    if (addr < BASE || addr + len > BASE + sizeof flash) return false;
    memcpy(buf, flash + (addr - BASE), len);
    return true;
}

static bool f_erase(void *c, uint32_t addr)
{
    (void)c;
    if (dead) return false;
    if (addr != BASE && addr != BASE + SECTOR) return false;
    if (fault_at && ++ops == fault_at) {   /* power lost while erasing: half erased, half garbage */
        memset(flash + (addr - BASE), 0xFF, SECTOR / 2);
        memset(flash + (addr - BASE) + SECTOR / 2, 0x5A, SECTOR / 2);
        dead = true;
        return false;
    }
    if (!fault_at) ops++;
    memset(flash + (addr - BASE), 0xFF, SECTOR);
    return true;
}

static bool f_program(void *c, uint32_t addr, const uint8_t *data, size_t len)
{
    (void)c;
    if (dead) return false;
    if (addr < BASE || addr + len > BASE + sizeof flash) return false;
    if (addr % unit || len % unit) return false;   /* a real MCU faults here */
    size_t n = len;
    bool fault = fault_at && ++ops == fault_at;
    if (!fault_at) ops++;
    if (fault) n = len / 2;   /* torn: only the first part reached the cells */
    for (size_t i = 0; i < n; i++) {
        uint8_t *p = flash + (addr - BASE) + i;
        if (*p != 0xFF) overwrites++;
        *p &= data[i];
    }
    if (fault) { dead = true; return false; }
    return true;
}

static ll_flash_io_t io(void)
{
    return (ll_flash_io_t){.read = f_read, .erase = f_erase, .program = f_program, .ctx = NULL,
                           .sector_addr = {BASE, BASE + SECTOR}, .sector_size = SECTOR, .program_unit = unit};
}

static ll_flash_store_t st;

static void blank(uint8_t program_unit)
{
    memset(flash, 0xFF, sizeof flash);
    unit = program_unit;
    ops = 0;
    fault_at = 0;
    dead = false;
    overwrites = 0;
}

void setUp(void) { blank(8); }
void tearDown(void) {}

static void reopen(void)
{
    dead = false;
    fault_at = 0;
    TEST_ASSERT_TRUE(ll_flash_store_open(&st, io()));
}

void test_fresh_flash_is_formatted_and_empty(void)
{
    TEST_ASSERT_TRUE(ll_flash_store_open(&st, io()));
    uint64_t v;
    ll_seq_store_t s = ll_flash_store_seq(&st);
    TEST_ASSERT_FALSE(s.load(s.ctx, &v));
    ll_cmd_store_t c = ll_flash_store_cmds(&st);
    uint8_t status;
    TEST_ASSERT_FALSE(c.find(c.ctx, "nothing", &status));
}

void test_seq_survives_reopen(void)
{
    TEST_ASSERT_TRUE(ll_flash_store_open(&st, io()));
    ll_seq_store_t s = ll_flash_store_seq(&st);
    TEST_ASSERT_TRUE(s.save(s.ctx, 1767225600123ULL));
    TEST_ASSERT_TRUE(s.save(s.ctx, 1767225601999ULL));
    reopen();
    uint64_t v = 0;
    s = ll_flash_store_seq(&st);
    TEST_ASSERT_TRUE(s.load(s.ctx, &v));
    TEST_ASSERT_TRUE(v == 1767225601999ULL);
    TEST_ASSERT_EQUAL_INT(0, overwrites);
}

void test_commands_survive_reopen_and_keep_status(void)
{
    TEST_ASSERT_TRUE(ll_flash_store_open(&st, io()));
    ll_cmd_store_t c = ll_flash_store_cmds(&st);
    TEST_ASSERT_TRUE(c.put(c.ctx, "cmd-a", 1));
    TEST_ASSERT_TRUE(c.put(c.ctx, "cmd-b", 2));
    TEST_ASSERT_TRUE(c.put(c.ctx, "cmd-a", 2));   /* the result of a command changes: same slot, new status */
    reopen();
    c = ll_flash_store_cmds(&st);
    uint8_t status = 0;
    TEST_ASSERT_TRUE(c.find(c.ctx, "cmd-a", &status));
    TEST_ASSERT_EQUAL_UINT8(2, status);
    TEST_ASSERT_TRUE(c.find(c.ctx, "cmd-b", &status));
    TEST_ASSERT_EQUAL_UINT8(2, status);
    TEST_ASSERT_FALSE(c.find(c.ctx, "cmd-c", &status));
}

void test_oldest_command_is_evicted_after_sixteen(void)
{
    TEST_ASSERT_TRUE(ll_flash_store_open(&st, io()));
    ll_cmd_store_t c = ll_flash_store_cmds(&st);
    char id[16];
    for (int i = 0; i < 20; i++) {
        snprintf(id, sizeof id, "cmd-%d", i);
        TEST_ASSERT_TRUE(c.put(c.ctx, id, 1));
    }
    reopen();
    c = ll_flash_store_cmds(&st);
    uint8_t status;
    for (int i = 0; i < 20; i++) {
        snprintf(id, sizeof id, "cmd-%d", i);
        TEST_ASSERT_EQUAL_INT_MESSAGE(i >= 4, c.find(c.ctx, id, &status), id);
    }
}

void test_long_runs_compact_many_times_without_losing_state(void)
{
    TEST_ASSERT_TRUE(ll_flash_store_open(&st, io()));
    ll_seq_store_t s = ll_flash_store_seq(&st);
    ll_cmd_store_t c = ll_flash_store_cmds(&st);
    char id[16];
    for (int i = 0; i < 3000; i++) {
        TEST_ASSERT_TRUE(s.save(s.ctx, 1000000ULL + (uint64_t)i));
        if (i % 7 == 0) {
            snprintf(id, sizeof id, "c%d", i);
            TEST_ASSERT_TRUE(c.put(c.ctx, id, 1));
        }
    }
    TEST_ASSERT_TRUE(st.generation > 10);   /* many compactions happened */
    reopen();
    uint64_t v;
    s = ll_flash_store_seq(&st);
    c = ll_flash_store_cmds(&st);
    TEST_ASSERT_TRUE(s.load(s.ctx, &v));
    TEST_ASSERT_TRUE(v == 1000000ULL + 2999);
    uint8_t status;
    TEST_ASSERT_TRUE(c.find(c.ctx, "c2996", &status));   /* the newest */
    TEST_ASSERT_FALSE(c.find(c.ctx, "c0", &status));     /* long evicted */
    TEST_ASSERT_EQUAL_INT(0, overwrites);
}

void test_invalid_configuration_is_rejected(void)
{
    ll_flash_io_t bad = io();
    bad.program_unit = 3;
    TEST_ASSERT_FALSE(ll_flash_store_open(&st, bad));
    bad = io();
    bad.program_unit = 64;
    TEST_ASSERT_FALSE(ll_flash_store_open(&st, bad));
    bad = io();
    bad.sector_size = 512;
    TEST_ASSERT_FALSE(ll_flash_store_open(&st, bad));
    bad = io();
    bad.sector_addr[1] = bad.sector_addr[0];
    TEST_ASSERT_FALSE(ll_flash_store_open(&st, bad));
    bad = io();
    bad.erase = NULL;
    TEST_ASSERT_FALSE(ll_flash_store_open(&st, bad));
}

void test_damaged_record_is_flagged_and_store_keeps_working(void)
{
    TEST_ASSERT_TRUE(ll_flash_store_open(&st, io()));
    ll_seq_store_t s = ll_flash_store_seq(&st);
    TEST_ASSERT_TRUE(s.save(s.ctx, 111));
    TEST_ASSERT_TRUE(s.save(s.ctx, 222));
    TEST_ASSERT_TRUE(s.save(s.ctx, 333));
    /* unit 8: header 16 bytes, each seq record 16 bytes; a bit flips inside the second record's payload */
    flash[(st.active * SECTOR) + 16 + 16 + 6] ^= 0x01;
    reopen();
    TEST_ASSERT_EQUAL_UINT32(1, st.corrupt_records);
    s = ll_flash_store_seq(&st);
    uint64_t v;
    TEST_ASSERT_TRUE(s.load(s.ctx, &v));   /* the records before the damage survive */
    TEST_ASSERT_TRUE(v == 111);
    TEST_ASSERT_TRUE(s.save(s.ctx, 444));  /* the sector is retired, the state moves on */
    reopen();
    s = ll_flash_store_seq(&st);
    TEST_ASSERT_TRUE(s.load(s.ctx, &v));
    TEST_ASSERT_TRUE(v == 444);
    TEST_ASSERT_EQUAL_UINT32(0, st.corrupt_records);
}

/* ---------- power loss at every erase and program call ---------- */

typedef struct {
    uint64_t acked_hwm;      /* last value whose save returned true */
    uint64_t attempted_hwm;  /* last value that was handed to save */
    int acked_cmds[200];     /* index of commands whose put returned true */
    int acked_count;
    int attempted_cmd;       /* index of the command being written when power failed, -1 if none */
} progress_t;

static void workload(progress_t *p, int steps)
{
    ll_seq_store_t s = ll_flash_store_seq(&st);
    ll_cmd_store_t c = ll_flash_store_cmds(&st);
    char id[24];
    p->attempted_cmd = -1;
    for (int i = 0; i < steps; i++) {
        if (i % 3 == 0) {
            p->attempted_hwm = 5000ULL + (uint64_t)i;
            if (s.save(s.ctx, p->attempted_hwm)) p->acked_hwm = p->attempted_hwm;
            else return;
        } else {
            snprintf(id, sizeof id, "command-%d", i);
            p->attempted_cmd = i;
            if (c.put(c.ctx, id, (uint8_t)(1 + i % 2))) p->acked_cmds[p->acked_count++] = i;
            else return;
            p->attempted_cmd = -1;
        }
    }
}

static void check_after_power_loss(const progress_t *p, int fault, uint8_t program_unit)
{
    char msg[96];
    snprintf(msg, sizeof msg, "unit %u, power lost at call %d", program_unit, fault);
    reopen();
    uint64_t v = 0;
    ll_seq_store_t s = ll_flash_store_seq(&st);
    bool has = s.load(s.ctx, &v);
    if (p->acked_hwm) {
        TEST_ASSERT_TRUE_MESSAGE(has, msg);
        TEST_ASSERT_TRUE_MESSAGE(v >= p->acked_hwm, msg);        /* never goes back behind an acknowledged save */
        TEST_ASSERT_TRUE_MESSAGE(v <= p->attempted_hwm, msg);    /* and never invents a value */
    } else if (has) {
        TEST_ASSERT_TRUE_MESSAGE(v <= p->attempted_hwm, msg);
    }
    ll_cmd_store_t c = ll_flash_store_cmds(&st);
    uint8_t status;
    char id[24];
    int checked = 0;
    for (int k = p->acked_count - 1; k >= 0 && checked < LL_FLASH_CMD_SLOTS - 1; k--, checked++) {
        int i = p->acked_cmds[k];
        snprintf(id, sizeof id, "command-%d", i);
        TEST_ASSERT_TRUE_MESSAGE(c.find(c.ctx, id, &status), msg);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE((uint8_t)(1 + i % 2), status, msg);
    }
    /* the store is usable again */
    TEST_ASSERT_TRUE_MESSAGE(s.save(s.ctx, 9000000ULL), msg);
    TEST_ASSERT_TRUE_MESSAGE(c.put(c.ctx, "after-reboot", 1), msg);
    reopen();
    s = ll_flash_store_seq(&st);
    c = ll_flash_store_cmds(&st);
    TEST_ASSERT_TRUE_MESSAGE(s.load(s.ctx, &v) && v == 9000000ULL, msg);
    TEST_ASSERT_TRUE_MESSAGE(c.find(c.ctx, "after-reboot", &status), msg);
}

static void power_loss_sweep(uint8_t program_unit)
{
    const int steps = 150;
    /* first run: count the flash calls of the whole workload */
    blank(program_unit);
    TEST_ASSERT_TRUE(ll_flash_store_open(&st, io()));
    int base_ops = ops;
    fault_at = 0;
    static progress_t full;
    memset(&full, 0, sizeof full);
    workload(&full, steps);
    int total = ops;
    TEST_ASSERT_TRUE(total > base_ops + 20);
    TEST_ASSERT_EQUAL_INT(0, overwrites);

    int sweeps = 0;
    for (int fault = 1; fault <= total + 1; fault++) {
        blank(program_unit);
        fault_at = fault;   /* counts from the very first format */
        static progress_t p;
        memset(&p, 0, sizeof p);
        bool opened = ll_flash_store_open(&st, io());
        if (opened) workload(&p, steps);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, overwrites, "programmed over data");
        if (!opened) { /* power lost while formatting: the next boot formats again */
            reopen();
            continue;
        }
        check_after_power_loss(&p, fault, program_unit);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, overwrites, "programmed over data after recovery");
        sweeps++;
    }
    TEST_ASSERT_TRUE(sweeps > 100);
}

void test_power_loss_at_every_call_program_unit_1(void) { power_loss_sweep(1); }
void test_power_loss_at_every_call_program_unit_4(void) { power_loss_sweep(4); }
void test_power_loss_at_every_call_program_unit_8(void) { power_loss_sweep(8); }
void test_power_loss_at_every_call_program_unit_16(void) { power_loss_sweep(16); }
void test_power_loss_at_every_call_program_unit_32(void) { power_loss_sweep(32); }

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_fresh_flash_is_formatted_and_empty);
    RUN_TEST(test_seq_survives_reopen);
    RUN_TEST(test_commands_survive_reopen_and_keep_status);
    RUN_TEST(test_oldest_command_is_evicted_after_sixteen);
    RUN_TEST(test_long_runs_compact_many_times_without_losing_state);
    RUN_TEST(test_invalid_configuration_is_rejected);
    RUN_TEST(test_damaged_record_is_flagged_and_store_keeps_working);
    RUN_TEST(test_power_loss_at_every_call_program_unit_1);
    RUN_TEST(test_power_loss_at_every_call_program_unit_4);
    RUN_TEST(test_power_loss_at_every_call_program_unit_8);
    RUN_TEST(test_power_loss_at_every_call_program_unit_16);
    RUN_TEST(test_power_loss_at_every_call_program_unit_32);
    return UNITY_END();
}
