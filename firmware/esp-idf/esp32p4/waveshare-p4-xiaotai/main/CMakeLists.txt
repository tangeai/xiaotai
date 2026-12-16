idf_component_register(SRCS "main.c" "wifi_check.c"
                       PRIV_REQUIRES xiaotai_port xiaotai_framework xiaotai_hal xiaotai_desk
                                     xiaotai_desk_console p4-rev3-v3 esp_wifi esp_netif esp_event)
