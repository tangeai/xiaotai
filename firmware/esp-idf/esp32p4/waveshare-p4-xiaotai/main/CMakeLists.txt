# Video and Hosted are selected by the shared application.
idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES xiaotai_esp_app xiaotai_port p4-rev3-v3)
