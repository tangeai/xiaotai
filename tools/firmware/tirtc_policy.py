# SPDX-License-Identifier: MIT
"""TiRTC SDK auto-detection, validation, and missing-SDK guard for 3.0 builds."""
from __future__ import annotations

import json
import os
from pathlib import Path
import sys
from typing import Any, Mapping, TextIO

# Features in product_registry.FEATURE_CAPABILITIES that require a live RTC backend.
RTC_FEATURES = ("ai_talk", "call", "live_view", "room", "video_call", "wechat")
DEFAULT_REQUIRED_FILES = ("lib/libTiRTC.a", "include/tirtc/tiRTC.h")


def _idf_version_matches(sdk_version: str | None, supported: list[str]) -> bool:
    if not sdk_version:
        return True
    cleaned = sdk_version.strip()
    if not cleaned:
        return True
    for candidate in supported:
        if cleaned == candidate or candidate.startswith(cleaned + ".") or cleaned.startswith(candidate + "."):
            return True
    return False


def find_tirtc_component(root: Path, target: str, sdk_version: str | None = None) -> dict[str, Any] | None:
    """Return the official ESP-IDF component entry from net/rtc/sources.json, or None."""
    manifest = root / "net/rtc/sources.json"
    if not manifest.is_file():
        return None
    data = json.loads(manifest.read_text(encoding="utf-8"))
    for entry in data.get("components", []):
        if entry.get("chip") != target:
            continue
        if _idf_version_matches(sdk_version, entry.get("idf_versions", [])):
            return entry
    return None


def validate_tirtc_dir(path: Path, entry: dict[str, Any] | None = None) -> tuple[bool, str]:
    """Check that path is a directory containing the required official TiRTC files."""
    if not path.exists():
        return False, f"TiRTC SDK 目录不存在：{path}"
    if not path.is_dir():
        return False, f"TiRTC SDK 路径不是目录：{path}"
    required = list(entry["files"].keys()) if entry and isinstance(entry.get("files"), dict) else list(DEFAULT_REQUIRED_FILES)
    missing = [rel for rel in required if not (path / rel).is_file()]
    if missing:
        return False, f"TiRTC SDK 目录缺少必需文件（{', '.join(missing)}）：{path}"
    return True, ""


def resolve_tirtc_dir(
    root: Path,
    board: dict[str, Any],
    *,
    cli_tirtc_dir: str | Path | None = None,
    env: Mapping[str, str] | None = None,
    profile_dir: Path | None = None,
) -> tuple[Path | None, dict[str, Any] | None, str]:
    """Resolve TiRTC SDK directory with priority: --tirtc-dir > XIAOTAI_TIRTC_DIR > tirtc-sdk/<entry>.

    Passing cli_tirtc_dir="" explicitly disables TiRTC (skips env and auto-detection).
    Invalid explicit --tirtc-dir or XIAOTAI_TIRTC_DIR raises ValueError.
    """
    platform = board.get("platform")
    schema = board.get("schema_version")
    target = str(board.get("target", ""))
    if platform != "esp-idf" or schema != 2:
        if cli_tirtc_dir is not None and str(cli_tirtc_dir) != "":
            raise ValueError(
                f"--tirtc-dir 仅适用于 schema 2 的 ESP-IDF 板卡，不适用于 {board.get('id', target)}"
            )
        return None, None, "unsupported"

    sdk_version = None
    sdk_meta = board.get("sdk")
    if isinstance(sdk_meta, dict):
        sdk_version = sdk_meta.get("version")
    entry = find_tirtc_component(root, target, sdk_version)
    has_profile_tirtc = profile_dir is None or (profile_dir / "sdkconfig.tirtc").is_file()

    if cli_tirtc_dir is not None:
        raw = str(cli_tirtc_dir)
        if raw == "":
            return None, entry, "disabled"
        if entry is None or not has_profile_tirtc:
            raise ValueError(
                f"目标 {target} 暂无官方 TiRTC 适配包（net/rtc/sources.json 无组件条目或缺少 sdkconfig.tirtc）"
            )
        candidate = Path(raw)
        ok, reason = validate_tirtc_dir(candidate, entry)
        if not ok:
            raise ValueError(
                f"无效的 --tirtc-dir：{reason}。请先执行：python3 tools/tirtc_sources.py fetch {entry['id']}"
            )
        return candidate.resolve(), entry, "cli"

    env_map = os.environ if env is None else env
    env_raw = env_map.get("XIAOTAI_TIRTC_DIR")
    if env_raw:
        if entry is None or not has_profile_tirtc:
            raise ValueError(
                f"目标 {target} 暂无官方 TiRTC 适配包，无法使用 XIAOTAI_TIRTC_DIR={env_raw}"
            )
        candidate = Path(env_raw)
        ok, reason = validate_tirtc_dir(candidate, entry)
        if not ok:
            raise ValueError(
                f"无效的 XIAOTAI_TIRTC_DIR：{reason}。请先执行：python3 tools/tirtc_sources.py fetch {entry['id']}"
            )
        return candidate.resolve(), entry, "env"

    if entry is not None and has_profile_tirtc:
        auto = root / "tirtc-sdk" / entry["id"]
        ok, _ = validate_tirtc_dir(auto, entry)
        if ok:
            return auto.resolve(), entry, "auto"

    return None, entry, "missing"


def check_tirtc_policy(
    board: dict[str, Any],
    resolved_product: dict[str, Any],
    sdk: Path | None,
    entry: dict[str, Any] | None,
    *,
    release: bool,
    warn_stream: TextIO | None = None,
    emit_warning: bool = True,
) -> list[str]:
    """Block release builds or warn loudly in dev builds when RTC features lack TiRTC SDK."""
    if (
        sdk is not None
        or board.get("platform") != "esp-idf"
        or board.get("schema_version") != 2
        or entry is None
    ):
        return []

    features = resolved_product.get("features", [])
    rtc_features = [feat for feat in features if feat in RTC_FEATURES]
    if not rtc_features:
        return []

    fetch_cmd = f"python3 tools/tirtc_sources.py fetch {entry['id']}"
    feat_list = ", ".join(rtc_features)
    product_id = resolved_product.get("id", "unknown")
    target = board.get("target", "unknown")
    if release:
        raise ValueError(
            f"发布构建被拦截：产品 {product_id} 声明了需要 TiRTC 的功能 [{feat_list}]，"
            f"但未找到目标 {target} 的有效 TiRTC SDK（预期路径 tirtc-sdk/{entry['id']}）。"
            f"请先执行：{fetch_cmd}（或通过 --tirtc-dir / XIAOTAI_TIRTC_DIR 指定已校验目录）"
        )
    if emit_warning:
        stream = sys.stderr if warn_stream is None else warn_stream
        print(
            "========================================================================\n"
            f"WARNING: 未找到目标 {target} 的 TiRTC SDK（预期路径 tirtc-sdk/{entry['id']}），\n"
            "本次开发构建未链接 TiRTC（XIAOTAI_CLOUD_TIRTC 未启用）。\n"
            f"当前产品 {product_id} 的以下功能将全部不可用：[{feat_list}]（AI 对讲/通话/实时查看不可用）。\n"
            "请执行以下命令拉取官方 TiRTC SDK 后重新构建：\n"
            f"  {fetch_cmd}\n"
            "========================================================================",
            file=stream,
            flush=True,
        )
    return rtc_features


def prune_stale_tirtc_sdkconfig(project_dir: Path, sdk: Path | None) -> bool:
    """Remove stale sdkconfig when switching a project to TiRTC and required Kconfig lines differ."""
    if sdk is None:
        return False
    sdkconfig = project_dir / "sdkconfig"
    tirtc_defaults = project_dir / "sdkconfig.tirtc"
    if not sdkconfig.is_file() or not tirtc_defaults.is_file():
        return False
    required = [
        line.strip()
        for line in tirtc_defaults.read_text(encoding="utf-8").splitlines()
        if line.strip().startswith("CONFIG_") and "=" in line
    ]
    if not required:
        return False
    current = {line.strip() for line in sdkconfig.read_text(encoding="utf-8").splitlines()}
    if any(req not in current for req in required):
        sdkconfig.unlink()
        return True
    return False
