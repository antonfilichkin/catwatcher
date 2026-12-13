#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_core_dump.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "camera.h"
#include "light.h"
#include "rover.h"
#include "web.h"

static const char *TAG = "web";

extern const char panel_html_start[] asm("_binary_panel_html_start");
extern const char panel_html_end[] asm("_binary_panel_html_end");

#define OTA_BUF 4096

static esp_err_t send_json(httpd_req_t *req, const char *json)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json);
}

// Reads an integer query parameter. Returns false if it is missing or not a number.
static bool query_int(httpd_req_t *req, const char *key, int *out)
{
    char query[256], val[16];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) return false;
    if (httpd_query_key_value(query, key, val, sizeof(val)) != ESP_OK) return false;
    char *end;
    long v = strtol(val, &end, 0);
    if (end == val || *end) return false;
    *out = (int)v;
    return true;
}

static esp_err_t motor_result(httpd_req_t *req, esp_err_t err)
{
    if (err == ESP_OK) return httpd_resp_sendstr(req, "ok");
    if (err == ESP_ERR_INVALID_STATE) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "motor board (PCF8575) not connected");
    }
    if (err == ESP_ERR_NOT_ALLOWED) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "motors are off");
    }
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
}

static esp_err_t panel_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, panel_html_start, panel_html_end - panel_html_start - 1);
}

static const char *reset_reason(void)
{
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power on";
    case ESP_RST_EXT: return "reset pin";
    case ESP_RST_SW: return "restart (update or reboot)";
    case ESP_RST_PANIC: return "crash";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout (supply voltage dropped)";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    default: return "unknown";
    }
}

// Where the last crash happened, from the dump in flash ("null" if there is none).
static void crash_json(char *out, size_t len)
{
    snprintf(out, len, "null");
    if (esp_core_dump_image_check() != ESP_OK) return;
    esp_core_dump_summary_t *sum = malloc(sizeof(*sum));
    if (!sum) return;
    if (esp_core_dump_get_summary(sum) == ESP_OK) {
        size_t pos = snprintf(out, len, "{\"task\":\"%s\",\"pc\":\"0x%08" PRIx32 "\",\"backtrace\":\"", sum->exc_task,
                              sum->exc_pc);
        for (uint32_t i = 0; i < sum->exc_bt_info.depth && pos < len; i++) {
            pos += snprintf(out + pos, len - pos, "%s0x%08" PRIx32, i ? " " : "", sum->exc_bt_info.bt[i]);
        }
        if (pos < len) snprintf(out + pos, len - pos, "\"}");
    }
    free(sum);
}

static esp_err_t crash_clear_post(httpd_req_t *req)
{
    esp_err_t err = esp_core_dump_image_erase();
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
    return httpd_resp_sendstr(req, "crash report cleared");
}

static esp_err_t status_get(httpd_req_t *req)
{
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    esp_ota_get_state_partition(running, &state);
    wifi_ap_record_t ap = {0};
    int rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;

    char rover[512], cam[512], crash[384];
    rover_status_json(rover, sizeof(rover));
    camera_status_json(cam, sizeof(cam));
    crash_json(crash, sizeof(crash));
    char sha[17];  // identifies the exact firmware; "built" only changes on a full rebuild
    esp_app_get_elf_sha256(sha, sizeof(sha));
    char *json = malloc(2048);
    if (!json) return httpd_resp_send_500(req);
    snprintf(json, 2048,
             "{\"version\":\"%s\",\"sha\":\"%s\",\"built\":\"%s %s\",\"idf\":\"%s\",\"partition\":\"%s\",\"pending\":%s,"
             "\"uptime\":%lld,\"reset\":\"%s\",\"crash\":%s,\"heap\":%u,\"rssi\":%d,\"stream_port\":%d,\"light\":%d,"
             "\"camera\":%s,\"rover\":%s}",
             app->version, sha, app->date, app->time, app->idf_ver, running->label,
             state == ESP_OTA_IMG_PENDING_VERIFY ? "true" : "false", esp_timer_get_time() / 1000000, reset_reason(),
             crash, (unsigned)esp_get_free_heap_size(), rssi, CAMERA_STREAM_PORT, light_get(), cam, rover);
    esp_err_t err = send_json(req, json);
    free(json);
    return err;
}

static esp_err_t drive_post(httpd_req_t *req)
{
    int x = 0, y = 0, r = 0;
    query_int(req, "x", &x);
    query_int(req, "y", &y);
    query_int(req, "r", &r);
    return motor_result(req, rover_drive(x, y, r));
}

static esp_err_t stop_post(httpd_req_t *req)
{
    rover_stop();
    return httpd_resp_sendstr(req, "ok");
}

static esp_err_t motor_post(httpd_req_t *req)
{
    int ch, dir = 0;
    if (!query_int(req, "ch", &ch)) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "ch missing");
    query_int(req, "dir", &dir);
    return motor_result(req, rover_motor_test(ch, dir));
}

static esp_err_t motors_post(httpd_req_t *req)
{
    int on;
    if (!query_int(req, "on", &on) || (on != 0 && on != 1)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "on must be 0 or 1");
    }
    return motor_result(req, rover_set_enabled(on));
}

static esp_err_t scan_get(httpd_req_t *req)
{
    char *json = malloc(1024);
    if (!json) return httpd_resp_send_500(req);
    rover_scan_json(json, 1024);
    esp_err_t err = send_json(req, json);
    free(json);
    return err;
}

static esp_err_t config_post(httpd_req_t *req)
{
    rover_config_t c = rover_get_config();
    int v;
    if (query_int(req, "sda", &v)) c.sda = v;
    if (query_int(req, "scl", &v)) c.scl = v;
    if (query_int(req, "addr", &v)) c.addr = v;
    if (query_int(req, "layout", &v)) c.layout = v;
    for (int i = 0; i < ROVER_WHEELS; i++) {
        char key[4] = {'p', '0' + i, 0};
        if (query_int(req, key, &v)) c.pair[i] = v;
        key[0] = 'i';
        if (query_int(req, key, &v)) c.invert[i] = v ? 1 : 0;
    }
    esp_err_t err = rover_set_config(&c);
    if (err == ESP_ERR_INVALID_ARG) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid settings (each wheel needs its own channel)");
    }
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
    return httpd_resp_sendstr(req, "saved");
}

static esp_err_t camera_post(httpd_req_t *req)
{
    camera_settings_t c = camera_get_settings();
    int v;
    if (query_int(req, "size", &v)) c.size = v;
    if (query_int(req, "quality", &v)) c.quality = v;
    if (query_int(req, "rotation", &v)) c.rotation = v;
    if (query_int(req, "mirror", &v)) c.mirror = v ? 1 : 0;
    esp_err_t err = camera_set_settings(&c);
    if (err == ESP_ERR_INVALID_ARG) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid camera settings");
    if (err == ESP_ERR_INVALID_STATE) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "camera not running");
    }
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
    return httpd_resp_sendstr(req, "saved");
}

static esp_err_t light_post(httpd_req_t *req)
{
    int level;
    if (!query_int(req, "level", &level)) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "level missing");
    esp_err_t err = light_set(level);
    if (err == ESP_ERR_INVALID_ARG) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "level must be 0..100");
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
    return httpd_resp_sendstr(req, "ok");
}

static void reboot_cb(void *arg) { esp_restart(); }

static void reboot_soon(void)
{
    static esp_timer_handle_t t;
    const esp_timer_create_args_t ta = {.callback = reboot_cb, .name = "reboot"};
    if (!t && esp_timer_create(&ta, &t) != ESP_OK) esp_restart();
    esp_timer_start_once(t, 700 * 1000);  // let the HTTP response go out first
}

static esp_err_t reboot_post(httpd_req_t *req)
{
    rover_set_enabled(false);
    httpd_resp_sendstr(req, "rebooting");
    reboot_soon();
    return ESP_OK;
}

// Update progress, read by the port-81 server while this server is busy with the upload.
static volatile const char *ota_state = "idle";  // idle, receiving, verifying, rebooting, failed
static volatile size_t ota_total, ota_received;

static esp_err_t ota_progress_get(httpd_req_t *req)
{
    char json[96];
    snprintf(json, sizeof json, "{\"state\":\"%s\",\"received\":%u,\"total\":%u}", (const char *)ota_state,
             (unsigned)ota_received, (unsigned)ota_total);
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");  // the panel is served from port 80
    return send_json(req, json);
}

esp_err_t web_progress_start(void)
{
    static const httpd_uri_t uri = {.uri = "/ota", .method = HTTP_GET, .handler = ota_progress_get};
    return camera_stream_add_handler(&uri);
}

// Receives the request body into the OTA partition and makes it the boot image.
static esp_err_t ota_receive(httpd_req_t *req, const esp_partition_t *part)
{
    esp_ota_handle_t ota;
    esp_err_t err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota);
    if (err != ESP_OK) return err;
    char *buf = malloc(OTA_BUF);
    if (!buf) {
        esp_ota_abort(ota);
        return ESP_ERR_NO_MEM;
    }
    size_t remaining = req->content_len;
    int timeouts = 0;
    while (remaining > 0 && err == ESP_OK) {
        int n = httpd_req_recv(req, buf, remaining < OTA_BUF ? remaining : OTA_BUF);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5) continue;
        if (n <= 0) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        timeouts = 0;
        err = esp_ota_write(ota, buf, n);
        remaining -= n;
        ota_received += n;
    }
    free(buf);
    if (err != ESP_OK) {
        esp_ota_abort(ota);
        return err;
    }
    ota_state = "verifying";
    err = esp_ota_end(ota);  // checks the image
    if (err == ESP_OK) err = esp_ota_set_boot_partition(part);
    return err;
}

// Body is the raw application image (build/catwatcher.bin).
static esp_err_t ota_post(httpd_req_t *req)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no OTA partition");
    if (req->content_len == 0 || req->content_len > part->size) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "image size does not fit the OTA partition");
    }
    ESP_LOGI(TAG, "OTA: receiving %u bytes into %s", (unsigned)req->content_len, part->label);

    // Quiet the rover while flash is written: stopped motors, no camera interrupts or frame traffic.
    rover_set_enabled(false);
    bool had_camera = camera_ok();
    camera_pause();

    ota_total = req->content_len;
    ota_received = 0;
    ota_state = "receiving";
    esp_err_t err = ota_receive(req, part);
    ota_state = err == ESP_OK ? "rebooting" : "failed";
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OTA failed: %s", esp_err_to_name(err));
        if (had_camera) camera_start();
        return httpd_resp_send_err(req, err == ESP_ERR_OTA_VALIDATE_FAILED ? HTTPD_400_BAD_REQUEST
                                                                           : HTTPD_500_INTERNAL_SERVER_ERROR,
                                   err == ESP_ERR_OTA_VALIDATE_FAILED ? "not a valid firmware image"
                                                                      : esp_err_to_name(err));
    }
    ESP_LOGI(TAG, "OTA: image written to %s, rebooting", part->label);
    httpd_resp_sendstr(req, "update installed, rebooting");
    reboot_soon();
    return ESP_OK;
}

esp_err_t web_start(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = 16;
    config.stack_size = 8192;
    config.recv_wait_timeout = 10;
    config.lru_purge_enable = true;
    config.max_open_sockets = 6;  // with port 81 (4) and both servers' listen/control sockets: 14 of CONFIG_LWIP_MAX_SOCKETS=16
    httpd_handle_t server;
    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) return err;

    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = panel_get},
        {.uri = "/api/status", .method = HTTP_GET, .handler = status_get},
        {.uri = "/api/snapshot", .method = HTTP_GET, .handler = camera_snapshot_handler},
        {.uri = "/api/drive", .method = HTTP_POST, .handler = drive_post},
        {.uri = "/api/stop", .method = HTTP_POST, .handler = stop_post},
        {.uri = "/api/motor", .method = HTTP_POST, .handler = motor_post},
        {.uri = "/api/motors", .method = HTTP_POST, .handler = motors_post},
        {.uri = "/api/scan", .method = HTTP_GET, .handler = scan_get},
        {.uri = "/api/config", .method = HTTP_POST, .handler = config_post},
        {.uri = "/api/camera", .method = HTTP_POST, .handler = camera_post},
        {.uri = "/api/light", .method = HTTP_POST, .handler = light_post},
        {.uri = "/api/crash/clear", .method = HTTP_POST, .handler = crash_clear_post},
        {.uri = "/api/reboot", .method = HTTP_POST, .handler = reboot_post},
        {.uri = "/api/ota", .method = HTTP_POST, .handler = ota_post},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]) && err == ESP_OK; i++) {
        err = httpd_register_uri_handler(server, &routes[i]);
    }
    return err;
}
