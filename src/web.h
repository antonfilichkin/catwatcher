#pragma once

#include "esp_err.h"

// Control panel and API on port 80.
esp_err_t web_start(void);
// GET http://<rover>:81/ota: update progress, answerable while port 80 is busy receiving the image.
esp_err_t web_progress_start(void);
