# SPDX-License-Identifier: MIT
idf_component_register(SRCS "probe.c" PRIV_REQUIRES xiaotai_port esp_netif esp_event lwip espressif__mqtt)
foreach(api esp_mqtt_client_start esp_mqtt_client_stop esp_mqtt_client_get_state esp_mqtt_client_init
            esp_transport_list_init)
    target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:--wrap=${api}")
endforeach()
idf_component_get_property(mqtt_dir espressif__mqtt COMPONENT_DIR)
target_include_directories(${COMPONENT_LIB} PRIVATE "${mqtt_dir}/lib/include")
foreach(api esp_mqtt_client_register_event xiaotai_mutex_lock esp_transport_write xEventGroupSetBits esp_event_post_to)
    target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:--wrap=${api}")
endforeach()
