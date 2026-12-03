#include <stdio.h>
#include <string.h>
#include "demo_tags.h"
#include "lunalink/ll_guid.h"
#include "lunalink/ll_value.h"

static uint8_t s_ids[DEMO_TAG_COUNT][16];
static const char *const s_names[DEMO_TAG_COUNT] = {"demo.temperature", "demo.pressure", "demo.setpoint"};
static double s_values[DEMO_TAG_COUNT] = {DEMO_DEFAULT_SETPOINT, 2.4, DEMO_DEFAULT_SETPOINT};
static int64_t s_ts;
static uint32_t s_rng = 1;
static unsigned s_writes;

enum { TEMPERATURE, PRESSURE, SETPOINT };

static double random_unit(void)
{
    s_rng = s_rng * 1664525u + 1013904223u; /* LCG, good enough for a simulated process */
    return (double)(s_rng >> 8) / (double)(1u << 24);
}

void demo_init(uint32_t seed)
{
    ll_guid_parse("a82dfaa9-b4aa-46ad-9b41-91a92f976001", s_ids[TEMPERATURE]);
    ll_guid_parse("a82dfaa9-b4aa-46ad-9b41-91a92f976002", s_ids[PRESSURE]);
    ll_guid_parse("a82dfaa9-b4aa-46ad-9b41-91a92f976003", s_ids[SETPOINT]);
    s_rng = seed ? seed : 1;
    s_values[SETPOINT] = DEMO_DEFAULT_SETPOINT;
    s_values[TEMPERATURE] = DEMO_DEFAULT_SETPOINT;
    s_writes = 0;
}

static void fill(ll_tag_value_t *out, int i)
{
    memset(out, 0, sizeof *out);
    memcpy(out->tag_id, s_ids[i], 16);
    out->data_type = LL_DT_FLOAT64;
    ll_value_put_f64(s_values[i], out->value);
    out->value_len = 8;
    out->quality = LL_Q_GOOD;
    out->ts_ms = s_ts;
    out->name = s_names[i];
}

size_t demo_sample(int64_t now_ms, ll_tag_value_t out[DEMO_TAG_COUNT])
{
    s_values[TEMPERATURE] = s_values[SETPOINT] + (random_unit() - 0.5) * 1.6;
    s_values[PRESSURE] = 2.0 + random_unit();
    s_ts = now_ms;
    for (int i = 0; i < DEMO_TAG_COUNT; i++) fill(&out[i], i);
    return DEMO_TAG_COUNT;
}

size_t demo_snapshot(void *ctx, ll_tag_value_t *out, size_t cap)
{
    (void)ctx;
    size_t n = cap < DEMO_TAG_COUNT ? cap : DEMO_TAG_COUNT;
    for (size_t i = 0; i < n; i++) fill(&out[i], (int)i);
    return n;
}

bool demo_tag_info(void *ctx, size_t index, ll_tag_info_t *out)
{
    (void)ctx;
    static const char *const UNITS[DEMO_TAG_COUNT] = {"C", "bar", "C"};
    static const char *const PATHS[DEMO_TAG_COUNT] = {"Demo/Boiler/Temperature", "Demo/Boiler/Pressure", "Demo/Boiler/Setpoint"};
    static const char *const TEXT[DEMO_TAG_COUNT] = {"Boiler water temperature", "Boiler pressure", "Temperature setpoint"};
    if (index >= DEMO_TAG_COUNT) return false;
    memset(out, 0, sizeof *out);
    memcpy(out->tag_id, s_ids[index], 16);
    out->name = s_names[index];
    out->description = TEXT[index];
    out->unit = UNITS[index];
    out->path = PATHS[index];
    snprintf(out->current_value, sizeof out->current_value, "%.1f", s_values[index]);
    out->quality = LL_Q_GOOD;
    out->data_type = LL_DT_FLOAT64;
    out->ts_ms = s_ts;
    out->has_range = true;
    out->range_low = index == PRESSURE ? 0.0 : DEMO_SETPOINT_MIN;
    out->range_high = index == PRESSURE ? 10.0 : DEMO_SETPOINT_MAX;
    out->writable = index == SETPOINT;
    return true;
}

uint8_t demo_write(void *ctx, const ll_write_cmd_t *cmd)
{
    (void)ctx;
    double v;
    if (memcmp(cmd->tag_id, s_ids[SETPOINT], 16) != 0) return LL_WRITE_FAILED;
    if (!ll_value_get_number(cmd->value, cmd->value_len, cmd->data_type, &v)) return LL_WRITE_FAILED;
    if (v < DEMO_SETPOINT_MIN || v > DEMO_SETPOINT_MAX) return LL_WRITE_FAILED;
    s_values[SETPOINT] = v;
    s_writes++;
    return LL_WRITE_SUCCEEDED;
}

double demo_setpoint(void) { return s_values[SETPOINT]; }
unsigned demo_write_count(void) { return s_writes; }

bool demo_restore_setpoint(double v)
{
    if (!(v >= DEMO_SETPOINT_MIN && v <= DEMO_SETPOINT_MAX)) return false; /* also false for NaN */
    s_values[SETPOINT] = v;
    s_values[TEMPERATURE] = v;
    return true;
}

bool demo_led_on(void) { return s_values[SETPOINT] > DEMO_LED_THRESHOLD; }
