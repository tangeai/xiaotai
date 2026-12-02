idf_component_register(
    SRCS starter_ota.c "${CMAKE_CURRENT_LIST_DIR}/../../../../product/src/xiaotai_ota_offer.c"
    INCLUDE_DIRS include
    PRIV_INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../../../product/include"
    PRIV_REQUIRES app_update esp_http_client mbedtls esp_app_format espressif__cjson esp_timer)
