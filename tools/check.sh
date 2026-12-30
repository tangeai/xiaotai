#!/usr/bin/env bash
set -euo pipefail

repo_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

# Local runs keep both the explicit invocations and the full discovery pass.
shard="${1:-all}"
runner="$repo_dir/.github/scripts/host_ci.py"
case "$shard" in
    all|repository|docs) ;;
    discovery|native)
        if [[ "$shard" == discovery ]]; then
            bash "$repo_dir/tools/run_host_tests.sh" remaining
        else
            python3 "$runner" native
        fi
        exec git -C "$repo_dir" diff --check
        ;;
    replays) ;;
    *) echo "Unknown check shard: $shard" >&2; exit 2 ;;
esac

if [[ "$shard" == all || "$shard" == replays ]]; then
    python3 "$repo_dir/tools/tests/test_aquarium_mic_lvgl.py"
    # Includes the formal Lua checkpoint replay, worker/UI deadlines and visit scope ordering.
    python3 "$repo_dir/tools/tests/test_dual_script_host.py"
    python3 "$repo_dir/tools/tests/test_aquarium_lease.py"
    python3 "$repo_dir/tools/tests/test_scene2d_runtime.py"
    python3 "$repo_dir/tools/tests/test_aquarium_startup.py"
    python3 "$repo_dir/tools/tests/test_aquarium_scene_slice.py"
    if [[ "$shard" == replays ]]; then exec git -C "$repo_dir" diff --check; fi
elif [[ "$shard" == docs ]]; then
    python3 "$runner" docs-direct
fi

python3 "$repo_dir/tools/tests/test_host_ci.py"
python3 "$repo_dir/tools/tests/test_aquarium.py"
python3 "$repo_dir/tools/tests/test_aquarium_esp.py"
python3 "$repo_dir/tools/tests/test_aquarium_save_upgrade.py"
# Aquarium AI entry, RTC ownership, live caption layout and touch replay.
python3 "$repo_dir/tools/tests/test_aquarium_ai_admission.py"
python3 "$repo_dir/tools/tests/test_script_app.py"
python3 "$repo_dir/tools/tests/test_script_display_compare.py"
python3 "$repo_dir/tools/tests/test_board_check.py"
python3 "$repo_dir/tools/tests/test_lua_app.py"
python3 "$repo_dir/tools/tests/test_esp_script_profile.py"

bash "$repo_dir/tools/tests/test_esp_idf_activation.sh"
python3 "$repo_dir/tools/tests/test_board_registry.py"
python3 "$repo_dir/skills/first-use/scripts/test_first_use.py"
python3 "$repo_dir/boards/schema/test_br28.py"
python3 "$repo_dir/boards/schema/test_bk7258.py"
python3 "$repo_dir/tools/tests/test_external_project.py"
python3 "$repo_dir/tools/tests/test_doorbell_display.py"
python3 "$repo_dir/tools/tests/test_companion_assets.py"
if [[ -f "$repo_dir/core/media/stream/stream.c" ]]; then
    python3 "$repo_dir/tools/tests/test_stream_profile.py"
fi
if [[ -f "$repo_dir/boards/luckfox/pico-ultra-w/board.json" ]]; then
    python3 "$repo_dir/tools/tests/test_rv1106_contracts.py"
    python3 "$repo_dir/tools/tests/test_integrated_device_contract.py"
    python3 "$repo_dir/tools/tests/test_embedded_source_records.py"
    python3 "$repo_dir/tools/tests/test_embedded_linux.py"
    python3 "$repo_dir/tools/tests/test_terminal_layers.py"
    if [[ "$(uname -s)" == Linux ]]; then
        python3 "$repo_dir/tools/run_terminal_tests.py" --available
    fi
fi
python3 "$repo_dir/tools/tests/test_retired_board.py"
python3 "$repo_dir/tools/tests/test_mgkfb_board.py"
python3 "$repo_dir/tools/tests/test_bk_probe_identity.py"
python3 "$repo_dir/tools/tests/test_mgkfb_eyes.py"
python3 "$repo_dir/tools/tests/test_cores3_board.py"
python3 "$repo_dir/tools/tests/test_cores3_memory_config.py"
python3 "$repo_dir/tools/tests/test_cores3_text_memory.py"
python3 "$repo_dir/tools/tests/test_cores3_cache_experiment.py"
# Includes CoreS3 camera-at-top 180-degree display/touch and LCKFB compatibility.
python3 "$repo_dir/tools/tests/test_s3_display_geometry.py"
python3 "$repo_dir/tools/tests/test_camera_rotation_report.py"
python3 "$repo_dir/tools/tests/test_ota_check_interval.py"
python3 "$repo_dir/tools/tests/test_ota_offer.py"
python3 "$repo_dir/tools/tests/test_ota_idle.py"
python3 "$repo_dir/tools/tests/test_esp_ota_worker.py"
python3 "$repo_dir/tools/tests/test_p4_ota_display.py"
python3 "$repo_dir/tools/tests/test_esp_ota_layout.py"
python3 "$repo_dir/tools/tests/test_bk_ota_layout.py"
python3 "$repo_dir/tools/tests/test_bk_ota_artifact.py"
python3 "$repo_dir/tools/tests/test_contact_pagination_layout.py"
python3 "$repo_dir/tools/tests/test_tip_layout.py"
python3 "$repo_dir/tools/tests/test_room_keypad.py"
python3 "$repo_dir/tools/tests/test_s3_touch_targets.py"
python3 "$repo_dir/tools/tests/test_ui_alignment.py"
# Includes 1,000 save cycles, reset at NVS boundaries, and EP clear/failure retry.
python3 "$repo_dir/tools/tests/test_preferences_persistence.py"
python3 "$repo_dir/tools/tests/test_reset_only_prototype.py"
python3 "$repo_dir/tools/tests/test_binding_guidance.py"
python3 "$repo_dir/tools/tests/test_binding_countdown.py"
python3 "$repo_dir/tools/tests/test_binding_completion.py"
# Includes saved legacy portal configuration versus the actual binding log/UI.
python3 "$repo_dir/tools/tests/test_onboarding_faults.py"
python3 "$repo_dir/tools/tests/test_esp_revoked_binding.py"
python3 "$repo_dir/tools/tests/test_status_metric_validity.py"
python3 "$repo_dir/tools/tests/test_call_error_reset.py"
python3 "$repo_dir/tools/tests/test_release_logging.py"
python3 "$repo_dir/tools/tests/test_business_logging.py"
python3 "$repo_dir/tools/tests/test_unbind_flash_stack.py"
python3 "$repo_dir/tools/tests/test_bk_captive_dns.py"
python3 "$repo_dir/tools/tests/test_esp_media_init_failure.py"
python3 "$repo_dir/tools/tests/test_s3_optional_peripherals.py"
python3 "$repo_dir/tools/tests/test_s3_camera_and_oled.py"
python3 "$repo_dir/tools/tests/test_esp_media_startup_gate.py"
python3 "$repo_dir/tools/tests/test_esp_board_audio_retry.py"
python3 "$repo_dir/tools/tests/test_p4_video_init_retry.py"
python3 "$repo_dir/tools/tests/test_bk_speaker_abort.py"
python3 "$repo_dir/tools/tests/test_bk_touch_release_poll.py"
python3 "$repo_dir/tools/tests/test_ui_font_selection.py"
python3 "$repo_dir/tools/tests/test_room_lease_lifecycle.py"
python3 "$repo_dir/tools/tests/test_room_async_recovery.py"
python3 "$repo_dir/tools/tests/test_esp_signal_recovery.py"
python3 "$repo_dir/tools/tests/test_esp_package_identity.py"
python3 "$repo_dir/tools/tests/test_p4_upgrade_recovery.py"
python3 "$repo_dir/tools/tests/test_esp_merged_firmware.py"
python3 "$repo_dir/tools/tests/test_p4_ai_playback.py"
# Includes face diagnostics and TAG priority: tagged music stays static, default PCM animates.
python3 "$repo_dir/tools/tests/test_playback_waveform.py"
# Received vs retained emotion, protocol boundaries and snapshot synchronization.
python3 "$repo_dir/tools/tests/test_ai_face_trace.py"
python3 "$repo_dir/tools/tests/test_wake_audio_boundary.py"
python3 "$repo_dir/tools/tests/test_wake_ack_overlap.py"
python3 "$repo_dir/tools/tests/test_bk_release_traces.py"
python3 "$repo_dir/tools/tests/test_esp_ai_playout.py"
python3 "$repo_dir/tools/tests/test_esp_uplink_freshness.py"
python3 "$repo_dir/tools/tests/test_serial_command_parity.py"
python3 "$repo_dir/tools/tests/test_media_queue_policy.py"
python3 "$repo_dir/tools/tests/test_bk_button_log_levels.py"
python3 "$repo_dir/tools/tests/test_bk_heartbeat_trace.py"
python3 "$repo_dir/tools/tests/test_bk_critical_lr_snapshot.py"
python3 "$repo_dir/tools/tests/test_bk_scheduler_snapshot.py"
python3 "$repo_dir/tools/tests/test_bk_event_reentry.py"
python3 "$repo_dir/tools/tests/test_bk_heartbeat_sram.py"
python3 "$repo_dir/tools/tests/test_bk_heartbeat_timeout.py"
python3 "$repo_dir/tools/tests/test_bk_sdk_upgrade.py"
python3 "$repo_dir/tools/tests/test_tirtc_runtime_version.py"
python3 "$repo_dir/tools/tests/test_bk_ipc_boot_stack.py"
python3 "$repo_dir/tools/tests/test_bk_cp_tx_buffer_copy.py"
python3 "$repo_dir/tools/tests/test_bk_wifi_tx_ownership.py"
python3 "$repo_dir/tools/tests/test_bk_sta_rejoin.py"
python3 "$repo_dir/tools/tests/test_bk_mic_dma.py"
python3 "$repo_dir/tools/tests/test_shared_ui_icons.py"
python3 "$repo_dir/tools/tests/test_s3_product_regressions.py"
python3 "$repo_dir/tools/tests/test_ai_global_mute_feedback.py"
python3 "$repo_dir/tools/tests/test_call_camera_feedback.py"
python3 "$repo_dir/tools/tests/test_temperature_font_symbols.py"
python3 "$repo_dir/tools/tests/test_font_provenance.py"
python3 "$repo_dir/tools/tests/test_s3_room_refresh.py"
python3 "$repo_dir/tools/tests/test_s3_async_regressions.py"
# Includes mute/PTT/session/transport changes during S3 encoding (A-law and Opus).
python3 "$repo_dir/tools/tests/test_s3_opus_media.py"
python3 "$repo_dir/tools/tests/test_s3_opus_packet_duration.py"
python3 "$repo_dir/tools/tests/test_audio_packet_trace.py"
python3 "$repo_dir/tools/tests/test_audio_trace_analyzer.py"
# AI canonical alaw, legacy alias, admission failures and bounded diagnostics.
python3 "$repo_dir/tools/tests/test_cores3_ai_g711.py"
python3 "$repo_dir/tools/tests/test_lckfb_s3_ai_16k_alaw.py"
python3 "$repo_dir/tools/tests/test_ui_status_budget.py"
python3 "$repo_dir/tools/tests/test_ui_refresh_observation.py"
python3 "$repo_dir/tools/tests/test_task_diag.py"
python3 "$repo_dir/tools/tests/test_s3_runtime_recovery.py"
python3 "$repo_dir/tools/tests/test_p4_ui_video_timer.py"
bash "$repo_dir/firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/tools/check_aec_policy.sh"
python3 "$repo_dir/tools/tests/test_s3_playback_drain.py"
python3 "$repo_dir/tools/tests/test_s3_audio_cadence.py"
python3 "$repo_dir/tools/tests/test_s3_audio_capture.py"
python3 "$repo_dir/tools/tests/test_s3_audio_observation.py"
python3 "$repo_dir/tools/tests/test_s3_jpeg_performance.py"
python3 "$repo_dir/tools/tests/test_s3_h5_cadence.py"
python3 "$repo_dir/tools/tests/test_s3_main_key.py"
python3 "$repo_dir/tools/tests/test_s3_voip_audio.py"
# Directional profile and per-room media selection through both call directions.
python3 "$repo_dir/tools/tests/test_s3_audio_calls.py"
python3 "$repo_dir/platforms/esp-idf/waveshare_p4/tools/test_incoming_call_media.py"
python3 "$repo_dir/tools/tests/test_device_call_subscriptions.py"
python3 "$repo_dir/tools/tests/test_call_wideband_trial.py"
python3 "$repo_dir/tools/tests/test_default_video_call.py"
python3 "$repo_dir/tools/tests/test_serial_ep_override.py"
python3 "$repo_dir/tools/tests/test_serial_ntp_server.py"
python3 "$repo_dir/tools/tests/test_console_recovery.py"
python3 "$repo_dir/tools/tests/test_recovery_identity.py"
python3 "$repo_dir/tools/tests/test_identity_record.py"
python3 "$repo_dir/tools/tests/test_h5_talkback.py"
python3 "$repo_dir/tools/tests/test_h5_four_viewers.py"
python3 "$repo_dir/tools/tests/test_video_stream_routing.py"
python3 "$repo_dir/tools/tests/test_video_congestion.py"
# P4 device CALL MJPEG VGA/8 fps and WeChat VoIP H.264 QVGA/15 fps.
python3 "$repo_dir/tools/tests/test_p4_fixed_call_bitrate.py"
python3 "$repo_dir/tools/tests/test_p4_call_mjpeg.py"
python3 "$repo_dir/tools/tests/test_p4_video_quality.py"
python3 "$repo_dir/tools/tests/test_p4_hosted_tx.py"
python3 "$repo_dir/tools/tests/test_p4_sdio_tx_fairness.py"
python3 "$repo_dir/tools/tests/test_p4_board_probe.py"
python3 "$repo_dir/tools/tests/test_p4_link_diagnostics.py"
python3 "$repo_dir/tools/tests/test_p4_native_vga.py"
python3 "$repo_dir/tools/tests/test_p4_uplink_half_scale.py"
python3 "$repo_dir/tools/tests/test_p4_packed_mjpeg_rgb565.py"
python3 "$repo_dir/tools/tests/test_p4_packed_mjpeg_uyvy.py"
python3 "$repo_dir/tools/tests/test_p4_camera_snapshot.py"
python3 "$repo_dir/tools/tests/test_p4_csi_capture_format.py"
python3 "$repo_dir/tools/tests/test_p4_direct_i420.py"
python3 "$repo_dir/tools/tests/test_p4_mjpeg_fit.py"
python3 "$repo_dir/tools/tests/test_pipeline_diag.py"
python3 "$repo_dir/tools/tests/test_p4_sdk_link.py"
python3 "$repo_dir/tools/tests/test_p4_tirtc_stack.py"
python3 "$repo_dir/tools/tests/test_s3_sdk_link.py"
python3 "$repo_dir/tools/tests/test_call_link_analyzer.py"
python3 "$repo_dir/tools/tests/test_p4_hosted_rx_transfer.py"
python3 "$repo_dir/tools/tests/test_p4_audio_scheduling.py"
python3 "$repo_dir/tools/tests/test_p4_video_scheduling.py"
python3 "$repo_dir/tools/tests/test_p4_video_submit_probe.py"
python3 "$repo_dir/tools/tests/test_p4_video_stale.py"
python3 "$repo_dir/tools/tests/test_p4_video.py"
python3 "$repo_dir/tools/tests/test_firmware_versions.py"
# Includes M5/MGKFB release namespaces and corrupt-asset rejection.
python3 "$repo_dir/tools/tests/test_release_identity.py"
python3 "$repo_dir/tools/tests/test_download_index.py"
python3 "$repo_dir/tools/tests/test_boot_identity.py"
# Includes shared Beken output directories and profile/variant identity guards.
python3 "$repo_dir/tools/tests/test_validation_packaging.py"
python3 "$repo_dir/tools/tests/test_audio_recognition.py"
python3 "$repo_dir/tools/tests/test_recognition_pcm_player.py"
python3 "$repo_dir/tools/tests/test_recognition_wav16.py"
python3 "$repo_dir/tools/tests/test_p4_recognition.py"
python3 "$repo_dir/tools/tests/test_s3_raw_recognition.py"
if [[ "$shard" == all ]]; then
    bash "$repo_dir/tools/run_host_tests.sh"
fi
python3 "$repo_dir/platforms/esp-idf/waveshare_p4/tools/test_video_regions.py"
python3 "$repo_dir/platforms/esp-idf/waveshare_p4/tools/test_media_performance_log.py"
python3 "$repo_dir/platforms/esp-idf/waveshare_p4/tools/test_call_cleanup.py"
python3 "$repo_dir/platforms/esp-idf/waveshare_p4/tools/test_video_pack.py"
python3 "$repo_dir/platforms/esp-idf/waveshare_p4/tools/test_voip_profile.py"
python3 "$repo_dir/platforms/esp-idf/waveshare_p4/tools/verify_downlink_capture.py"
# Includes 504 emotion segment combinations, captured same-group music TAG expiry,
# partial/neutral preservation,
# 2,048 UTF-8 caption boundaries and 10,000 protocol/history rounds.
python3 "$repo_dir/tools/run_c_sanitizers.py"
python3 "$repo_dir/tools/product_coverage.py"
python3 "$repo_dir/tools/build.py" --validate
if [[ "$shard" != docs ]]; then
# Compile HAL contracts as separate translation units without linking backends.
hal_contracts=(-I"$repo_dir/hal/include" -I"$repo_dir/port/include" -Wall -Wextra -Werror -fsyntax-only
               "$repo_dir/hal/tests/audio_aec_contract.c" "$repo_dir/hal/tests/audio_handoff_contract.c"
               "$repo_dir/hal/tests/pixel_format_contract.c"
               "$repo_dir/hal/tests/video_encoder_contract.c"
               "$repo_dir/hal/tests/video_decoder_contract.c"
               "$repo_dir/hal/tests/tensor_contract.c")
cc -std=c11 "${hal_contracts[@]}"
c++ -std=c++17 -x c++ "${hal_contracts[@]}"
# Check both public media endpoints without linking a codec or device.
media_contracts=(-I"$repo_dir/core/media/include" -Wall -Wextra -Werror -fsyntax-only
                 "$repo_dir/core/media/tests/control_contract.c" "$repo_dir/core/media/tests/frame_contract.c")
cc -std=c11 "${media_contracts[@]}"
c++ -std=c++17 -x c++ "${media_contracts[@]}"
# Compile the RTC frame bridge against the standard frame API, without a vendor SDK.
bridge_contract=(-I"$repo_dir/net/api/include" -I"$repo_dir/net/rtc/include" -I"$repo_dir/core/media/include"
                 -I"$repo_dir/port/include" -Wall -Wextra -Werror -fsyntax-only
                 "$repo_dir/net/api/tests/cloud_media_bridge_contract.c")
cc -std=c11 "${bridge_contract[@]}"
c++ -std=c++17 -x c++ "${bridge_contract[@]}"
# Check the asynchronous lease declarations and the legacy activity API together.
lease_contract=(-I"$repo_dir/common/framework/include" -I"$repo_dir/port/include" -I"$repo_dir/port/host/include"
                -Wall -Wextra -Werror -pedantic-errors -fsyntax-only
                "$repo_dir/common/framework/tests/resource_lease_contract.c")
cc -std=c11 "${lease_contract[@]}"
c++ -std=c++17 -x c++ "${lease_contract[@]}"
# Check ui_surface.h strictly standalone (no port/, hal/, net/ or SDK include paths),
# plus ui_contract.h v3 and cloud_service.h multi-WeChat / binding exp contracts.
ui_surface_contract=(-I"$repo_dir/common/framework/include"
                     -Wall -Wextra -Werror -pedantic-errors -fsyntax-only
                     "$repo_dir/common/framework/tests/ui_surface_contract_test.c")
cc -std=c11 "${ui_surface_contract[@]}"
c++ -std=c++17 -x c++ "${ui_surface_contract[@]}"
ui_v3_contract=(-I"$repo_dir/common/framework/include" -I"$repo_dir/port/include"
                -Wall -Wextra -Werror -pedantic-errors -fsyntax-only
                "$repo_dir/core/desk/tests/ui_contract_test.c")
cc -std=c11 "${ui_v3_contract[@]}"
c++ -std=c++17 -x c++ "${ui_v3_contract[@]}"
cloud_service_contract=(-I"$repo_dir/net/api/include" -I"$repo_dir/port/include"
                        -Wall -Wextra -Werror -pedantic-errors -fsyntax-only
                        "$repo_dir/net/api/tests/cloud_service_contract_test.c")
cc -std=c11 "${cloud_service_contract[@]}"
c++ -std=c++17 -x c++ "${cloud_service_contract[@]}"
fi
# 3.0 layer boundaries: layout, dependency matrix, iron rules, ledger, manifests, skills and public docs.
python3 "$repo_dir/tools/diagnostics/thread_inventory.py"
python3 "$repo_dir/tools/tests/test_check_threads.py"
python3 "$repo_dir/tools/check_3_0_boundaries.py"
python3 "$repo_dir/tools/tests/test_check_3_0_boundaries.py"
python3 "$repo_dir/tools/tests/test_p0_boundary_matrix.py"
# GitHub 关卡：提交卫生（密钥与未登记二进制）以及受保护路径、模板与 CODEOWNERS。
python3 "$repo_dir/tools/check_commit_hygiene.py"
python3 "$repo_dir/tools/tests/test_github_guardrails.py"
# 公开文档红线与本地 PR 一键自查回归测试。
python3 "$repo_dir/tools/check_docs_redlines.py"
python3 "$repo_dir/tools/tests/test_pr_ready.py"
python3 "$repo_dir/tools/check_firmware_layout.py"
python3 "$repo_dir/tools/tests/test_firmware_layout.py"
# 3.0 manifest-driven config: committed generated files match board + product manifests.
python3 "$repo_dir/tools/generate_3_0_config.py" --all --check
python3 "$repo_dir/tools/tests/test_generate_3_0_config.py"
# TiRTC: official release-site packages only, SHA-256 per package, no library in the tree.
python3 "$repo_dir/tools/tirtc_sources.py" check
python3 "$repo_dir/tools/tests/test_tirtc_sources.py"
# DCO sign-off and third-party license admission checks.
python3 "$repo_dir/tools/tests/test_check_dco.py"
python3 "$repo_dir/tools/tests/test_check_licenses.py"
# Boards that keep a factory system: flash the app slot only, check the partition table
# and the table read back from the board (offset, capacity, neighbours, magic, MD5).
python3 "$repo_dir/tools/tests/test_app_only_flash.py"
python3 "$repo_dir/tools/tests/test_product_registry.py"
git -C "$repo_dir" diff --check


python3 "$repo_dir/tools/tests/test_esp_contact_identity.py"
python3 "$repo_dir/tools/tests/test_esp_startup_recovery.py"

python3 "$repo_dir/tools/tests/test_configuration_transactions.py"
python3 "$repo_dir/tools/tests/test_bk_mic_abort.py"

python3 "$repo_dir/tools/tests/test_esp_wifi_recovery.py"
python3 "$repo_dir/tools/tests/test_wifi_portal_restart.py"
python3 "$repo_dir/tools/tests/test_bk_sdk_audio_lifecycle.py"

echo "XiaoTai repository checks passed"
