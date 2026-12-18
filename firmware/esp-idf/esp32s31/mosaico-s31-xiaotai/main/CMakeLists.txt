# The board's hook on the shared ESP-IDF application (xiaotai_esp_app): the
# boot contract of an application the board's own system installs. The
# optional TiRTC build (XIAOTAI_TIRTC_DIR, ../CMakeLists.txt) reaches the shared
# application, which adds the backend's boot probe; the default build has no
# TiRTC at all.
idf_component_register(SRCS "main.c" "boot_contract.c" "usb_console.c"
                       PRIV_REQUIRES xiaotai_esp_app xiaotai_port esp-mosaico-v3 app_update esp_partition
                                     esp_system esp_hw_support esp_hal_wdt freertos espressif__esp_tinyusb)
