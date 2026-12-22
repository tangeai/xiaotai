/* Sources compiled into the Byle ACE86S firmware.
 * Paths are relative to the Byle SDK root; the junction
 * apps/bylesdk/xiaotai_app points at the XiaoTai repository root. */
c_SRC_FILES += \
	apps/bylesdk/xiaotai_app/firmware/byle/br28/ace86s-xiaotai/app/boot.c \
	apps/bylesdk/xiaotai_app/platforms/byle/osal/byle_osal.c \
	apps/bylesdk/xiaotai_app/platforms/byle/osal/byle_thread_stack_wrap.c \
	apps/bylesdk/xiaotai_app/platforms/byle/net/xiaotai_net_port.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_log.c \
	apps/bylesdk/xiaotai_app/platforms/byle/src/xiaotai_rtc_service.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_time.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_storage.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_pcm_stream.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_audio_policy.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_network_state.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_network.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_crypto.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_http.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_platform_client.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_audio.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_audio_arbiter.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_audio_agc.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_audio_ns.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_g711.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_tirtc.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_tirtc_recovery.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_wake.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_console.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_metrics.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_app.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_ui_hit_test.c \
	apps/bylesdk/xiaotai_app/platforms/byle/src/xiaotai_onboard_audio.c \
	apps/bylesdk/xiaotai_app/platforms/byle/src/xiaotai_headless_ui.c \
	apps/bylesdk/xiaotai_app/platforms/byle/src/xiaotai_key_input.c \
	apps/bylesdk/xiaotai_app/platforms/byle/src/xiaotai_board_io.c \
	apps/bylesdk/xiaotai_app/platforms/byle/src/xiaotai_video_stub.c \
	apps/bylesdk/xiaotai_app/platforms/common/src/starter_audio_resampler.c \
	apps/bylesdk/xiaotai_app/product/src/xiaotai_contacts.c \
	apps/bylesdk/xiaotai_app/product/src/xiaotai_ai_view.c \
	apps/bylesdk/xiaotai_app/product/src/xiaotai_ai_protocol.c \
	apps/bylesdk/xiaotai_app/product/src/xiaotai_call_protocol.c \
	apps/bylesdk/xiaotai_app/product/src/xiaotai_call_state.c \
	apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_room_disabled153.c \
	apps/bylesdk/xiaotai_app/product/src/xiaotai_runtime.c \
	apps/bylesdk/xiaotai_app/product/src/xiaotai_signal.c \
	apps/bylesdk/xiaotai_app/product/src/xiaotai_media_contract.c \
	apps/bylesdk/xiaotai_app/product/interaction/src/xiaotai_key_gesture.c

c_SRC_FILES += apps/bylesdk/xiaotai_app/platforms/byle/runtime/src/xiaotai_progress141.c
