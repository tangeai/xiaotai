# Video and Hosted are selected by the shared application.
idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES xiaotai_esp_app xiaotai_port szpi-esp32s3-v3)
