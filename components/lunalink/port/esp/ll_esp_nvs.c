#include <stdio.h>
#include <string.h>
#include "nvs.h"
#include "ll_esp_port.h"

#define NS "lunalink"
#define CMD_SLOTS 16

typedef struct {
    char id[40];
    uint8_t status;
} cmd_slot_t;

/* ---------- sequence high-water mark ---------- */

static bool seq_load(void *ctx, uint64_t *hwm)
{
    (void)ctx;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    esp_err_t err = nvs_get_u64(h, "hwm", hwm);
    nvs_close(h);
    return err == ESP_OK;
}

static bool seq_save(void *ctx, uint64_t hwm)
{
    (void)ctx;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_u64(h, "hwm", hwm) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

ll_seq_store_t ll_esp_seq_store(void)
{
    return (ll_seq_store_t){seq_load, seq_save, NULL};
}

/* ---------- write command results ----------
 * One small blob per slot ("c0".."c15") plus a rotating index ("cnext"). Recording a command or its
 * result rewrites only its own 41-byte slot (3 NVS entries), not the whole table, to limit flash wear.
 */

static void slot_key(int i, char key[4]) { snprintf(key, 4, "c%d", i); }

static bool slot_read(nvs_handle_t h, int i, cmd_slot_t *slot)
{
    char key[4];
    slot_key(i, key);
    size_t size = sizeof *slot;
    return nvs_get_blob(h, key, slot, &size) == ESP_OK && size == sizeof *slot;
}

static int slot_find(nvs_handle_t h, const char *id, cmd_slot_t *slot)
{
    for (int i = 0; i < CMD_SLOTS; i++)
        if (slot_read(h, i, slot) && strncmp(slot->id, id, sizeof slot->id) == 0) return i;
    return -1;
}

static bool cmd_find(void *ctx, const char *id, uint8_t *status)
{
    (void)ctx;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    cmd_slot_t slot;
    int i = slot_find(h, id, &slot);
    nvs_close(h);
    if (i < 0) return false;
    *status = slot.status;
    return true;
}

static bool cmd_put(void *ctx, const char *id, uint8_t status)
{
    (void)ctx;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    cmd_slot_t slot;
    int i = slot_find(h, id, &slot);
    bool ok = true;
    if (i < 0) {
        uint8_t next = 0;
        if (nvs_get_u8(h, "cnext", &next) != ESP_OK || next >= CMD_SLOTS) next = 0;
        i = next;
        memset(&slot, 0, sizeof slot);
        strncpy(slot.id, id, sizeof slot.id - 1);
        ok = nvs_set_u8(h, "cnext", (uint8_t)((next + 1) % CMD_SLOTS)) == ESP_OK;
    }
    slot.status = status;
    char key[4];
    slot_key(i, key);
    ok = ok && nvs_set_blob(h, key, &slot, sizeof slot) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

ll_cmd_store_t ll_esp_cmd_store(void)
{
    return (ll_cmd_store_t){cmd_find, cmd_put, NULL};
}
