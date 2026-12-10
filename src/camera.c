#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_camera.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_timer.h"
#include "nvs.h"
#include "camera.h"

static const char *TAG = "camera";

#define SETTINGS_VERSION 1

// Resolutions offered in the panel. The driver sizes its buffers for the largest one at start-up.
static const framesize_t SIZES[] = {FRAMESIZE_QVGA, FRAMESIZE_VGA, FRAMESIZE_SVGA, FRAMESIZE_XGA,
                                    FRAMESIZE_HD,   FRAMESIZE_SXGA, FRAMESIZE_UXGA};
#define NUM_SIZES (sizeof(SIZES) / sizeof(SIZES[0]))

static camera_settings_t settings = {.size = FRAMESIZE_VGA, .quality = 12, .rotation = 0, .mirror = 0};
static size_t max_sizes = NUM_SIZES;  // only QVGA without PSRAM

#define PART_BOUNDARY "catwatcherframe"
static const char *STREAM_TYPE = "multipart/x-mixed-replace;boundary=" PART_BOUNDARY;
static const char *STREAM_BOUNDARY = "\r\n--" PART_BOUNDARY "\r\n";
static const char *STREAM_PART = "Content-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n";

static bool started;
static volatile bool paused;
static uint16_t sensor_pid;
static volatile int viewers;
static volatile float fps;

static bool size_allowed(int size)
{
    for (size_t i = 0; i < max_sizes; i++) {
        if (SIZES[i] == size) return true;
    }
    return false;
}

static bool settings_valid(const camera_settings_t *s)
{
    return size_allowed(s->size) && s->quality >= 4 && s->quality <= 63 && s->rotation % 90 == 0 &&
           s->rotation < 360 && s->mirror <= 1;
}

static void settings_load(void)
{
    nvs_handle_t h;
    if (nvs_open("camera", NVS_READONLY, &h) != ESP_OK) return;
    uint8_t ver = 0;
    camera_settings_t saved;
    size_t len = sizeof(saved);
    if (nvs_get_u8(h, "ver", &ver) == ESP_OK && ver == SETTINGS_VERSION &&
        nvs_get_blob(h, "cfg", &saved, &len) == ESP_OK && len == sizeof(saved) && settings_valid(&saved)) {
        settings = saved;
    }
    nvs_close(h);
}

static esp_err_t settings_save(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open("camera", NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(h, "ver", SETTINGS_VERSION);
    if (err == ESP_OK) err = nvs_set_blob(h, "cfg", &settings, sizeof(settings));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

static void settings_apply(void)
{
    sensor_t *s = esp_camera_sensor_get();
    if (!s) return;
    // The sensor can only flip, which covers 180 degrees; the browser turns the picture by 90 on top of that.
    bool turn180 = settings.rotation >= 180;
    s->set_framesize(s, (framesize_t)settings.size);
    s->set_quality(s, settings.quality);
    s->set_vflip(s, turn180);
    s->set_hmirror(s, turn180 ^ (settings.mirror != 0));
}

camera_settings_t camera_get_settings(void) { return settings; }

esp_err_t camera_set_settings(const camera_settings_t *s)
{
    if (!started) return ESP_ERR_INVALID_STATE;
    if (!settings_valid(s)) return ESP_ERR_INVALID_ARG;
    settings = *s;
    settings_apply();
    return settings_save();
}

void camera_pause(void)
{
    if (!started) return;
    paused = true;
    for (int i = 0; i < 100 && viewers > 0; i++) vTaskDelay(pdMS_TO_TICKS(20));  // let streams hand back their frames
    started = false;
    esp_camera_deinit();
    ESP_LOGI(TAG, "camera paused");
}

esp_err_t camera_start(void)
{
    paused = false;
    bool psram = esp_psram_get_size() > 0;
    if (!psram) {
        max_sizes = 1;
        settings.size = FRAMESIZE_QVGA;
    }
    settings_load();
    camera_config_t c = {
        .pin_pwdn = 32,
        .pin_reset = -1,
        .pin_xclk = 0,
        .pin_sccb_sda = 26,
        .pin_sccb_scl = 27,
        .pin_d7 = 35,
        .pin_d6 = 34,
        .pin_d5 = 39,
        .pin_d4 = 36,
        .pin_d3 = 21,
        .pin_d2 = 19,
        .pin_d1 = 18,
        .pin_d0 = 5,
        .pin_vsync = 25,
        .pin_href = 23,
        .pin_pclk = 22,
        .xclk_freq_hz = 20000000,
        .ledc_timer = LEDC_TIMER_0,
        .ledc_channel = LEDC_CHANNEL_0,
        .pixel_format = PIXFORMAT_JPEG,
        .frame_size = SIZES[max_sizes - 1],  // buffers sized for the largest choice; the saved size is set below
        .jpeg_quality = 12,
        .fb_count = psram ? 2 : 1,
        .fb_location = psram ? CAMERA_FB_IN_PSRAM : CAMERA_FB_IN_DRAM,
        .grab_mode = CAMERA_GRAB_LATEST,
    };
    esp_err_t err = esp_camera_init(&c);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "camera init failed: %s", esp_err_to_name(err));
        return err;
    }
    sensor_t *s = esp_camera_sensor_get();
    if (s) sensor_pid = s->id.PID;
    started = true;
    settings_apply();
    ESP_LOGI(TAG, "camera ready (sensor PID 0x%04x, PSRAM %u KB)", sensor_pid,
             (unsigned)(esp_psram_get_size() / 1024));
    return ESP_OK;
}

bool camera_ok(void) { return started; }

esp_err_t camera_snapshot_handler(httpd_req_t *req)
{
    if (!started) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "camera not running");
    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no frame");
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, (const char *)fb->buf, fb->len);
    esp_camera_fb_return(fb);
    return err;
}

static httpd_handle_t stream_server;

static esp_err_t stream_handler(httpd_req_t *req)
{
    if (!started) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "camera not running");
    httpd_resp_set_type(req, STREAM_TYPE);
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    viewers++;
    int64_t last = esp_timer_get_time();
    esp_err_t err = ESP_OK;
    char head[64];
    while (err == ESP_OK && !paused) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (!fb) {
            ESP_LOGW(TAG, "frame capture failed");
            err = ESP_FAIL;
            break;
        }
        int n = snprintf(head, sizeof(head), STREAM_PART, (unsigned)fb->len);
        err = httpd_resp_send_chunk(req, STREAM_BOUNDARY, HTTPD_RESP_USE_STRLEN);
        if (err == ESP_OK) err = httpd_resp_send_chunk(req, head, n);
        if (err == ESP_OK) err = httpd_resp_send_chunk(req, (const char *)fb->buf, fb->len);
        esp_camera_fb_return(fb);
        int64_t now = esp_timer_get_time();
        fps = fps * 0.9f + 0.1f * (1e6f / (float)(now - last));
        last = now;
    }
    viewers--;
    return err;  // the viewer went away
}

esp_err_t camera_stream_start(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = CAMERA_STREAM_PORT;
    config.ctrl_port = 32769;
    config.max_open_sockets = 4;  // a video viewer or two plus update-progress polls; see CONFIG_LWIP_MAX_SOCKETS
    config.lru_purge_enable = true;  // a closed browser tab frees its slot for the next viewer
    esp_err_t err = httpd_start(&stream_server, &config);
    if (err != ESP_OK) return err;
    const httpd_uri_t stream = {.uri = "/stream", .method = HTTP_GET, .handler = stream_handler};
    return httpd_register_uri_handler(stream_server, &stream);
}

esp_err_t camera_stream_add_handler(const httpd_uri_t *uri)
{
    if (!stream_server) return ESP_ERR_INVALID_STATE;
    return httpd_register_uri_handler(stream_server, uri);
}

void camera_status_json(char *out, size_t len)
{
    size_t pos = snprintf(out, len,
                          "{\"ok\":%s,\"pid\":%u,\"psram_kb\":%u,\"viewers\":%d,\"fps\":%.1f,"
                          "\"size\":%u,\"quality\":%u,\"rotation\":%u,\"mirror\":%u,\"sizes\":[",
                          started ? "true" : "false", sensor_pid, (unsigned)(esp_psram_get_size() / 1024), viewers,
                          viewers ? fps : 0.0f, settings.size, settings.quality, settings.rotation, settings.mirror);
    for (size_t i = 0; i < max_sizes && pos < len; i++) {
        pos += snprintf(out + pos, len - pos, "%s[%d,\"%ux%u\"]", i ? "," : "", SIZES[i], resolution[SIZES[i]].width,
                        resolution[SIZES[i]].height);
    }
    if (pos < len) snprintf(out + pos, len - pos, "]}");
}
