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
import tempfile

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
    # Git resolves core.hooksPath (including global config) through --git-path.
    common = (ROOT / git("rev-parse", "--git-common-dir")).resolve()
    path = ROOT / git("rev-parse", "--git-path", "hooks/pre-push")
    if path.parent.resolve() != common / "hooks":
        return 1, "core.hooksPath 指向非本仓库默认钩子目录，拒绝自动修改。"
    if path.is_symlink() or (path.exists() and path.read_bytes() != HOOK):
        return 1, "保留已有或已编辑的 pre-push，未作修改。"
    if install:
        path.parent.mkdir(parents=True, exist_ok=True)
        if not path.exists():
            with path.open("xb") as stream:
                stream.write(HOOK)
        path.chmod(path.stat().st_mode | 0o111)
        return 0, "已安装 pre-push。紧急时可用 git push --no-verify。"
    path.unlink(missing_ok=True)
    return 0, "已卸载 pre-push。"


def host_pattern(layers):
    # Some components register bare names (touch_ui, json_parse) instead of layer_*.
    patterns = ["^" + layer + "_" for layer in layers]
    for layer in layers:
        for cmake in sorted((ROOT / layer).rglob("CMakeLists.txt")):
            names = re.findall(r"(?m)^\s*(?:xiaotai_host_test\(|add_test\(NAME\s+)(\S+)",
                               cmake.read_text(encoding="utf-8"))
            for name in names:
                if name.startswith(layer + "_") or name == "${target}":
                    continue
                # CMake expands e.g. preferences_${case} into multiple CTest names.
                prefix, variable, _ = name.partition("${")
                patterns.append("^" + re.escape(prefix) + ("" if variable else "$"))
        if layer == "common" and (ROOT / "common/at/tests/CMakeLists.txt").exists():
            patterns.append("^at_builtin_off_")
    return "|".join(dict.fromkeys(patterns))


def plan(base, files, full):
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
    add("build", "修正板清单和变体配置。", "--validate")
    add("generate_3_0_config", "重新生成配置并核对差异。", "--all", "--check")
    add("product_coverage", "补齐产品回归用例并核对覆盖率。")
    add("check_firmware_layout", "复用现有固件目录。", "--base", base)
    add("check_licenses", "补齐第三方许可与来源登记。", *span)
    layers = [layer for layer in ("port", "net", "core", "app", "common", "hal")
              if any(path.startswith(layer + "/") for path in files)]
    if full or layers:
        add("check_port_contract", "对照端口契约修复符号差异。", "--report")
        add("run_3_0_host_tests", "检查主机编译日志和失败用例。",
            *([] if full else ["-R", host_pattern(layers)]))
    if full:
        checks.append(dict(name="check.sh", command=["bash", "tools/check.sh"],
                           hint="从完整检查首个失败用例开始排查。"))
    return checks


def missing(name):
    if name == "check_port_contract":
        gcc = os.getenv("XIAOTAI_ARM_GCC")
        configured = gcc and Path(gcc).is_file() and os.access(gcc, os.X_OK)
        if not configured and not shutil.which("arm-none-eabi-gcc"):
            return "缺少 arm-none-eabi-gcc"
    if name == "check.sh" and not shutil.which("bash"):
        return "缺少 bash"
    if name in ("product_coverage", "check.sh"):
        if not shutil.which("cc") or not shutil.which("gcov"):
            return "缺少 cc 或 gcov"
        with tempfile.TemporaryDirectory() as tmp:
            probe = subprocess.run(["cc", "-I/usr/include/cjson", "-x", "c", "-", "-lcjson",
                                    "-o", str(Path(tmp) / "probe")], capture_output=True,
                                   input=b"#include <cJSON.h>\nint main(void){return !cJSON_Version();}\n")
        if probe.returncode:
            return "无法编译链接 cJSON，请检查头文件与库"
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


def push_checks(base, sha, tree):
    # The snapshot is data only. Keep both Python imports and cwd on the trusted side.
    span = ["--repo", str(tree), "--base", base, "--head", sha]
    root = ["--root", str(tree)]
    for name, args in (
        ("check_dco", span),
        ("check_commit_hygiene", root),
        ("check_3_0_boundaries", root),
        ("check_protected_paths", [*root, "--base", base]),
        ("check_licenses", span),
    ):
        script = ROOT / "tools" / (name + ".py")
        yield dict(name=name, command=[sys.executable, "-I", "-B", str(script), *args])


def check_push(base):
    # Isolate every gate (including working-tree scans) from the checked-out branch.
    for key in git("rev-parse", "--local-env-vars").splitlines():
        os.environ.pop(key, None)
    seen = set()
    for line in sys.stdin.readlines():
        fields = line.split()
        if len(fields) != 4 or not re.fullmatch(r"[0-9a-f]{40}(?:[0-9a-f]{24})?", fields[1]):
            print("无效的 pre-push 输入")
            return 2
        ref, sha, remote, _ = fields
        if not sha.strip("0") or sha in seen:
            continue
        seen.add(sha)
        print(f"检查 {ref} → {remote} ({sha})")
        changed = git("diff", "--no-renames", "--name-only", f"{base}...{sha}",
                      "--", "tools/check*.py")
        if changed:
            print("门禁脚本有变更，拒绝自动执行。请人工审查，确认后可用 git push --no-verify。")
            print(changed)
            return 1
        with tempfile.TemporaryDirectory() as tmp:
            tree = Path(tmp) / "snapshot"
            git("-c", f"core.hooksPath={tmp}", "worktree", "add", "--detach", str(tree), sha)
            try:
                warnings = []
                for check in push_checks(base, sha, tree):
                    code = execute(check, warnings)
                    if code:
                        print(check["name"], check["output"])
                        return code
                for warning in warnings:
                    print(warning)
            finally:
                git("worktree", "remove", "--force", str(tree))
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", default="origin/3.1", help="目标分支基线")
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
    if base != "origin/3.1":
        warnings.append("自定义基线仅用于差异检查，边界台账按受保护目标分支、origin/3.1、origin/main 的顺序独立解析。")
    try:
        if args.hook:
            return check_push(base)
        if args.install_hook or args.uninstall_hook:
            code, message = manage_hook(args.install_hook)
            print(json.dumps(dict(code=code, message=message), ensure_ascii=False)
                  if args.json else message)
            return code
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
    checks = plan(base, files, args.full)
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
