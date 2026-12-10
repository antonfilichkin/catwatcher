#pragma once

#include "esp_err.h"

// The ESP32-CAM's white flash LED on GPIO4, dimmed by PWM. Off at start-up.
esp_err_t light_init(void);
esp_err_t light_set(int percent);  // 0..100
int light_get(void);
