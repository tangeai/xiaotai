# Video and Hosted are selected by the shared application.
idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES xiaotai_esp_app xiaotai_port esp32-p4-wifi6-touch-lcd-3-5)
