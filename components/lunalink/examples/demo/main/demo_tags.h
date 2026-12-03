#ifndef DEMO_TAGS_H
#define DEMO_TAGS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lunalink/ll_msg.h"

/*
 * The demo process, shared by the ESP32 firmware and the host build. Tag IDs and names match
 * lunalink-examples/src/Shared/DemoTags.cs, so the Windows Master example shows this node as is.
 * Temperature stays within +/-0.8 of the setpoint; the setpoint is the only writable tag (0..100).
 */

#define DEMO_TAG_COUNT 3
#define DEMO_SETPOINT_MIN 0.0
#define DEMO_SETPOINT_MAX 100.0
#define DEMO_DEFAULT_SETPOINT 24.0
#define DEMO_LED_THRESHOLD 30.0   /* the board LED lights while the setpoint is above this */

void demo_init(uint32_t seed);

/** Fills out[0..2] with fresh temperature, pressure and setpoint values stamped now_ms. */
size_t demo_sample(int64_t now_ms, ll_tag_value_t out[DEMO_TAG_COUNT]);

/** ll_callbacks_t.snapshot: the last sampled values. */
size_t demo_snapshot(void *ctx, ll_tag_value_t *out, size_t cap);

/** ll_feature_callbacks_t.tag_info (browse-v1): the three tags with unit, range, path and writable flag. */
bool demo_tag_info(void *ctx, size_t index, ll_tag_info_t *out);

/** ll_callbacks_t.write: accepts only the setpoint within range. */
uint8_t demo_write(void *ctx, const ll_write_cmd_t *cmd);

/** Applies a setpoint saved before a reboot. Rejects NaN and out-of-range values (corrupt storage). */
bool demo_restore_setpoint(double v);

/** True while the setpoint is above DEMO_LED_THRESHOLD. */
bool demo_led_on(void);

double demo_setpoint(void);
unsigned demo_write_count(void);

#endif
