# The board's hooks on the shared ESP-IDF application (xiaotai_esp_app): the
# DVP camera, its frames as JPEG and MJPEG video through the call. The
# optional TiRTC build (XIAOTAI_TIRTC_DIR, ../CMakeLists.txt) reaches the
# shared application, which adds the backend's boot probe; the default build
# has no TiRTC at all.
idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES xiaotai_esp_app xiaotai_port xiaotai_framework xiaotai_hal xiaotai_hal_camera
                                     xiaotai_media xiaotai_rtc xiaotai_call xiaotai_desk xiaotai_desk_console
                                     szpi-esp32s3-v3)
