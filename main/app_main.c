/*
 * LunaLink ESP32 demo node: Wi-Fi, SNTP, and one task that runs the LunaLink session and publishes
 * the three demo tags every second. Configure with `idf.py menuconfig` -> "LunaLink demo".
 */
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "nvs_flash.h"
#include "demo_tags.h"
#include "ll_esp_port.h"
#include "lunalink/ll_session.h"

static const char *TAG = "lunalink";
static EventGroupHandle_t s_wifi_events;
#define WIFI_CONNECTED_BIT BIT0

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_wifi_events, WIFI_CONNECTED_BIT);
        ESP_LOGW(TAG, "Wi-Fi disconnected, reconnecting");
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "Wi-Fi connected, IP " IPSTR, IP2STR(&e->ip_info.ip));
        xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
    }
}

static void wifi_start(void)
{
    s_wifi_events = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi_event, NULL));
    wifi_config_t cfg = {0};
    strncpy((char *)cfg.sta.ssid, CONFIG_LL_WIFI_SSID, sizeof cfg.sta.ssid - 1);
    strncpy((char *)cfg.sta.password, CONFIG_LL_WIFI_PASSWORD, sizeof cfg.sta.password - 1);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    xEventGroupWaitBits(s_wifi_events, WIFI_CONNECTED_BIT, pdFALSE, pdTRUE, portMAX_DELAY);
}

static void log_line(void *ctx, const char *msg)
{
    (void)ctx;
    ESP_LOGI(TAG, "%s", msg);
}

/* The setpoint survives reboots: stored as the raw bits of the double in NVS "demo"/"setpoint". */
static void setpoint_save(double v)
{
    nvs_handle_t h;
    uint64_t bits;
    memcpy(&bits, &v, sizeof bits);
    if (nvs_open("demo", NVS_READWRITE, &h) != ESP_OK) return;
    if (nvs_set_u64(h, "setpoint", bits) != ESP_OK || nvs_commit(h) != ESP_OK)
        ESP_LOGW(TAG, "could not save setpoint");
    nvs_close(h);
}

static void setpoint_restore(void)
{
    nvs_handle_t h;
    uint64_t bits;
    double v;
    if (nvs_open("demo", NVS_READONLY, &h) != ESP_OK) return;
    esp_err_t err = nvs_get_u64(h, "setpoint", &bits);
    nvs_close(h);
    if (err != ESP_OK) return;
    memcpy(&v, &bits, sizeof v);
    if (demo_restore_setpoint(v)) ESP_LOGI(TAG, "Setpoint restored from NVS: %.1f C", v);
    else ESP_LOGW(TAG, "Ignoring invalid setpoint in NVS");
}

static void led_init(void)
{
    gpio_reset_pin(CONFIG_LL_LED_GPIO);
    gpio_set_direction(CONFIG_LL_LED_GPIO, GPIO_MODE_OUTPUT);
}

static void led_update(void)
{
    gpio_set_level(CONFIG_LL_LED_GPIO, demo_led_on() ? 1 : 0);
}

static uint8_t write_and_log(void *ctx, const ll_write_cmd_t *cmd)
{
    uint8_t status = demo_write(ctx, cmd);
    if (status == LL_WRITE_SUCCEEDED) {
        setpoint_save(demo_setpoint());
        led_update();
        ESP_LOGI(TAG, "Setpoint changed by master to %.1f C (command %.8s)", demo_setpoint(), cmd->command_id);
    } else
        ESP_LOGW(TAG, "Write rejected (command %.8s)", cmd->command_id);
    return status;
}

static void lunalink_task(void *arg)
{
    (void)arg;
    static ll_session_t session; /* about 17 KB, kept off the task stack */
    ll_clock_t clock = ll_esp_clock();
    demo_init(esp_random());
    setpoint_restore();
    led_init();
    led_update();

    ll_config_t cfg = {
        .host = CONFIG_LL_MASTER_HOST,
        .port = CONFIG_LL_MASTER_PORT,
        .node_id = CONFIG_LL_NODE_ID,
        .node_name = "ESP32 Demo Node",
        .auth_token = CONFIG_LL_AUTH_TOKEN,
        .version = "0.1.0",
        .max_payload = 1024,
        .ack_timeout_ms = 5000,
    };
    ll_session_init(&session, &cfg, ll_esp_transport(), clock, ll_esp_seq_store(), ll_esp_cmd_store(),
                    (ll_callbacks_t){demo_snapshot, write_and_log, log_line, NULL});

    uint32_t next_publish = clock.mono_ms(NULL);
    bool clock_reported = false;
    for (;;) {
        ll_session_poll(&session, 50);
        ll_state_t st = ll_session_state(&session);
        /* poll only blocks while a socket is open; otherwise yield so the idle task can feed the watchdog */
        if (st == LL_ST_DISCONNECTED || st == LL_ST_BACKOFF) vTaskDelay(pdMS_TO_TICKS(50));
        uint32_t now = clock.mono_ms(NULL);
        if ((int32_t)(now - next_publish) < 0) continue;
        next_publish = now + 1000;

        int64_t unix_ms = clock.unix_ms(NULL);
        if (unix_ms < LL_MIN_VALID_UNIX_MS) continue; /* wait for SNTP; never publish 1970 timestamps */
        if (!clock_reported) { ESP_LOGI(TAG, "Clock set by SNTP, publishing"); clock_reported = true; }
        ll_tag_value_t values[DEMO_TAG_COUNT];
        size_t n = demo_sample(unix_ms, values);
        if (!ll_session_publish(&session, values, n)) ESP_LOGW(TAG, "publish refused");
    }
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* Erasing NVS forgets the sequence mark; the session then seeds NodeSequence from the SNTP clock,
         * which stays above anything this node sent before (PROTOCOL.md 8.6). */
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    wifi_start();
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    ESP_ERROR_CHECK(esp_netif_sntp_init(&sntp));

    xTaskCreate(lunalink_task, "lunalink", 8192, NULL, 5, NULL);
}
