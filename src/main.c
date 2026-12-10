#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_wifi.h"
#include "mdns.h"
#include "nvs_flash.h"
#include "camera.h"
#include "light.h"
#include "rover.h"
#include "web.h"

#if !__has_include("secrets.h")
#error "Copy src/secrets.h.example to src/secrets.h and fill in your Wi-Fi network."
#endif
#include "secrets.h"

#define HOSTNAME "catwatcher"
#define VERIFY_TIMEOUT_S 90  // a freshly updated image must reach Wi-Fi within this, or it is rolled back

static const char *TAG = "main";
static EventGroupHandle_t wifi_events;
#define WIFI_CONNECTED BIT0

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(wifi_events, WIFI_CONNECTED);
        const wifi_event_sta_disconnected_t *d = data;
        ESP_LOGW(TAG, "Wi-Fi disconnected (reason %d), retrying", d->reason);
        esp_wifi_connect();  // the motor watchdog stops the wheels meanwhile
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "control panel: http://" IPSTR "/  or  http://" HOSTNAME ".local/", IP2STR(&e->ip_info.ip));
        xEventGroupSetBits(wifi_events, WIFI_CONNECTED);
    }
}

static void wifi_start(void)
{
    wifi_events = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(sta, HOSTNAME);

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, NULL, NULL));

    wifi_config_t wc = {0};
    strlcpy((char *)wc.sta.ssid, WIFI_SSID, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, WIFI_PASS, sizeof(wc.sta.password));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE);  // lower latency for driving and video
    ESP_LOGI(TAG, "connecting to %s", WIFI_SSID);
}

static void mdns_start(void)
{
    if (mdns_init() != ESP_OK) {
        ESP_LOGW(TAG, "mDNS failed to start; use the IP address");
        return;
    }
    mdns_hostname_set(HOSTNAME);
    mdns_instance_name_set("catwatcher rover");
    mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
}

void app_main(void)
{
    // Compiled with an ERROR default level (see sdkconfig.defaults); show INFO again at runtime.
    esp_log_level_set("*", ESP_LOG_INFO);
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    bool pending = esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY;
    ESP_LOGI(TAG, "catwatcher %s (built %s %s) running from %s%s", app->version, app->date, app->time, running->label,
             pending ? ", new image on trial" : "");

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    // Motors first: the PCF8575 search may probe the camera pins, and the wheels must be stopped early.
    if (rover_init() != ESP_OK) ESP_LOGE(TAG, "motor setup failed");
    if (camera_start() != ESP_OK) ESP_LOGE(TAG, "no camera; the panel works without video");
    if (light_init() != ESP_OK) ESP_LOGE(TAG, "light setup failed");

    wifi_start();
    mdns_start();
    ESP_ERROR_CHECK(web_start());
    if (camera_stream_start() == ESP_OK) web_progress_start();
    else ESP_LOGW(TAG, "port %d server did not start: no stream, no update progress", CAMERA_STREAM_PORT);

    if (pending) {
        EventBits_t bits = xEventGroupWaitBits(wifi_events, WIFI_CONNECTED, pdFALSE, pdTRUE,
                                               pdMS_TO_TICKS(VERIFY_TIMEOUT_S * 1000));
        if (bits & WIFI_CONNECTED) {
            esp_ota_mark_app_valid_cancel_rollback();
            ESP_LOGI(TAG, "new firmware confirmed");
        } else {
            ESP_LOGE(TAG, "no Wi-Fi within %d s, going back to the previous firmware", VERIFY_TIMEOUT_S);
            esp_ota_mark_app_invalid_rollback_and_reboot();
        }
    }
}
