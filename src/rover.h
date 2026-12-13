#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

// Four DRV8833 motor channels, driven from PCF8575 P00..P07: channel n uses P0(2n) as IN1 and P0(2n+1) as IN2.
#define ROVER_WHEELS 4
// PCF8575 P10 (bit 8 of the port word) drives STBY on both DRV8833 boards: high = motors on.
#define ROVER_ENABLE_BIT (1u << 8)

typedef enum {
    LAYOUT_X = 0,     // wheels on the corners at 45 deg; slots: 0 front-left, 1 front-right, 2 rear-left, 3 rear-right
    LAYOUT_PLUS = 1,  // wheels on the sides; slots: 0 front, 1 left, 2 right, 3 back
} rover_layout_t;

typedef struct {
    int8_t sda, scl;               // PCF8575 I2C pins, -1 = not known yet
    uint8_t addr;                  // PCF8575 address, 0 = first one found in 0x20..0x27
    uint8_t layout;                // rover_layout_t
    uint8_t pair[ROVER_WHEELS];    // motor channel (0..3) that drives each wheel slot
    uint8_t invert[ROVER_WHEELS];  // 1 if that wheel turns the wrong way
} rover_config_t;

// Loads the saved config, finds the PCF8575 if its pins are not known yet, and starts the motor watchdog.
// Call before the camera starts: the first search also probes the camera's I2C pins.
esp_err_t rover_init(void);

rover_config_t rover_get_config(void);
esp_err_t rover_set_config(const rover_config_t *cfg);  // validates, saves to NVS, reconnects

// Motion commands last ROVER_WATCHDOG_MS; repeat them to keep moving. Values are -1, 0 or 1.
#define ROVER_WATCHDOG_MS 600
esp_err_t rover_drive(int x, int y, int rotate);  // x = right, y = forward, rotate = counter-clockwise
esp_err_t rover_motor_test(int channel, int dir);
// rover_drive and rover_motor_test return ESP_ERR_NOT_ALLOWED while the motors are off.
// Off after boot. Switching stops the wheels in the same port write. ESP_ERR_INVALID_STATE if no PCF8575.
esp_err_t rover_set_enabled(bool on);
bool rover_enabled(void);
void rover_stop(void);

// Probes the free GPIO pairs for I2C devices. Writes a JSON array into out.
void rover_scan_json(char *out, size_t len);
void rover_status_json(char *out, size_t len);
