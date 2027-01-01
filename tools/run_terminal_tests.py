#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the integrated peripherals and portable services on a Linux host."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

import build_linux

ROOT = Path(__file__).resolve().parents[1]
BASE = "port/host/os.c port/host/mem.c"
HAL = "port/linux/chip.c port/linux/av_streams.c hal/src/hal.c hal/src/integrated_av.c -DXIAOTAI_HAL_INTEGRATED_AV=1 -DXIAOTAI_HAL_AUDIO_TIMING=1"
MEDIA = "core/media/src/g711.c core/media/src/resample.c"
SCALE = "hal/src/video_decoder.c"
JSON = "common/json/src/json_parse.c common/json/src/json_query.c common/json/src/json_write.c"
CLOUD_COMMON = (f"{JSON} net/api/src/api.c net/discovery/src/discovery.c net/discovery/src/endpoint_url.c "
         "net/api/src/api_http.c net/api/src/cloud_service.c net/api/src/cloud_requests.c "
         "net/api/src/cloud_notices.c net/api/src/cloud_voip.c "
         "net/api/src/cloud_binding.c net/api/src/cloud_hw_ctrl.c net/api/src/cloud_rtc.c "
         "net/api/src/cloud_rtc_control.c net/api/src/cloud_rtc_notifications.c net/api/src/cloud_recognition.c "
         "net/api/src/recognition_json.c -DXIAOTAI_CLOUD_RECOGNITION=1 -Inet/signaling/include "
         "net/signaling/src/signal_scan.c net/signaling/src/presence.c ")
PACKET = (f"{CLOUD_COMMON} port/host/http.c port/host/mqtt.c port/common/mqtt_config.c port/common/mqtt_stop.c port/common/http_rules.c port/host/digest.c "
          "port/common/clock_gate.c port/linux/clock.c")
CLOUD = (f"{CLOUD_COMMON} "
         "port/linux/http.c port/common/http_rules.c port/linux/mqtt.c port/common/mqtt_config.c port/common/mqtt_stop.c "
         "port/host/digest.c port/common/clock_gate.c port/linux/clock.c")
FRAMEWORK = ("common/framework/src/framework.c common/framework/src/settings.c common/framework/src/commands.c "
             "port/common/kv_worker.c port/host/kv_memory.c port/common/log_gate.c port/common/log_store.c "
             "port/host/sys.c port/host/diag.c port/host/scratch.c")
IO_STREAM = "-DXIAOTAI_MEDIA_STREAM_IO=1 core/media/src/pipeline.c core/media/stream/video_io.c core/media/stream/prompt.c core/media/sense/speech.c core/media/stream/ingress.c core/media/stream/stream.c core/media/stream/pcm.c core/media/stream/h264.c"
VISION = ("core/media/vision/worker.c core/media/vision/image_model.c hal/src/tensor.c "
          "-Icore/media_plugins/companion core/media_plugins/companion/analyzer.c "
          "core/media_plugins/companion/vision_flame.c core/media_plugins/companion/detector.c "
          "-DXIAOTAI_MEDIA_SCENE=1 -DXIAOTAI_MEDIA_IMAGE_ANALYSIS=1 "
          "-DXIAOTAI_HAL_AUDIO_TIMING=1 -DXT_IMAGE_MODEL_SLOT=1")
SOUND = ("core/media/sense/listener.c core/media/sense/speech.c core/media/sense/capture.c "
         "core/media/sense/wake.c")
def sources(folder, skip=()):
    return " ".join(p.relative_to(ROOT).as_posix() for p in sorted((ROOT / folder).glob("*.c")) if p.name not in skip)


STATION = (f"net/linux/tests/managed_test.c net/linux/station.c -Wl,--wrap=xiaotai_event_emit net/linux/managed.c net/linux/udp.c net/linux/probe.c "
           f"{sources('net/src', ('portal.c', 'portal_json.c', 'captive_dns.c', 'probe_v2.c'))} "
           f"{sources('common/at/src')} {sources('common/eventlog/src')} {FRAMEWORK} {JSON} "
           "port/common/console_text.c port/host/console.c port/host/digest.c port/host/http.c port/common/http_rules.c hal/src/hal.c "
           "-DCONFIG_XIAOTAI_NET_PROVISION_PORTAL=0 -DCONFIG_XIAOTAI_NET_PROVISION_SERIAL=0 "
           "-DCONFIG_XIAOTAI_NET_WORKER_STACK_BYTES=262144 -ffunction-sections -Wl,--gc-sections")
TESTS = {
    "observation": ("core/live/tests/live_session_observe_test.c core/live/src/live_session_observe.c "
                    "core/desk/companion/scene_evidence.c core/desk/companion/vision_rules.c "
                    "core/desk/companion/vision_alarm.c -DXT_WAKE_MODEL=1 "
                    "-DXIAOTAI_LIVE_PACKET_AUDIO=1 -DXIAOTAI_LIVE_LOCAL_UI=1 -Icore/live/src "
                    "-Icore/ai_chat/include -Icore/cloud/include -Icore/room/include -Icore/desk/companion "
                    "-Icore/identity/src -Wl,--wrap=xiaotai_time_us", []),
    "sound_worker": ("core/live/tests/live_session_sound_test.c core/live/src/live_session_sound.c "
                     "core/desk/companion/sound_results.c core/desk/companion/sound_worker.c "
                     "-DXIAOTAI_LIVE_PACKET_AUDIO=1 -DXIAOTAI_LIVE_LOCAL_UI=1 -Icore/live/src "
                     "-Icore/ai_chat/include -Icore/cloud/include -Icore/room/include -Icore/desk/companion "
                     "-Wl,--wrap=xiaotai_time_us -Wl,--wrap=xiaotai_task_exit", []),
    "local_handoff": ("core/live/tests/live_session_watch_test.c core/live/src/live_session_watch.c "
                      "-DXIAOTAI_LIVE_PACKET_AUDIO=1 -DXIAOTAI_LIVE_LOCAL_UI=1 -Icore/live/src "
                      "-Icore/ai_chat/include -Icore/cloud/include -Icore/room/include -Icore/desk/companion "
                      "-Wl,--wrap=xiaotai_time_us", []),
    "sound_results": ("core/desk/companion/sound_results_test.c core/desk/companion/sound_results.c "
                      "-Icore/desk/companion -ffunction-sections -Wl,--gc-sections", []),
    "ai_turn": (f"tests/host/terminal/turn_test.c net/api/src/cloud_ai_wire.c {JSON} "
                "-Inet/api/src -DXIAOTAI_LIVE_PACKET_AUDIO=1", []),
    "call_inputs": ("core/live/tests/live_session_inputs_test.c core/live/src/live_session_inputs.c "
                    "-DXIAOTAI_LIVE_PACKET_AUDIO=1 -DXIAOTAI_LIVE_LOCAL_UI=1 -Icore/live/src "
                    "-Icore/ai_chat/include -Icore/cloud/include -Icore/room/include", []),
    "touch": ("port/linux/tests/touch_test.c port/linux/rv1106/touch.c -Iport/linux/include "
              "-DXT_TOUCH_WIDTH=800 -DXT_TOUCH_HEIGHT=480 -Wl,--wrap=ioctl", []),
    "device": ("port/linux/tests/device_test.c port/linux/rv1106/attach.c -Iport/linux -Wl,-ldl", []),
    "scope": ("common/framework/tests/task_scope_test.c "
              "-Wl,--wrap=xiaotai_signal_give -Wl,--wrap=xiaotai_signal_take "
              "-Wl,--wrap=xiaotai_delay_ms -Wl,--wrap=xiaotai_mem_calloc -Wl,--wrap=xiaotai_mem_free "
              "-Wl,--wrap=xiaotai_signal_init -Wl,--wrap=xiaotai_signal_deinit -Wl,--wrap=xiaotai_task_create", []),
    "tasks": ("port/linux/tests/task_lifetime_test.c", []),
    "mqtt_cycles": ("port/linux/tests/mqtt_lifecycle_test.c -Wl,--wrap=mosquitto_loop_write -Wl,--wrap=mosquitto_connect -Wl,--wrap=mosquitto_subscribe_multiple "
                    "-Wl,--wrap=mosquitto_publish -Wl,--wrap=mosquitto_publish_callback_set port/linux/mqtt.c port/common/mqtt_config.c port/common/mqtt_stop.c", ["libmosquitto"]),
    "surface": ("-Iapp/companion_ui/src app/companion_ui/tests/render_context_test.c "
                "app/companion_ui/src/render_context.c", []),
    "station_values": ("net/tests/live_profiles_test.c net/src/live_profiles.c -DXIAOTAI_LIVE_LOCAL_UI=1", []),
    "cover": ("hal/tests/managed/cover_test.c hal/src/scaler.c port/linux/cover_stream.c "
              "-Ihal/adapters -Iport/linux/include -Iport/linux -DXIAOTAI_HAL_SCALER=1", []),
    "queue": ("core/media/tests/terminal_queue_test.c", []),
    "station": (STATION, []),
    "console": ("port/linux/tests/console_test.c port/common/console_text.c port/linux/console.c", []),
    "media_lease": ("port/linux/tests/media_lease_test.c port/linux/rv1106/media_lease.c", []),
    "process": ("port/linux/tests/process_test.c port/linux/process.c", []),
    "local": ("port/linux/tests/local_test.c port/linux/local.c port/host/sys.c", []),
    "sound": (f"core/media/tests/sound_test.c {SOUND} -Wl,--wrap=xiaotai_mem_calloc", []),
    "evidence": ("core/desk/companion/scene_evidence_test.c core/desk/companion/scene_evidence.c "
                 "core/desk/companion/vision_rules.c core/desk/companion/vision_alarm.c", []),
    "vision": (f"core/media/tests/vision_test.c {IO_STREAM} {MEDIA} {VISION} -Wl,--wrap=xt_detector_open", ["opus"]),
    "packet": (f"net/api/tests/cloud_packet_test.c net/api/tests/cloud_packet_replay.c {PACKET} {FRAMEWORK} "
               "port/common/console_text.c port/host/console.c -DXIAOTAI_CLOUD_TIRTC=1 -DXIAOTAI_LIVE_PACKET_AUDIO=1 "
               "-ffunction-sections -Wl,--gc-sections "
               "-Wl,--wrap=xiaotai_clock_synced,--wrap=xiaotai_clock_unix_ms,--wrap=xiaotai_random", []),
    "cloud": (f"net/api/tests/linux_cloud_test.c net/api/tests/cloud_packet_replay.c {CLOUD} {FRAMEWORK} port/common/console_text.c port/host/console.c "
              "-Inet/rtc/tirtc/include -Inet/rtc/include -DXIAOTAI_CLOUD_TIRTC=1 -DXIAOTAI_LIVE_PACKET_AUDIO=1 "
              "-ffunction-sections -Wl,--gc-sections", ["libcurl", "libmosquitto"]),
    "http_stream": ("port/linux/tests/http_stream_test.c port/linux/http.c port/common/http_rules.c", ["libcurl"]),
    "transport": ("port/linux/tests/transport_test.c -Wl,--wrap=curl_slist_append -Wl,--wrap=curl_slist_free_all -Wl,--wrap=free port/linux/http.c port/common/http_rules.c port/linux/mqtt.c port/common/mqtt_config.c port/common/mqtt_stop.c", ["libcurl", "libmosquitto"]),
    "kv": ("port/linux/tests/kv_file_test.c port/linux/kv_file.c", []),
    "kv_legacy": ("port/linux/tests/legacy_store_test.c port/linux/rv1106/legacy_store.c port/linux/kv_file.c", ["libcjson"]),
    "integrated_av": (f"hal/tests/integrated_av_test.c {HAL} port/common/log_gate.c port/linux/panel_stream.c hal/src/panel.c hal/src/surface.c "
                      "hal/src/integrated_entry.c -DXIAOTAI_PORT_DISPLAY=1 -DXIAOTAI_PORT_TOUCH=1 -DXIAOTAI_HAL_PANEL=1", []),
    "stream": (f"core/media/tests/stream_test.c -Wl,--wrap=xiaotai_hal_audio_output {IO_STREAM} {HAL} {MEDIA}", ["opus"]),
    "canvas": (f"core/media/tests/canvas_test.c core/media/stream/canvas.c {SCALE}", ["libjpeg"]),
}


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sanitize", action="store_true")
    ap.add_argument("--native", action="store_true", help="use Linux task, timer, queue and memory ports")
    ap.add_argument("--available", action="store_true", help="report and skip missing optional host packages")
    ap.add_argument("--case", choices=TESTS, action="append")
    ap.add_argument("--jobs", type=int, default=1)
    args = ap.parse_args()
    if args.jobs < 1:
        ap.error("--jobs must be positive")
    with tempfile.TemporaryDirectory(prefix="terminal-") as folder:
        build = Path(folder)
        build_linux.stage(ROOT / "boards/luckfox/pico-ultra-w/board.json",
                          ROOT / "products/companion/product.json", build)
        include = ["net/include", "net/src", "common/at/include", "common/eventlog/include", "port/include", "port/common", "port/host/include", "hal/include",
                   "net/api/include", "net/discovery/include", "common/json/include", "common/framework/include", "common/framework/internal", "core/media/include",
                   "core/desk/include", "core/desk/companion", "core/identity/include", "net/rtc/include",
                   "net/rtc/tirtc/include", "platforms/common/include"]
        flags = ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-UNDEBUG", "-pthread"]
        if args.sanitize:
            flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer", "-fno-pie"]
        for name in args.case or TESTS:
            files, deps = TESTS[name]
            binary = build / name
            extra = []
            compile_deps = []
            if deps:
                try:
                    found = subprocess.check_output(["pkg-config", "--libs", *deps], text=True)
                    compile_deps = shlex.split(subprocess.check_output(
                        ["pkg-config", "--cflags", *deps], text=True))
                except (FileNotFoundError, subprocess.CalledProcessError):
                    if not args.available:
                        raise
                    print(f"SKIP {name} needs {' '.join(deps)}", file=sys.stderr)
                    continue
                extra = shlex.split(found)
            cc = shlex.split(os.environ.get("CC", "cc"))
            native = args.native or name in {"tasks", "mqtt_cycles"}
            # Surface OOM injection and the in-memory MQTT broker both need
            # the host allocation ledger, even when exercising Linux tasks.
            host_memory = name == "surface" or "port/host/mqtt.c" in files.split()
            allocator = "port/host/mem.c" if host_memory else "port/linux/mem.c"
            base = f"port/linux/os.c {allocator}" if native else BASE
            units = (files + " " + base).split()
            options = [f for f in units if f.startswith("-") and not f.startswith("-Wl,")]
            includes = ["-I" + p for p in include]
            if name in {"integrated_av", "stream", "device"}:
                includes.extend(["-I" + str(build / "generated"), "-Iport/linux/include", "-Ihal/adapters"])
            sources = [f for f in units if not f.startswith("-")]

            if "port/host/sys.c" not in sources and "core/media/" in files:
                sources.append("port/host/sys.c")
            if "common/framework/src/framework.c" in sources:
                sources.append("common/framework/src/task_scope.c")
            elif name in {"scope", "stream", "canvas", "sound", "vision"}:
                sources.extend(["common/framework/src/task_scope.c", "tests/host/terminal/standalone_scope.c"])
            if name == "integrated_av":
                sources.append((build / "generated/xiaotai_board_gen.c").as_posix())

            def compile_unit(source):
                obj = build / (name + "-" + source.replace("/", "_") + ".o")
                cmd = cc + flags + includes + options + compile_deps + ["-c", source, "-o", str(obj)]
                subprocess.run(cmd, cwd=ROOT, check=True)
                return str(obj)

            with ThreadPoolExecutor(max_workers=args.jobs) as pool:
                objects = list(pool.map(compile_unit, sources))
            link = [f for f in units if f.startswith("-Wl,")]
            if args.sanitize:
                link.append("-no-pie")
            subprocess.run(cc + flags + link + objects + extra + ["-lm", "-o", str(binary)], cwd=ROOT, check=True)
            if name == "cloud":
                from tests.terminal_cloud import exercise
                exercise(binary)
                continue
            subprocess.run([str(binary)], cwd=ROOT, check=True, timeout=40)
            if name == "packet":
                subprocess.run([str(binary), "inline"], cwd=ROOT, check=True, timeout=40)


if __name__ == "__main__":
    main()
