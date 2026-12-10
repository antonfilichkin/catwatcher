#include "driver/ledc.h"
#include "esp_log.h"
#include "light.h"

static const char *TAG = "light";

#define LIGHT_GPIO 4
// The camera clock uses LEDC timer 0 / channel 0, so the light takes the next ones.
#define LIGHT_MODE LEDC_LOW_SPEED_MODE
#define LIGHT_TIMER LEDC_TIMER_1
#define LIGHT_CHANNEL LEDC_CHANNEL_1

static int level;
static bool ready;

esp_err_t light_init(void)
{
    const ledc_timer_config_t timer = {
        .speed_mode = LIGHT_MODE,
        .timer_num = LIGHT_TIMER,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    esp_err_t err = ledc_timer_config(&timer);
    if (err != ESP_OK) return err;
    const ledc_channel_config_t channel = {
        .gpio_num = LIGHT_GPIO,
        .speed_mode = LIGHT_MODE,
        .channel = LIGHT_CHANNEL,
        .timer_sel = LIGHT_TIMER,
        .duty = 0,
    };
    err = ledc_channel_config(&channel);
    ready = err == ESP_OK;
    return err;
}

esp_err_t light_set(int percent)
{
    if (!ready) return ESP_ERR_INVALID_STATE;
    if (percent < 0 || percent > 100) return ESP_ERR_INVALID_ARG;
    // Square the level so the slider feels even: the eye is far more sensitive at the dark end.
    uint32_t duty = (uint32_t)(1023 * percent * percent / 10000);
    esp_err_t err = ledc_set_duty(LIGHT_MODE, LIGHT_CHANNEL, duty);
    if (err == ESP_OK) err = ledc_update_duty(LIGHT_MODE, LIGHT_CHANNEL);
    if (err == ESP_OK) {
        level = percent;
        ESP_LOGI(TAG, "light %d%%", percent);
    }
    return err;
}

int light_get(void) { return level; }
