# SPDX-License-Identifier: MIT
"""Standalone projects use schema-v2 wiring and jsonschema >=4.10,<5.
A board alone uses companion. A product alone uses the registered Xmini-C3.
The S3 templates are synthetic examples. Verify all wiring before hardware use.
"""
import argparse
import json
from pathlib import Path
import subprocess

import build_3_0
import generate_3_0_config as gen
from . import product_build

ROOT = gen.ROOT
REFERENCE = ROOT / "boards/xmini/c3-v3/board.json"


def scaffold(template):
    # Synthetic S3 wiring for compilation, never evidence for a physical PCB.
    board = gen.read_json(REFERENCE)
    board.update(id="example-" + template, vendor="Example", model="Prototype", revision=None,
                 target="esp32s3", tier="T2", project_dir="firmware/esp-idf/app")
    board["migration"].pop("legacy_storage", None)  # A new board has no earlier firmware.
    board["resources"].update(psram_bytes=8 * product_build.MIB, ram_bytes=512 * 1024)
    devices, buses = board["wiring"]["devices"], board["wiring"]["buses"]
    buses["i2c"]["sda_pin"] = 2
    if template == "headless":
        for role in ("display", "buttons"):
            board["capabilities"].remove(role)
            del devices[role], board["peripherals"][role]
        board["keys"] = []
    elif template != "oled":
        buses["spi"] = dict(spi_host=1, sclk_pin=12, mosi_pin=13, hz=40000000)
        devices["display"] = dict(driver="st7789", cs_pin=11, reset_pin=-1, dc_pin=14,
                                  backlight_pin=-1, transfer_pixels=9600)
        board["peripherals"]["display"].update(kind="color-lcd", part="ST7789", width=320,
                                               height=240, color_bits=16)
        if template == "touch":
            board["capabilities"].append("touch")
            devices["display"]["touch_address"] = 56
            board["peripherals"]["touch"] = dict(presence="required", part="FT5x06")
    return board


def init(args):
    directory = args.directory
    files = {"board": scaffold(args.template),
             "product": gen.read_json(ROOT / "products" / args.product / "product.json")}
    directory.mkdir(parents=True, exist_ok=True)
    targets = {directory / (k + ".json"): v for k, v in files.items() if args.only in ("both", k)}
    if any(path.exists() or path.is_symlink() for path in targets):
        raise ValueError("manifest exists; use --only to add the other manifest")
    for path, data in targets.items():
        with path.open("x", encoding="utf-8") as stream:
            json.dump(data, stream, ensure_ascii=False, indent=2)
            stream.write("\n")


def simulate(project, out):
    host = out / "host"
    subprocess.run(["cmake", "-S", str(project / "main"), "-B", str(host),
                    f"-DXIAOTAI_ROOT={ROOT}", "-DCMAKE_BUILD_TYPE=Release"], check=True)
    subprocess.run(["cmake", "--build", str(host), "--target", "xiaotai_sim", "--parallel", "4"], check=True)
    return subprocess.call([str(host / "xiaotai_sim")])


def main(argv, contract_errors):
    parser = argparse.ArgumentParser(description=__doc__)
    actions = parser.add_subparsers(dest="action", required=True)
    descriptions = {
        "init": "Create example manifests without overwriting files.",
        "validate": "Check board, product and budgets. Print JSON diagnostics, exit 0 or 2.",
        "build": "Stage a factory-only project and compile with activated ESP-IDF 6.1. Never flash.",
        "sim": "Build with CMake >=3.22 and a host C compiler. Boot modules and render one home frame.",
    }
    for name, description in descriptions.items():
        sub = actions.add_parser(name, description=description + " " + __doc__)
        sub.add_argument("directory", type=Path)
        if name == "init":
            sub.add_argument("--only", choices=("board", "product", "both"), default="both")
            sub.add_argument("--template", choices=("headless", "oled", "lcd", "touch"), default="touch")
            sub.add_argument("--product", choices=("companion", "doorbell"), default="companion")
        if name == "build":
            sub.add_argument("--generate-only", action="store_true", help="stage C, CMake, SDK defaults and budget only")
        if name in ("build", "sim"):
            sub.add_argument("--out", type=Path, help="new or empty output directory")
        if name == "validate":
            sub.add_argument("--json", action="store_true", help="JSON diagnostics (default)")
    args = parser.parse_args(argv)
    directory = args.directory.resolve()
    board, product = directory / "board.json", directory / "product.json"
    file = "board.json"
    try:
        if args.action == "init":
            init(args)
            return 0
        if not board.exists() and product.is_file():
            board = REFERENCE
        if not product.exists():
            product = ROOT / gen.COMPANION
        errors = contract_errors(ROOT, board)
        if not errors:
            data = gen.read_json(board)
            if "wiring" not in data:
                errors.append(dict(file=file, path="/wiring", code="REQUIRED", message="External boards need wiring.",
                                   hint="See init --only board for a wiring example."))
            elif data["wiring"].get("hooks") and not board.with_name("board_hooks.c").is_file():
                errors.append(dict(file=file, path="/wiring/hooks", code="REQUIRED", message="Missing board_hooks.c.",
                                   hint="Provide the declared hooks next to board.json."))
            if data["sdk"]["name"] != "ESP-IDF" or data["sdk"]["version"].split(".")[:2] != ["6", "1"]:
                errors.append(dict(file=file, path="/sdk", code="SDK", message="Unsupported SDK profile.",
                                   hint="Select ESP-IDF 6.1."))
        if not errors:
            gen.board_title(data)
            file = "product.json"
            try:
                gen.validate(ROOT, board, product)
            except gen.BudgetError as exc:
                errors.extend(exc.errors)
        if errors or args.action == "validate":
            print(json.dumps(errors, ensure_ascii=False))
            return 2 if errors else 0
        file = "project"
        if args.action == "build" and not args.generate_only:
            build_3_0.idf_script()  # Fail before staging so --out remains reusable.
        target, project = build_3_0.stage(board, product, args.out.resolve() if args.out else None, None)
        out = project.parent
        if args.out:  # stage() prints the default one itself.
            print(f"Output: {out}", flush=True)
        if args.action == "sim":
            return simulate(project, out)
        return 0 if args.generate_only else build_3_0.compile_project(target, project, out, None)
    except (ValueError, OSError, ImportError, subprocess.CalledProcessError) as exc:
        if isinstance(exc, ImportError):
            hint = "Install jsonschema>=4.10,<5."
        else:
            hint = "Check manifests, output directory and toolchain."
        print(json.dumps([dict(file=file, path="", code="PROJECT", message=str(exc), hint=hint)], ensure_ascii=False))
        return 2
