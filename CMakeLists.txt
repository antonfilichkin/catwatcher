cmake_minimum_required(VERSION 3.16)

# The application component lives in src/ instead of the usual main/.
set(EXTRA_COMPONENT_DIRS src)

# esp32-camera needs esp_hal_clock, which some IDF 6.1 snapshots do not have yet.
if(NOT EXISTS "$ENV{IDF_PATH}/components/esp_hal_clock")
    list(APPEND EXTRA_COMPONENT_DIRS compat/esp_hal_clock)
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(catwatcher)
