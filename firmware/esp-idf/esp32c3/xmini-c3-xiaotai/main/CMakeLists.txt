# The board needs no hook on the shared ESP-IDF application (xiaotai_esp_app).
idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES xiaotai_esp_app xiaotai_port c3-v3-v3)
