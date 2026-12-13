#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "nvs.h"
#include "rover.h"

static const char *TAG = "rover";

#define CFG_VERSION 1
#define PCF_ADDR_MIN 0x20
#define PCF_ADDR_MAX 0x27
#define I2C_HZ 100000
#define MAX_HITS 8

// GPIOs an ESP32-CAM (AI-Thinker) leaves free. GPIO4 is the flash LED (light.c), so it is not probed.
static const int FREE_PINS[] = {2, 12, 13, 14, 15};
// Plus the camera's SCCB bus, probed only at the first boot, before the camera driver takes these pins.
static const int BOOT_PINS[] = {2, 12, 13, 14, 15, 26, 27};

typedef struct {
    int8_t sda, scl;
    uint8_t n;
    uint8_t addr[8];
} scan_hit_t;

static rover_config_t cfg;
static SemaphoreHandle_t lock;
static i2c_master_bus_handle_t bus;
static i2c_master_dev_handle_t pcf;
static uint8_t pcf_addr;
static int8_t channel_dir[ROVER_WHEELS];
static bool motors_on;  // P10 = DRV8833 STBY on both boards; off after boot and after every PCF (re)connect
static int64_t last_cmd_us;
static const char *pcf_error = "I2C pins not set";

static void config_defaults(rover_config_t *c)
{
    memset(c, 0, sizeof(*c));
    c->sda = c->scl = -1;
    c->layout = LAYOUT_X;
    for (int i = 0; i < ROVER_WHEELS; i++) c->pair[i] = i;
}

static void config_load(void)
{
    config_defaults(&cfg);
    nvs_handle_t h;
    if (nvs_open("rover", NVS_READONLY, &h) != ESP_OK) return;
    uint8_t ver = 0;
    rover_config_t saved;
    size_t len = sizeof(saved);
    if (nvs_get_u8(h, "ver", &ver) == ESP_OK && ver == CFG_VERSION &&
        nvs_get_blob(h, "cfg", &saved, &len) == ESP_OK && len == sizeof(saved)) {
        cfg = saved;
    }
    nvs_close(h);
}

static esp_err_t config_save(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open("rover", NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(h, "ver", CFG_VERSION);
    if (err == ESP_OK) err = nvs_set_blob(h, "cfg", &cfg, sizeof(cfg));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

static esp_err_t bus_open(int sda, int scl, i2c_master_bus_handle_t *out)
{
    i2c_master_bus_config_t bc = {
        .i2c_port = I2C_NUM_0,  // the camera driver uses I2C_NUM_1
        .sda_io_num = sda,
        .scl_io_num = scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    return i2c_new_master_bus(&bc, out);
}

// If the ESP32 restarted in the middle of a transfer, the PCF8575 may still hold SDA low and block the bus.
// Clocking SCL until it lets go, then sending a STOP, frees it without cutting its power.
static void bus_recover(int sda, int scl)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << sda) | (1ULL << scl),
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&io);
    gpio_set_level(sda, 1);
    gpio_set_level(scl, 1);
    esp_rom_delay_us(10);
    if (!gpio_get_level(sda)) {
        ESP_LOGW(TAG, "I2C bus held low, clocking it free");
        for (int i = 0; i < 9 && !gpio_get_level(sda); i++) {
            gpio_set_level(scl, 0);
            esp_rom_delay_us(10);
            gpio_set_level(scl, 1);
            esp_rom_delay_us(10);
        }
    }
    // STOP: SDA rises while SCL is high
    gpio_set_level(scl, 0);
    esp_rom_delay_us(10);
    gpio_set_level(sda, 0);
    esp_rom_delay_us(10);
    gpio_set_level(scl, 1);
    esp_rom_delay_us(10);
    gpio_set_level(sda, 1);
    esp_rom_delay_us(10);
    gpio_reset_pin(sda);
    gpio_reset_pin(scl);
}

static void bus_close(void)
{
    if (pcf) i2c_master_bus_rm_device(pcf);
    if (bus) i2c_del_master_bus(bus);
    pcf = NULL;
    bus = NULL;
    pcf_addr = 0;
}

// DRV8833: IN1=H IN2=L forward, IN1=L IN2=H reverse, both high = brake (also the PCF8575 power-on state).
// P10 drives STBY: low puts both driver boards to sleep. Caller holds the lock.
static esp_err_t write_channels(const int8_t dir[ROVER_WHEELS])
{
    if (!pcf) return ESP_ERR_INVALID_STATE;
    uint16_t port = motors_on ? 0xFFFF : (uint16_t)~ROVER_ENABLE_BIT;
    for (int ch = 0; ch < ROVER_WHEELS; ch++) {
        if (dir[ch] > 0) port &= ~(1u << (2 * ch + 1));
        else if (dir[ch] < 0) port &= ~(1u << (2 * ch));
    }
    uint8_t bytes[2] = {port & 0xFF, port >> 8};
    esp_err_t err = i2c_master_transmit(pcf, bytes, sizeof(bytes), 50);
    if (err == ESP_OK) {
        memcpy(channel_dir, dir, sizeof(channel_dir));
        last_cmd_us = esp_timer_get_time();
    } else {
        ESP_LOGW(TAG, "PCF8575 write failed: %s", esp_err_to_name(err));
    }
    return err;
}

static void stop_locked(void)
{
    static const int8_t zero[ROVER_WHEELS] = {0};
    if (pcf) write_channels(zero);
}

// Caller holds the lock.
static esp_err_t pcf_connect(void)
{
    bus_close();
    if (cfg.sda < 0 || cfg.scl < 0) {
        pcf_error = "I2C pins not set";
        return ESP_ERR_INVALID_STATE;
    }
    bus_recover(cfg.sda, cfg.scl);
    esp_err_t err = bus_open(cfg.sda, cfg.scl, &bus);
    if (err != ESP_OK) {
        pcf_error = "cannot open I2C bus on these pins";
        return err;
    }
    uint8_t addr = 0;
    if (cfg.addr) {
        if (i2c_master_probe(bus, cfg.addr, 20) == ESP_OK) addr = cfg.addr;
    } else {
        for (uint8_t a = PCF_ADDR_MIN; a <= PCF_ADDR_MAX && !addr; a++) {
            if (i2c_master_probe(bus, a, 20) == ESP_OK) addr = a;
        }
    }
    if (!addr) {
        ESP_LOGW(TAG, "no PCF8575 answers on SDA=%d SCL=%d", cfg.sda, cfg.scl);
        pcf_error = "no PCF8575 answers on these pins";
        bus_close();
        return ESP_ERR_NOT_FOUND;
    }
    i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = I2C_HZ,
    };
    err = i2c_master_bus_add_device(bus, &dc, &pcf);
    if (err != ESP_OK) {
        pcf_error = "cannot add PCF8575 device";
        bus_close();
        return err;
    }
    pcf_addr = addr;
    pcf_error = NULL;
    ESP_LOGI(TAG, "PCF8575 at 0x%02x on SDA=%d SCL=%d", addr, cfg.sda, cfg.scl);
    motors_on = false;
    stop_locked();
    return ESP_OK;
}

// Caller holds the lock. Closes the configured bus; the caller reconnects it.
static int scan_locked(const int *pins, int npins, scan_hit_t *hits, int max_hits)
{
    stop_locked();
    bus_close();
    // Probing pins with nothing on them makes the I2C driver log a timeout per address.
    esp_log_level_t i2c_log = esp_log_level_get("i2c.master");
    esp_log_level_set("i2c.master", ESP_LOG_NONE);
    int nhits = 0;
    for (int i = 0; i < npins; i++) {
        for (int j = 0; j < npins; j++) {
            if (i == j || nhits >= max_hits) continue;
            int sda = pins[i], scl = pins[j];
            gpio_config_t io = {
                .pin_bit_mask = (1ULL << sda) | (1ULL << scl),
                .mode = GPIO_MODE_INPUT,
                .pull_up_en = GPIO_PULLUP_ENABLE,
            };
            gpio_config(&io);
            esp_rom_delay_us(100);
            bool idle = gpio_get_level(sda) && gpio_get_level(scl);  // a line held low is not a free I2C bus
            i2c_master_bus_handle_t b;
            if (idle && bus_open(sda, scl, &b) == ESP_OK) {
                scan_hit_t hit = {.sda = sda, .scl = scl};
                for (uint8_t a = 0x08; a < 0x78; a++) {
                    esp_err_t err = i2c_master_probe(b, a, 10);
                    if (err == ESP_OK && hit.n < sizeof(hit.addr)) hit.addr[hit.n++] = a;
                    else if (err == ESP_ERR_TIMEOUT) break;
                }
                i2c_del_master_bus(b);
                if (hit.n) hits[nhits++] = hit;
            }
            gpio_reset_pin(sda);
            gpio_reset_pin(scl);
        }
    }
    esp_log_level_set("i2c.master", i2c_log);
    return nhits;
}

static bool hit_has_pcf(const scan_hit_t *h)
{
    for (int k = 0; k < h->n; k++) {
        if (h->addr[k] >= PCF_ADDR_MIN && h->addr[k] <= PCF_ADDR_MAX) return true;
    }
    return false;
}

static void autodetect_locked(void)
{
    scan_hit_t hits[MAX_HITS];
    int n = scan_locked(BOOT_PINS, sizeof(BOOT_PINS) / sizeof(BOOT_PINS[0]), hits, MAX_HITS);
    int found = -1, candidates = 0;
    for (int i = 0; i < n; i++) {
        ESP_LOGI(TAG, "I2C devices on SDA=%d SCL=%d: %d (first 0x%02x)", hits[i].sda, hits[i].scl, hits[i].n,
                 hits[i].addr[0]);
        if (hit_has_pcf(&hits[i])) {
            found = i;
            candidates++;
        }
    }
    if (candidates != 1) {
        ESP_LOGW(TAG, "PCF8575 not identified (%d candidate buses); set the pins in the control panel", candidates);
        return;
    }
    cfg.sda = hits[found].sda;
    cfg.scl = hits[found].scl;
    if (cfg.sda == 26 || cfg.scl == 26 || cfg.sda == 27 || cfg.scl == 27) {
        ESP_LOGW(TAG, "PCF8575 shares the camera's I2C pins; the camera may not start");
    }
    ESP_LOGI(TAG, "found PCF8575 on SDA=%d SCL=%d, saving", cfg.sda, cfg.scl);
    config_save();
}

static void watchdog_cb(void *arg)
{
    if (xSemaphoreTake(lock, 0) != pdTRUE) return;  // busy: whoever holds the lock writes the port anyway
    bool moving = false;
    for (int i = 0; i < ROVER_WHEELS; i++) moving |= channel_dir[i] != 0;
    if (moving && esp_timer_get_time() - last_cmd_us > ROVER_WATCHDOG_MS * 1000LL) {
        ESP_LOGW(TAG, "no drive command for %d ms, stopping", ROVER_WATCHDOG_MS);
        stop_locked();
    }
    xSemaphoreGive(lock);
}

esp_err_t rover_init(void)
{
    lock = xSemaphoreCreateMutex();
    if (!lock) return ESP_ERR_NO_MEM;
    config_load();
    xSemaphoreTake(lock, portMAX_DELAY);
    if (cfg.sda < 0 || cfg.scl < 0) autodetect_locked();
    pcf_connect();
    xSemaphoreGive(lock);

    const esp_timer_create_args_t ta = {.callback = watchdog_cb, .name = "motor_wd"};
    esp_timer_handle_t timer;
    esp_err_t err = esp_timer_create(&ta, &timer);
    if (err == ESP_OK) err = esp_timer_start_periodic(timer, 100 * 1000);
    return err;
}

rover_config_t rover_get_config(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    rover_config_t c = cfg;
    xSemaphoreGive(lock);
    return c;
}

esp_err_t rover_set_config(const rover_config_t *c)
{
    if (c->sda < -1 || c->sda > 39 || c->scl < -1 || c->scl > 39 || (c->sda >= 0 && c->sda == c->scl)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (c->addr && (c->addr < PCF_ADDR_MIN || c->addr > PCF_ADDR_MAX)) return ESP_ERR_INVALID_ARG;
    if (c->layout > LAYOUT_PLUS) return ESP_ERR_INVALID_ARG;
    uint8_t used = 0;
    for (int i = 0; i < ROVER_WHEELS; i++) {
        if (c->pair[i] >= ROVER_WHEELS || (used & (1u << c->pair[i]))) return ESP_ERR_INVALID_ARG;
        used |= 1u << c->pair[i];
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    stop_locked();
    bool pins_changed = c->sda != cfg.sda || c->scl != cfg.scl || c->addr != cfg.addr;
    cfg = *c;
    esp_err_t err = config_save();
    if (pins_changed || !pcf) pcf_connect();
    xSemaphoreGive(lock);
    return err;
}

static int sign(int v) { return v > 0 ? 1 : v < 0 ? -1 : 0; }

esp_err_t rover_drive(int x, int y, int rotate)
{
    x = sign(x);
    y = sign(y);
    int r = sign(rotate);
    int w[ROVER_WHEELS];
    xSemaphoreTake(lock, portMAX_DELAY);
    if (cfg.layout == LAYOUT_PLUS) {
        // Front/back wheels push the rover right when positive, left/right wheels push it forward.
        w[0] = x - r;
        w[1] = y - r;
        w[2] = y + r;
        w[3] = x + r;
    } else {
        // Each wheel pushes the rover forward (and diagonally inwards) when positive.
        w[0] = y + x - r;
        w[1] = y - x + r;
        w[2] = y - x - r;
        w[3] = y + x + r;
    }
    if (!motors_on) {
        xSemaphoreGive(lock);
        return pcf ? ESP_ERR_NOT_ALLOWED : ESP_ERR_INVALID_STATE;
    }
    int8_t dir[ROVER_WHEELS] = {0};
    for (int slot = 0; slot < ROVER_WHEELS; slot++) {
        int d = sign(w[slot]);
        dir[cfg.pair[slot]] = cfg.invert[slot] ? -d : d;
    }
    esp_err_t err = write_channels(dir);
    xSemaphoreGive(lock);
    return err;
}

esp_err_t rover_motor_test(int channel, int dir)
{
    if (channel < 0 || channel >= ROVER_WHEELS) return ESP_ERR_INVALID_ARG;
    int8_t d[ROVER_WHEELS] = {0};
    d[channel] = sign(dir);
    xSemaphoreTake(lock, portMAX_DELAY);
    esp_err_t err = !pcf ? ESP_ERR_INVALID_STATE : motors_on ? write_channels(d) : ESP_ERR_NOT_ALLOWED;
    xSemaphoreGive(lock);
    return err;
}

void rover_stop(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    stop_locked();
    xSemaphoreGive(lock);
}

esp_err_t rover_set_enabled(bool on)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (pcf) {
        bool was = motors_on;
        motors_on = on;
        static const int8_t zero[ROVER_WHEELS] = {0};
        err = write_channels(zero);  // wheels stop and P10 changes in one write
        if (err != ESP_OK) motors_on = was && on;
        else if (was != on) ESP_LOGI(TAG, "motors %s", on ? "on" : "off");
    }
    xSemaphoreGive(lock);
    return err;
}

bool rover_enabled(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    bool on = motors_on;
    xSemaphoreGive(lock);
    return on;
}

void rover_scan_json(char *out, size_t len)
{
    scan_hit_t hits[MAX_HITS];
    xSemaphoreTake(lock, portMAX_DELAY);
    int n = scan_locked(FREE_PINS, sizeof(FREE_PINS) / sizeof(FREE_PINS[0]), hits, MAX_HITS);
    pcf_connect();
    xSemaphoreGive(lock);

    size_t pos = snprintf(out, len, "[");
    for (int i = 0; i < n && pos < len; i++) {
        pos += snprintf(out + pos, len - pos, "%s{\"sda\":%d,\"scl\":%d,\"pcf\":%s,\"addrs\":[", i ? "," : "",
                        hits[i].sda, hits[i].scl, hit_has_pcf(&hits[i]) ? "true" : "false");
        for (int k = 0; k < hits[i].n && pos < len; k++) {
            pos += snprintf(out + pos, len - pos, "%s%d", k ? "," : "", hits[i].addr[k]);
        }
        if (pos < len) pos += snprintf(out + pos, len - pos, "]}");
    }
    if (pos < len) snprintf(out + pos, len - pos, "]");
}

void rover_status_json(char *out, size_t len)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    snprintf(out, len,
             "{\"enabled\":%s,\"pcf\":{\"ok\":%s,\"addr\":%d,\"error\":\"%s\"},"
             "\"cfg\":{\"sda\":%d,\"scl\":%d,\"addr\":%d,\"layout\":%d,\"pair\":[%d,%d,%d,%d],\"invert\":[%d,%d,%d,%d]},"
             "\"motors\":[%d,%d,%d,%d]}",
             motors_on ? "true" : "false", pcf ? "true" : "false", pcf_addr, pcf_error ? pcf_error : "", cfg.sda, cfg.scl, cfg.addr, cfg.layout,
             cfg.pair[0], cfg.pair[1], cfg.pair[2], cfg.pair[3], cfg.invert[0], cfg.invert[1], cfg.invert[2],
             cfg.invert[3], channel_dir[0], channel_dir[1], channel_dir[2], channel_dir[3]);
    xSemaphoreGive(lock);
}
