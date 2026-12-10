# esp32-camera 2.1.7 normally probes its generic address/driver table and
# waits four seconds for a frame. Keep the board-specific allowlist and a
# bounded read on the pinned SDK, using a build-local source copy.
function(xiaotai_s3_camera_probe allow_gc2145)
    idf_component_get_property(camera espressif__esp32-camera COMPONENT_LIB)
    idf_component_get_property(camera_dir espressif__esp32-camera COMPONENT_DIR)
    set(original "${camera_dir}/driver/esp_camera.c")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${original}")
    file(READ "${original}" contents)
    set(detectors "static const sensor_func_t g_sensors[] = {\n    {esp32_camera_gc0308_detect, esp32_camera_gc0308_init},")
    set(addresses "GC0308_SCCB_ADDR")
    if(allow_gc2145)
        string(APPEND detectors "\n    {esp32_camera_gc2145_detect, esp32_camera_gc2145_init},")
        string(APPEND addresses ", GC2145_SCCB_ADDR")
    endif()
    string(APPEND detectors "\n};")
    set(before_address "for(camera_model_id = 0; *out_camera_model == CAMERA_NONE && camera_model_id < CAMERA_MODEL_MAX ; camera_model_id++) {\n        slv_addr = camera_sensor[camera_model_id].sccb_addr;")
    set(before_timeout "#define FB_GET_TIMEOUT (4000 / portTICK_PERIOD_MS)")
    set(before_pixformat "    s_state->sensor.set_pixformat(&s_state->sensor, pix_format);")
    set(detector_pattern "static const sensor_func_t g_sensors\\[\\] = \\{[^;]+;")
    if(NOT contents MATCHES "${detector_pattern}")
        message(FATAL_ERROR "Review camera detector allowlist for the updated driver")
    endif()
    foreach(marker IN ITEMS before_address before_timeout before_pixformat)
        string(FIND "${contents}" "${${marker}}" match)
        if(match EQUAL -1)
            message(FATAL_ERROR "Review camera probe and acquisition bounds for the updated driver")
        endif()
    endforeach()
    string(REGEX REPLACE "${detector_pattern}" "${detectors}" contents "${contents}")
    string(REPLACE "${before_address}"
        "const uint8_t board_sensor_addresses[] = {${addresses}};\n    for (camera_model_id = 0; *out_camera_model == CAMERA_NONE &&\n         camera_model_id < sizeof(board_sensor_addresses); ++camera_model_id) {\n        slv_addr = board_sensor_addresses[camera_model_id];"
        contents "${contents}")
    string(REPLACE "${before_timeout}" "#define FB_GET_TIMEOUT pdMS_TO_TICKS(500)" contents "${contents}")
    string(REPLACE "${before_pixformat}"
        "    if (s_state->sensor.set_pixformat(&s_state->sensor, pix_format) != 0) {
        ESP_LOGE(TAG, \"Failed to set pixel format\");
        err = ESP_FAIL;
        goto fail;
    }"
        contents "${contents}")
    set(patched "${CMAKE_CURRENT_BINARY_DIR}/xiaotai_esp_camera.c")
    file(CONFIGURE OUTPUT "${patched}" CONTENT "${contents}" @ONLY)
    set_source_files_properties("${original}" TARGET_DIRECTORY "${camera}" PROPERTIES HEADER_FILE_ONLY TRUE)
    target_sources("${camera}" PRIVATE "${patched}")
endfunction()
