#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_http_server.h"

#define CAMERA_STREAM_PORT 81

typedef struct {
    uint8_t size;       // framesize_t
    uint8_t quality;    // JPEG quality, 4 (best) .. 63
    uint16_t rotation;  // 0, 90, 180 or 270; 180 is done by the sensor, 90/270 by the browser on top of that
    uint8_t mirror;     // 1 = mirror left/right
} camera_settings_t;

esp_err_t camera_start(void);         // AI-Thinker ESP32-CAM pinout; applies the saved settings
esp_err_t camera_stream_start(void);  // MJPEG at http://<rover>:81/stream (the server runs even without a camera)
// Extra route on the port-81 server, which stays free while port 80 is busy (e.g. receiving an update).
esp_err_t camera_stream_add_handler(const httpd_uri_t *uri);
void camera_pause(void);              // ends streams and unloads the driver (during firmware updates)
bool camera_ok(void);
camera_settings_t camera_get_settings(void);
esp_err_t camera_set_settings(const camera_settings_t *s);  // validates, applies and saves
esp_err_t camera_snapshot_handler(httpd_req_t *req);         // one JPEG
void camera_status_json(char *out, size_t len);
