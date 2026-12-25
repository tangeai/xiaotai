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
BASE = "port/host/os.c port/host/mem.c port/linux/worker.c"
HAL = "port/linux/av_streams.c hal/src/hal.c hal/src/integrated_av.c -DXIAOTAI_HAL_INTEGRATED_AV=1"
MEDIA = "core/media/src/g711.c core/media/src/resample.c"
SCALE = "hal/src/scaler.c -DXIAOTAI_HAL_SCALER=1 port/linux/rv1106/scaler.c"
JSON = "common/json/src/json_parse.c common/json/src/json_query.c common/json/src/json_write.c"
API = (f"net/api/src/api.c net/discovery/src/discovery.c net/discovery/src/endpoint_url.c {JSON} "
       "net/api/async/protocol.c net/api/async/wire.c")
BINDING = "net/api/async/access_store.c net/api/async/binding.c net/api/async/service_session.c"
CLOUD = (f"{API} {BINDING} net/api/src/api_http.c net/api/async/cloud.c net/api/async/channel.c "
         "net/api/async/service_actions.c net/api/async/service_profile.c "
         "net/api/async/analysis.c net/api/async/analysis_parse.c "
         "port/linux/http.c port/common/http_rules.c port/linux/mqtt.c port/common/mqtt_config.c port/common/mqtt_stop.c "
         "port/host/sys.c port/host/digest.c port/common/clock_gate.c port/linux/clock.c")
FRAMEWORK = ("common/framework/src/framework.c common/framework/src/settings.c common/framework/src/commands.c "
             "port/common/kv_worker.c port/host/kv_memory.c port/common/log_gate.c port/common/log_store.c "
             "port/host/sys.c port/host/diag.c port/host/scratch.c")
IDENTITY = " ".join(str(p.relative_to(ROOT)) for p in sorted((ROOT / "core/identity/src").glob("*.c")))
SESSION = (f"app/status_panel/companion/src/console.c {JSON} tests/host/terminal/session_test.c core/cloud/src/first_bind.c core/desk/companion/approval.c core/desk/companion/model.c core/desk/companion/access.c "
           "core/desk/companion/intents.c core/desk/companion/ui_state.c core/desk/companion/ui_contract.c core/desk/companion/provisioning.c "
           f"core/desk/companion/leases.c core/desk/companion/session.c core/desk/companion/invitations.c core/desk/companion/conversation.c core/desk/companion/room.c "
           f"core/desk/companion/monitor.c core/desk/companion/recognition.c core/desk/companion/vision_alarm.c "
           f"tests/host/terminal/monitor_fake.c core/desk/companion/preferences.c port/host/digest.c {FRAMEWORK} {IDENTITY} port/linux/clock.c port/common/clock_gate.c "
           "-ffunction-sections -Wl,--gc-sections")
VISION = ("core/media/vision/worker.c core/media/vision/vision_rules.c core/media/vision/vision_flame.c "
          "hal/src/inference.c -DXIAOTAI_HAL_INFERENCE=1 port/linux/rv1106/vision_person.c")
SOUND = ("core/media/sense/listener.c core/media/sense/speech.c core/media/sense/capture.c "
         "core/media/sense/wake.c")
def sources(folder, skip=()):
    return " ".join(p.relative_to(ROOT).as_posix() for p in sorted((ROOT / folder).glob("*.c")) if p.name not in skip)


STATION = (f"net/linux/tests/managed_test.c net/linux/managed.c net/linux/udp.c net/linux/probe.c "
           f"{sources('net/src', ('portal.c', 'portal_json.c', 'captive_dns.c', 'probe_v2.c'))} "
           f"{sources('common/at/src')} {sources('common/eventlog/src')} {FRAMEWORK} {JSON} "
           "port/common/console_text.c port/host/console.c port/host/digest.c port/host/http.c port/common/http_rules.c hal/src/hal.c "
           "-DCONFIG_XIAOTAI_NET_PROVISION_PORTAL=0 -DCONFIG_XIAOTAI_NET_PROVISION_SERIAL=0 "
           "-DCONFIG_XIAOTAI_NET_WORKER_STACK_BYTES=262144 -ffunction-sections -Wl,--gc-sections")
TESTS = {
    "device": ("port/linux/tests/device_test.c port/linux/rv1106/attach.c -Iport/linux -Wl,-ldl", []),
    "tasks": ("port/linux/tests/task_lifetime_test.c", []),
    "access": ("net/api/tests/async/access_store_test.c net/api/async/access_store.c", []),
    "binding": (f"-Wl,--wrap=xiaotai_mem_calloc net/api/tests/async/binding_test.c {API} {BINDING} port/host/http.c port/common/http_rules.c port/host/sys.c port/host/digest.c "
                "port/common/clock_gate.c port/linux/clock.c", ["libcjson"]),
    "mqtt_cycles": ("port/linux/tests/mqtt_lifecycle_test.c -Wl,--wrap=mosquitto_loop_write -Wl,--wrap=mosquitto_connect -Wl,--wrap=mosquitto_subscribe_multiple port/linux/mqtt.c port/common/mqtt_config.c port/common/mqtt_stop.c", ["libmosquitto"]),
    "surface": ("common/framework/tests/surface_alloc_test.c common/framework/src/surface_buffer.c "
                "-Wl,--wrap=xiaotai_mem_alloc", []),
    "runtime": ("tests/host/terminal/assembly_test.c core/cloud/assembly/live_start.c -DXIAOTAI_LIVE_POLL=1 core/desk/companion/assembly.c -Icore/desk/companion", []),
    "connectivity": ("net/api/tests/async/connectivity_test.c net/api/async/connectivity.c", []),
    "station": (STATION, []),
    "console": ("port/linux/tests/console_test.c port/common/console_text.c port/linux/console.c", []),
    "media_lease": ("port/linux/tests/media_lease_test.c port/linux/rv1106/media_lease.c", []),
    "local": ("port/linux/tests/local_test.c port/linux/local.c", []),
    "sound": (f"core/media/tests/sound_test.c {SOUND} -Wl,--wrap=xiaotai_mem_calloc", []),
    "vision": (f"core/media/tests/vision_test.c core/desk/companion/vision_alarm.c {VISION} -Wl,--wrap=xt_detector_open", []),
    "auto_bind": (f"{SESSION} -Wl,--wrap=xiaotai_kv_get -Wl,--wrap=xiaotai_lease_request -Wl,--wrap=xiaotai_kv_flush", []),
    "session": (f"{SESSION} -DXIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=1 -Wl,--wrap=xiaotai_kv_get -Wl,--wrap=xiaotai_lease_request -Wl,--wrap=xiaotai_kv_flush", []),
    "leases": (f"tests/host/terminal/lease_test.c core/desk/companion/leases.c {FRAMEWORK} -Wl,--wrap=xiaotai_time_us", []),
    "link": ("net/api/tests/async/link_test.c net/api/async/access_store.c net/api/async/link.c net/api/async/wire.c", ["libcjson"]),
    "cloud": (f"net/api/tests/async/cloud_test.c {CLOUD}", ["libcurl", "libcjson", "libmosquitto"]),
    "protocol": (f"net/api/tests/async/protocol_test.c {API} port/host/sys.c port/host/digest.c port/linux/http.c port/common/http_rules.c", ["libcurl", "libcjson"]),
    "transport": ("port/linux/tests/transport_test.c -Wl,--wrap=curl_slist_append -Wl,--wrap=curl_slist_free_all -Wl,--wrap=free port/linux/http.c port/common/http_rules.c port/linux/mqtt.c port/common/mqtt_config.c port/common/mqtt_stop.c", ["libcurl", "libmosquitto"]),
    "kv": ("port/linux/tests/kv_file_test.c port/linux/kv_file.c", ["libcjson"]),
    "integrated_av": (f"hal/tests/integrated_av_test.c {HAL} port/linux/panel_stream.c hal/src/panel.c hal/src/surface.c "
                      "hal/src/integrated_entry.c -DXIAOTAI_HAL_PANEL=1", []),
    "stream": (f"core/media/tests/stream_test.c core/media/stream/ingress.c core/media/stream/stream.c core/media/stream/pcm.c core/media/stream/h264.c {HAL} {MEDIA}", ["opus"]),
    "canvas": (f"core/media/tests/canvas_test.c core/media/stream/ingress.c core/media/stream/canvas.c {SCALE}", ["libjpeg"]),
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
        include = ["net/include", "net/src", "common/at/include", "common/eventlog/include", "app/status_panel/companion/src", "port/include", "port/common", "port/host/include", "hal/include",
                   "net/api/include", "net/discovery/include", "common/json/include", "common/framework/include", "common/framework/internal", "core/media/include",
                   "core/desk/include", "core/desk/companion", "core/identity/include", "net/api/async", "net/rtc/include",
                   "net/rtc/tirtc/include", "platforms/common/include"]
        flags = ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-UNDEBUG", "-pthread"]
        if args.sanitize:
            flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie"]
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
            base = "port/linux/os.c port/linux/mem.c port/linux/worker.c" if native else BASE
            units = (files + " " + base).split()
            if name in {"session", "auto_bind"}:
                compile_deps.extend(["-Icore/desk/src", "-Icore/cloud/src", "-Icore/identity/src"])
            options = [f for f in units if f.startswith("-") and not f.startswith("-Wl,")]
            includes = ["-I" + p for p in include]
            if name in {"integrated_av", "stream", "device"}:
                includes.extend(["-I" + str(build / "generated"), "-Iport/linux/include"])
            sources = [f for f in units if not f.startswith("-")]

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
            if name == "transport":
                from tests.terminal_broker import exercise
                exercise(binary)
                continue
            subprocess.run([str(binary)], cwd=ROOT, check=True, timeout=40)


if __name__ == "__main__":
    main()
