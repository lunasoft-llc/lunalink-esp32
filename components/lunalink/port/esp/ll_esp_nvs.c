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

/* ---------- write command results ---------- */

static int cmd_read(cmd_slot_t *slots)
{
    memset(slots, 0, sizeof(cmd_slot_t) * CMD_SLOTS);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return 0;
    size_t size = sizeof(cmd_slot_t) * CMD_SLOTS;
    esp_err_t err = nvs_get_blob(h, "cmds", slots, &size);
    nvs_close(h);
    if (err != ESP_OK) return 0;
    int n = 0;
    while (n < CMD_SLOTS && slots[n].id[0] != '\0') n++;
    return n;
}

static bool cmd_find(void *ctx, const char *id, uint8_t *status)
{
    (void)ctx;
    cmd_slot_t slots[CMD_SLOTS];
    int n = cmd_read(slots);
    for (int i = 0; i < n; i++)
        if (strcmp(slots[i].id, id) == 0) { *status = slots[i].status; return true; }
    return false;
}

static bool cmd_put(void *ctx, const char *id, uint8_t status)
{
    (void)ctx;
    cmd_slot_t slots[CMD_SLOTS];
    int n = cmd_read(slots), found = -1;
    for (int i = 0; i < n; i++) if (strcmp(slots[i].id, id) == 0) found = i;
    if (found < 0) {
        if (n == CMD_SLOTS) {
            memmove(slots, slots + 1, sizeof(cmd_slot_t) * (CMD_SLOTS - 1));
            memset(&slots[CMD_SLOTS - 1], 0, sizeof(cmd_slot_t));
            n--;
        }
        found = n;
        strncpy(slots[found].id, id, sizeof slots[found].id - 1);
    }
    slots[found].status = status;

    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_blob(h, "cmds", slots, sizeof slots) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

ll_cmd_store_t ll_esp_cmd_store(void)
{
    return (ll_cmd_store_t){cmd_find, cmd_put, NULL};
}
