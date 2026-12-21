#!/usr/bin/env python3
"""提 PR 前检查已提交的差异和当前工作树中的仓库门禁。"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
HOOK = """#!/bin/sh
# BEGIN xiaotai pre-pr-check
python3 tools/pre_pr_check.py --hook || {
    echo '预检失败，紧急时可用 git push --no-verify' >&2
    exit 1
}
# END xiaotai pre-pr-check
""".encode()


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT, text=True,
                                   stderr=subprocess.PIPE, errors="replace").rstrip()


def manage_hook(install):
    path = ROOT / git("rev-parse", "--git-path", "hooks/pre-push")
    if path.is_symlink() or (path.exists() and path.read_bytes() != HOOK):
        print("保留已有或已编辑的 pre-push，未作修改。")
        return 1
    if install:
        path.parent.mkdir(parents=True, exist_ok=True)
        if not path.exists():
            with path.open("xb") as stream:
                stream.write(HOOK)
        path.chmod(path.stat().st_mode | 0o111)
        print("已安装 pre-push。紧急时可用 git push --no-verify。")
    else:
        path.unlink(missing_ok=True)
        print("已卸载 pre-push。")
    return 0


def host_pattern(layers):
    # Some components register bare names (touch_ui, json_parse) instead of layer_*.
    patterns = ["^" + layer + "_" for layer in layers]
    for layer in layers:
        for cmake in sorted((ROOT / layer).rglob("CMakeLists.txt")):
            names = re.findall(r"(?m)^\s*(?:xiaotai_host_test\(|add_test\(NAME\s+)(\w+)\s",
                               cmake.read_text(encoding="utf-8"))
            patterns.extend("^" + name + "$" for name in names if not name.startswith(layer + "_"))
        if layer == "common" and (ROOT / "common/at/tests/CMakeLists.txt").exists():
            patterns.append("^at_builtin_off_")
    return "|".join(patterns)


def plan(base, files, full, hook):
    checks = []

    def add(name, hint, *args):
        checks.append(dict(name=name, hint=hint,
                           command=[sys.executable, f"tools/{name}.py", *args]))

    span = ("--base", base, "--head", "HEAD")
    add("check_dco", "核对每条提交的作者并用 git commit -s 签署。", *span)
    add("check_commit_hygiene", "移除敏感信息或登记二进制文件。")
    add("tests/test_github_guardrails", "复查敏感信息与受保护路径规则的回归结果。")
    add("check_3_0_boundaries", "按七层依赖矩阵修复越界或台账问题。")
    add("check_protected_paths", "核对基线和受保护路径清单。", "--base", base)
    if hook:
        return checks
    add("build", "修正板清单和变体配置。", "--validate")
    add("generate_3_0_config", "重新生成配置并核对差异。", "--all", "--check")
    add("product_coverage", "补齐产品回归用例并核对覆盖率。")
    add("check_firmware_layout", "复用现有固件目录。", "--base", base)
    add("check_licenses", "补齐第三方许可与来源登记。", *span)
    layers = [layer for layer in ("port", "net", "core", "app", "common")
              if any(path.startswith(layer + "/") for path in files)]
    if "port" in layers:
        add("check_port_contract", "对照端口契约修复符号差异。", "--report")
    if full or layers:
        add("run_3_0_host_tests", "检查主机编译日志和失败用例。",
            *([] if full else ["-R", host_pattern(layers)]))
    if full:
        checks.append(dict(name="check.sh", command=["bash", "tools/check.sh"],
                           hint="从完整检查首个失败用例开始排查。"))
    return checks


def missing(name):
    if name == "check_port_contract":
        if not shutil.which(os.getenv("XIAOTAI_ARM_GCC") or "arm-none-eabi-gcc"):
            return "缺少 arm-none-eabi-gcc"
    if name in ("product_coverage", "check.sh"):
        if not shutil.which("cc") or not shutil.which("gcov"):
            return "缺少 cc 或 gcov"
        if sys.platform == "darwin":
            probe = subprocess.run(["cc", "-I/usr/include/cjson", "-E", "-"],
                                   input=b"#include <cJSON.h>\n", capture_output=True)
            if probe.returncode:
                return "编译器找不到 cJSON.h"
            if b"--json-format" not in subprocess.run(["gcov", "--help"], capture_output=True).stdout:
                return "gcov 不支持 --json-format"
    if name == "run_3_0_host_tests":
        for tool in (["wsl"] if os.name == "nt" else ["cmake", "ctest", "cc"]):
            if not shutil.which(tool):
                return "缺少 " + tool
    return ""


def docker(base):
    command = ("apt-get update && apt-get install -y --no-install-recommends git python3 "
               "build-essential cmake ninja-build libcjson-dev libopus-dev ripgrep "
               "gcc-arm-none-eabi libnewlib-arm-none-eabi && "
               "git config --global --add safe.directory /repo && "
               "python3 tools/pre_pr_check.py --full --base " + shlex.quote(base))
    return ('MSYS_NO_PATHCONV=1 docker run --rm -v "$PWD:/repo" -w /repo ubuntu:24.04 '
            'bash -c ' + shlex.quote(command))


def execute(check, warnings):
    reason = missing(check["name"])
    if reason:
        check.update(status="SKIP", reason=reason)
        return 0
    try:
        result = subprocess.run(check["command"], cwd=ROOT, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, errors="replace")
        code, output = result.returncode, result.stdout.strip()
    except OSError as error:
        code, output = 1, str(error)
    if check["name"] == "check_protected_paths" and output.startswith("受保护路径改动"):
        warnings.append(output + "\n请打 interface-change 标签，独立提交接口或规则 PR，由代码所有者审批。")
    check.update(status="FAIL" if code else "PASS", code=code)
    if code:
        check["output"] = output
    return code


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", default="origin/3.0", help="目标分支基线")
    parser.add_argument("--json", action="store_true", help="输出结构化结果")
    parser.add_argument("--full", action="store_true", help="全量主机测试与仓库检查")
    mode = parser.add_mutually_exclusive_group()
    for flag, help_text in [("list", "只列命令"), ("docker", "打印容器全检命令"),
                            ("install-hook", "安装推送钩子"), ("uninstall-hook", "卸载推送钩子"),
                            ("hook", argparse.SUPPRESS)]:
        mode.add_argument("--" + flag, action="store_true", help=help_text)
    args = parser.parse_args()
    base = args.base
    if not base or base.startswith("-"):
        parser.error("无效基线")
    if args.docker:
        print(json.dumps({"docker": docker(base)}) if args.json else docker(base))
        return 0
    warnings = []
    try:
        if args.install_hook or args.uninstall_hook:
            return manage_hook(args.install_hook)
        files = git("diff", "--name-only", "-z", base + "...HEAD", "--").split("\0")
        behind = git("rev-list", "--count", "HEAD.." + base, "--")
        if behind != "0":
            warnings.append(f"落后 {base} 共 {behind} 条提交，请先同步基线。")
        if git("status", "--porcelain"):
            warnings.append("存在未提交改动，定向检查仅依据已提交差异。")
    except (OSError, subprocess.CalledProcessError) as error:
        message = f"请检查 Git 仓库及基线 {base}，必要时 git fetch origin。{error}"
        print(json.dumps({"error": message}, ensure_ascii=False) if args.json else message)
        return 2
    checks = plan(base, files, args.full, args.hook)
    report = dict(base=base, warnings=warnings, checks=checks)
    code = 0
    if not args.list:
        for check in checks:
            result = execute(check, warnings)
            code = code or result
        report["summary"] = {s: sum(c["status"] == s for c in checks)
                             for s in ("PASS", "FAIL", "SKIP")}
        if report["summary"]["SKIP"]:
            report["docker"] = docker(base)
    if args.json:
        print(json.dumps(report, ensure_ascii=False))
    else:
        print("目标分支基线", base)
        for warning in warnings:
            print("注意", warning)
        for check in checks:
            if args.list:
                print(shlex.join(check["command"]))
                continue
            print(check["status"], check["name"], check.get("reason", ""))
            if check["status"] == "FAIL":
                print(check["output"], "\n建议", check["hint"])
        if not args.list:
            print(" | ".join(f"{k} {v}" for k, v in report["summary"].items()))
            if "docker" in report:
                print("跳过项待验证，请在仓库根目录运行", report["docker"])
    return code


if __name__ == "__main__":
    sys.exit(main())
