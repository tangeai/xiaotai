#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the shared embedded Linux project in an isolated build directory."""
from __future__ import annotations

import argparse
import json
import re
import os
from pathlib import Path
import subprocess
import tarfile
import sys

import generate_3_0_config as gen
from firmware import wake_words
from linux_inputs import prepare_lvgl, prepare_tirtc


def stage(board: Path, product: Path, build: Path) -> tuple[dict, dict]:
    facts, selection = gen.validate(gen.ROOT, board, product)
    if facts["platform"] != "linux":
        raise gen.ConfigError("choose a registered embedded Linux board")
    if facts["target"] != "rv1106":
        raise gen.ConfigError("no SDK profile for this target")
    baseline = gen.ROOT / "port/linux" / facts["target"] / "third_party/firmware-baseline.json"
    sdk_version = json.loads(baseline.read_bytes())["sdk_corresponding_github_commit"]
    if facts["sdk"] != {"name": "luckfox-pico-buildroot", "version": sdk_version}:
        raise gen.ConfigError("use the SDK pinned by the selected BSP")
    if not {"audio", "display", "touch", "wifi", "camera-h264"} <= set(facts["capabilities"]):
        raise gen.ConfigError("this integrated profile requires audio, display, touch, Wi-Fi and camera")
    devices = facts["peripherals"]
    if (devices["microphone"].get("channels"), devices["speaker"].get("channels")) != (1, 2):
        raise gen.ConfigError("this audio profile requires one input and two output channels")
    screen, cam = devices["display"], devices["camera"]
    expected = (screen.get("width"), screen.get("height"), screen.get("color_bits"),
                cam.get("width"), cam.get("height"), cam.get("codec"),
                devices["microphone"].get("sample_rate_hz"), devices["speaker"].get("sample_rate_hz"))
    if expected != (720, 720, 32, 1280, 720, "h264", 16000, 16000):
        raise gen.ConfigError("board does not match the integrated BSP's display/camera/audio modes")
    if selection["interaction"]["profile"] != "touch-full" or selection["interaction"]["layout"] != "large":
        raise gen.ConfigError("this panel requires touch-full and large")
    if (selection["home"] != "companion" or set(selection["features"]) !=
            {"ai_talk", "call", "wechat", "room", "video_call", "live_view"}):
        raise gen.ConfigError("this terminal adapter requires the companion feature set")
    out = build / "generated"
    gen.run(gen.ROOT, board, product, out, False)
    values = {"DISPLAY_WIDTH": screen["width"], "DISPLAY_HEIGHT": screen["height"],
              "DISPLAY_BPP": screen["color_bits"], "CAMERA_WIDTH": cam["width"],
              "CAMERA_HEIGHT": cam["height"], "PCM_RATE": expected[-1]}
    # The port sees only platform identity and physical facts. Product
    # features remain in the generated product configuration for upper layers.
    version, _ = gen.firmware_version(gen.ROOT)
    identity = {"FIRMWARE_VERSION": version, "BOARD_PLATFORM": facts["platform"],
                "BOARD_TARGET": facts["target"]}
    text = "/* Generated from VERSION and board identity. */\n#pragma once\n"
    text += "".join(f"#define XIAOTAI_{name} {gen.c_string(value)}\n" for name, value in identity.items())
    (out / "xiaotai_platform_config.h").write_bytes(text.encode("ascii"))
    text = "/* Generated from board peripherals. */\n#pragma once\n"
    text += "".join(f"#define XT_{name} {value}u\n" for name, value in values.items())
    (out / "xiaotai_board_gen.h").write_bytes(text.encode("ascii"))
    return facts, selection


def dependency_cache(target: str) -> Path:
    # Downloaded sources must not become part of the port/ layer's include graph.
    return gen.ROOT / "build" / f"{target}-deps"


def configure_dependencies(env: dict, cache: Path) -> None:
    for key, default in (("XT_LVGL_DIR", "lvgl-9.5.0"), ("DEPS_ROOT", "media"),
                         ("KWS_RUNTIME", "kws-runtime"), ("KWS_WORK_ROOT", "kws-build")):
        env[key] = str(Path(env.get(key) or cache / default).resolve())
    env["DEPS"] = str(Path(env.get("DEPS") or Path(env["DEPS_ROOT"]) / "install").resolve())


def stage_xiaozhi(build: Path, tier: str, cache: Path) -> None:
    name = f"xzwk-v1-{tier}.xzwk"
    wake = build / "generated/wake"
    subprocess.run([sys.executable, str(gen.ROOT / "tools/firmware/fetch_xiaozhi_wake_models.py"),
                    "--cache-dir", str(cache), "--model", name,
                    "--embed-out", str(wake / f"xiaozhi_{tier}.c")], check=True)
    # The Linux receipt needs a model profile and runtime identity even
    # when the decoder is built from source instead of an external archive.
    manifest = json.loads((gen.ROOT / "core/media/sense/third_party/xiaozhi-wake/models_manifest.json").read_bytes())
    digest = manifest["models"][name]["sha256"]
    profile = {"name": f"xiaozhi-{tier}", "model_sha256": digest}
    wake.mkdir(parents=True, exist_ok=True)
    (wake / "profile.json").write_text(json.dumps(profile) + "\n", encoding="ascii")
    (wake / "xiaozhi-manifest.txt").write_text(
        f"target=arm\nfloat_abi=hard\nmodel_sha256={digest}\nupstream_commit={manifest['upstream_commit']}\n",
        encoding="ascii")


def main(argv=None):
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--board", required=True, type=Path)
    cli.add_argument("--product", required=True, type=Path)
    cli.add_argument("--out", type=Path)
    cli.add_argument("--generate-only", action="store_true")
    cli.add_argument("--rknn-include", type=Path, default=os.environ.get("RKNN_INCLUDE") or None)
    wake = cli.add_mutually_exclusive_group()
    wake.add_argument("--kws", action="store_true", help="embed the external v9.3 assets (KWS_INPUT)")
    wake.add_argument("--kws-voice-r2", action="store_true", help="embed the repository v9.3 Voice R2 pair")
    wake.add_argument("--kws-xiaozhi", choices=("tiny", "small"), help="embed one verified XZWK model")
    cli.add_argument("--kws-phrase", help="--kws-xiaozhi pronunciation: toneless pinyin or ARPAbet "
                                         "(overrides product wake words, default: ni hao xiao tai)")
    cli.add_argument("--rga", action="store_true", help="enable the optional CMA image scaler")
    cli.add_argument("--package", metavar="LABEL")
    cli.add_argument("--package-dir", type=Path, help="write local packages to this directory")
    args = cli.parse_args(argv)
    if args.kws_phrase is not None:
        if not args.kws_xiaozhi:
            cli.error("--kws-phrase requires --kws-xiaozhi")
        try:
            args.kws_phrase = wake_words.normalize([args.kws_phrase])[0]
        except ValueError as exc:
            cli.error(f"--kws-xiaozhi --kws-phrase: {exc}")
    if args.kws_xiaozhi and args.package:
        cli.error("--kws-xiaozhi is not supported by the Voicute package verifier")
    if args.package_dir and not args.package:
        cli.error("--package-dir requires --package")
    try:
        board, product = args.board.resolve(), args.product.resolve()
        facts, selection = gen.validate(gen.ROOT, board, product)
        wake_kind = "voice-r2" if args.kws_voice_r2 else "legacy" if args.kws else ""
        variant = "-rknn" if args.rknn_include else ""
        if wake_kind:
            variant += "-kws-voice-r2" if args.kws_voice_r2 else "-kws"
        if args.kws_xiaozhi:
            variant += "-kws-xiaozhi-" + args.kws_xiaozhi
        if args.rga:
            variant += "-rga"
        if args.package and not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}", args.package):
            raise gen.ConfigError("invalid deployment label")
        build = (args.out or gen.ROOT / "build" / f'{facts["id"]}-{selection["id"]}{variant}').resolve()
        if build == gen.ROOT or build in gen.ROOT.parents:
            raise gen.ConfigError("use a separate build directory")
        facts, selection = stage(board, product, build)
        print(f'{facts["id"]} + {selection["id"]}: {build}', flush=True)
        profile = gen.ROOT / "port/linux" / facts["target"]
        wake_source = Path(os.environ.get("KWS_INPUT") or profile / ".deps/kws-input").resolve()
        if args.kws_voice_r2:
            wake_source = gen.ROOT / "product/assets/models/nihaoxiaotai/nihaoxiaotai_v9.3_voice_r2_tflite"
        if wake_kind:
            subprocess.run([sys.executable, str(gen.ROOT / "tools/firmware/embed-kws-model.py"), wake_kind,
                            str(wake_source), str(build / "generated/wake")], check=True)
        model_cache = dependency_cache(facts["target"]) / "xiaozhi-wake"
        if args.kws_xiaozhi:
            stage_xiaozhi(build, args.kws_xiaozhi, model_cache)
        if args.generate_only:
            return 0
        if not sys.platform.startswith("linux"):
            raise gen.ConfigError("native toolchain requires a Linux build host")
        sdk, rtc = (os.environ.get(k, "") for k in ("SDK_ROOT", "TIRTC"))
        if not sdk or not rtc:
            raise gen.ConfigError("set SDK_ROOT and TIRTC to the pinned external SDK directories")
        env = dict(os.environ, SDK_ROOT=str(Path(sdk).resolve()), TIRTC=str(Path(rtc).resolve()))
        configure_dependencies(env, dependency_cache(facts["target"]))
        env["KWS_INPUT"] = str(wake_source)
        # Validate explicit, cached and downloaded inputs against the same sources.
        prepare_tirtc(dependency_cache(facts["target"]), Path(env["TIRTC"]))
        local = env.get("LVGL_SOURCE")
        prepare_lvgl(Path(env["XT_LVGL_DIR"]), Path(local).expanduser().resolve() if local else None)
        subprocess.run([sys.executable, str(profile / "tools/setup_sdk.py")],
                       check=True, env=env, cwd=profile)
        for script, extra in (("build-media-deps.sh", []), ("build-video-jpeg.sh", ["arm"])):
            subprocess.run(["bash", "scripts/" + script, *extra], cwd=profile, check=True, env=env)
        if wake_kind and not (Path(env["KWS_RUNTIME"]) / "build-manifest.txt").exists():
            cmd = ["bash", str(gen.ROOT / "tools/firmware/build-kws-runtime.sh"), "arm"]
            subprocess.run(cmd, cwd=profile, check=True, env=env)
        configure = ["cmake", "-S", str(gen.ROOT / facts["project_dir"]), "-B", str(build),
                     "-DXIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=" + env.get("XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM", "OFF"),
                     "-DXT_GENERATED=" + str(build / "generated"),
                     "-DXT_TOUCH_WIDTH=" + str(facts["peripherals"]["display"]["width"]),
                     "-DXT_TOUCH_HEIGHT=" + str(facts["peripherals"]["display"]["height"]),
                     "-DCMAKE_TOOLCHAIN_FILE=" + str(profile / "toolchain.cmake"),
                     "-DLVGL=" + env["XT_LVGL_DIR"], "-DDEPS=" + env["DEPS"],
                     "-DKWS_RUNTIME=" + env["KWS_RUNTIME"], "-DKWS_INPUT=" + env["KWS_INPUT"],
                     "-DXT_RGA=" + ("ON" if args.rga else "OFF"),
                     "-DXT_KWS=" + ("ON" if wake_kind else "OFF"),
                     "-DXT_KWS_XIAOZHI=" + (args.kws_xiaozhi or "OFF"),
                     "-DXT_WAKE_PROFILE=" + wake_kind,
                     "-DXT_RKNN=" + (str(args.rknn_include.resolve()) if args.rknn_include else ""),
                     "-DXT_LABEL=" + (args.package or "xiaotai-local")]
        if args.kws_xiaozhi:
            # Clear any cached override on rebuild. The generated CMake file
            # carries the product list, including the explicit disabled state.
            local = selection["interaction_policy"]["voice"].get("local", {})
            default = "" if "wake_words" in local else "ni hao xiao tai"
            configure += ["-DXT_WAKE_PHRASE=" + (args.kws_phrase or default),
                          "-DXT_XIAOZHI_CACHE=" + str(model_cache)]
        subprocess.run(configure, check=True, env=env)
        subprocess.run(["cmake", "--build", str(build), "--parallel", env.get("JOBS", "4")],
                       check=True, env=env)
        if args.package:
            package = [sys.executable, "scripts/package.py", "--build-dir", str(build),
                       "--release", args.package]
            if args.package_dir:
                package += ["--dist", str(args.package_dir.resolve())]
            subprocess.run(package, cwd=profile, check=True, env=env)
        return 0
    except (gen.ConfigError, ValueError, OSError, tarfile.TarError, subprocess.CalledProcessError) as exc:
        cli.error(str(exc))


if __name__ == "__main__":
    raise SystemExit(main())
