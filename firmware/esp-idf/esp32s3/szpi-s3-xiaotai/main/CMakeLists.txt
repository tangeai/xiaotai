# The board needs no hook on the shared ESP-IDF application (xiaotai_esp_app).
# The optional TiRTC build (XIAOTAI_TIRTC_DIR, ../CMakeLists.txt) reaches the
# shared application, which adds the backend's boot probe; the default build
# has no TiRTC at all.
idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES xiaotai_esp_app xiaotai_port szpi-esp32s3-v3)
