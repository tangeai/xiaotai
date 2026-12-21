# SPDX-License-Identifier: MIT
idf_component_register(SRCS "probe.c" PRIV_REQUIRES xiaotai_port esp_netif esp_event lwip espressif__mqtt)
foreach(api esp_mqtt_client_start esp_mqtt_client_stop esp_mqtt_client_publish esp_mqtt_client_enqueue
            esp_transport_list_init)
    target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:--wrap=${api}")
endforeach()
