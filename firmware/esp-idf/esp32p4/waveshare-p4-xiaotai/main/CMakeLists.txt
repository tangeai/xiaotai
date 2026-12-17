# The board's hooks on the shared ESP-IDF application (xiaotai_esp_app): the
# camera, its H.264 encoder and the call's video. The optional TiRTC build
# (XIAOTAI_TIRTC_DIR, ../CMakeLists.txt) reaches the shared application, which
# adds the backend's boot probe; the default build has no TiRTC at all.
idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES xiaotai_esp_app xiaotai_port xiaotai_framework xiaotai_hal xiaotai_net xiaotai_rtc
                                     xiaotai_call xiaotai_desk xiaotai_desk_console p4-rev3-v3)
# A local check only: -DXIAOTAI_P4_H264_DUMP=1 prints the video check's first
# key frame as hex (to rebuild the .h264 file on the computer for ffprobe).
if(XIAOTAI_P4_H264_DUMP)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_P4_H264_DUMP=1)
endif()
