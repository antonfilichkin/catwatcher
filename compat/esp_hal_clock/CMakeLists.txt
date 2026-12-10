# Stand-in for the esp_hal_clock component that esp32-camera >= 2.2 requires on IDF 6.x.
# Early IDF 6.1 snapshots keep those clock headers in hal and esp_hw_support instead.
# Only added to the build when the IDF has no esp_hal_clock of its own (see the top-level CMakeLists.txt).
idf_component_register(REQUIRES hal esp_hw_support)
