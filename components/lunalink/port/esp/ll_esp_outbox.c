#include <stdio.h>
#include "esp_littlefs.h"
#include "esp_log.h"
#include "ll_esp_port.h"
#include "ll_vfs_segio.h"

static const char *TAG = "lunalink";

static ll_dq_t s_dq;
static ll_vfs_segio_t s_io;

bool ll_esp_outbox_init(const ll_esp_outbox_config_t *cfg, ll_outbox_store_t *out)
{
    const char *base = cfg && cfg->base_path ? cfg->base_path : "/lunalink";
    esp_vfs_littlefs_conf_t conf = {
        .base_path = base,
        .partition_label = cfg && cfg->partition_label ? cfg->partition_label : "lunalink",
        .format_if_mount_failed = cfg ? cfg->format_if_mount_failed : true,
        .dont_mount = false,
    };
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) { /* INVALID_STATE: already mounted */
        ESP_LOGE(TAG, "LittleFS mount failed (%s)", esp_err_to_name(err));
        return false;
    }
    char dir[64];
    snprintf(dir, sizeof dir, "%s/outbox", base);
    uint32_t segment_bytes = cfg && cfg->segment_bytes ? cfg->segment_bytes : 8192;
    uint8_t max_segments = cfg && cfg->max_segments ? cfg->max_segments : 16;
    if (!ll_dq_open(&s_dq, ll_vfs_segio_init(&s_io, dir), segment_bytes, max_segments)) {
        ESP_LOGE(TAG, "durable outbox recovery failed");
        return false;
    }
    ESP_LOGI(TAG, "durable outbox: %u batches recovered, %u damaged records skipped", (unsigned)s_dq.recovered_count,
             (unsigned)s_dq.corrupt_count);
    *out = ll_dq_store(&s_dq);
    return true;
}
