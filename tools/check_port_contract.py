#!/usr/bin/env python3
"""移植契约缺口表：把 3.0 全部纯 C 层（common/、hal/、net/ 的可移植部分、core/、app/）按 Cortex-M33
硬浮点交叉编译一遍，`ld -r` 合成一个目标文件，用 `nm -u` 收集它向外要的每一个符号，按声明它的头文件
分成 OS / KV / Log / Time / Net / Board 六组，得出“新芯片的 L5 端口（port/<平台>）与板级包最少要实现
哪些函数”，与仓库里登记的契约 port/contract.json 逐个对照。

通过条件（任何一条不符就失败）：
  1. 列出的源码全部编译通过（-Wall -Wextra -Werror）；
  2. 外部符号里没有 FreeRTOS、C++ 运行时、原厂 SDK（esp_/bk_/rtos_ 等）、POSIX 线程符号；
  3. 每个移植函数都声明在 port/include/、net/src 的平台头（net_platform.h、trace_internal.h）或 hal 的
     board_ops.h 里，
     且分组结果与 port/contract.json 完全一致（不多不少）；其余符号都在 C 库白名单里。

用法：
    python3 tools/check_port_contract.py              # 核对，失败时说明差在哪
    python3 tools/check_port_contract.py --report     # 再打印分组清单（给移植新芯片的人看）
    python3 tools/check_port_contract.py --json       # 只输出机器可读的分组清单（JSON）
    python3 tools/check_port_contract.py --write      # 层代码有意多用或少用移植函数后，重写契约文件
编译器从 --gcc、XIAOTAI_ARM_GCC 或 PATH 找 arm-none-eabi-gcc；只在临时目录产出，不改仓库（--write 除外）。
"""
from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import probe_m33  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
CONTRACT = ROOT / "port" / "contract.json"

# 纯 C 层的源码目录：不含 net/esp-idf、net/host 这类平台实现，也不含 TiRTC 后端。
SOURCE_DIRS = (
    "common/framework/src", "common/json/src", "common/eventlog/src", "common/at/src",
    "hal/src",
    "net/src", "net/discovery/src", "net/api/src", "net/signaling/src", "net/rtc/src",
    "core/identity/src", "core/media/src", "core/call/src", "core/ai_chat/src", "core/intercom/src", "core/protocol/src",
    "core/contacts/src", "core/cloud/src", "core/desk/src", "core/bridge/src",
    "app/desk_console/src", "app/status_panel/src", "app/ui_core/src",
)
# 公开头目录：上面每个组件的 include/，加框架的内部头。
INCLUDE_DIRS = (
    "port/include", "common/framework/internal",
    "common/framework/include", "common/json/include", "common/eventlog/include", "common/at/include",
    "hal/include", "net/include", "net/discovery/include", "net/api/include", "net/signaling/include", "net/rtc/include",
    "core/identity/include", "core/media/include", "core/call/include", "core/ai_chat/include", "core/intercom/include",
    "core/protocol/include", "core/contacts/include", "core/cloud/include", "core/desk/include", "core/bridge/include",
    "app/desk_console/include", "app/status_panel/include", "app/ui_core/include",
)
# 允许尚未落地的目录：目录不存在时跳过，一旦落地即自动纳管。
OPTIONAL_DIRS = frozenset({
    "app/ui_core/src",
    "app/ui_core/include",
})

# 声明移植函数的头文件 → 分组。新芯片照组实现：OS 是任务、锁、队列、内存，KV 是持久存储，
# Log 是日志与控制台，Time 是时钟与系统信息，Net 是联网（HTTP、MQTT 与网络驱动），Board 是板级包。
GROUP_OF_HEADER = {
    "port/include/xiaotai/port/os.h": "OS",
    "port/include/xiaotai/port/mem.h": "OS",
    "port/include/xiaotai/port/scratch.h": "OS",
    "port/include/xiaotai/port/atomic.h": "OS",
    "port/include/xiaotai/port/kv.h": "KV",
    "port/include/xiaotai/port/log.h": "Log",
    "port/include/xiaotai/port/console.h": "Log",
    "port/include/xiaotai/port/clock.h": "Time",
    "port/include/xiaotai/port/sys.h": "Time",
    "port/include/xiaotai/port/http.h": "Net",
    "port/include/xiaotai/port/mqtt.h": "Net",
    "net/src/net_platform.h": "Net",
    "net/src/trace_internal.h": "Net",
    "hal/include/xiaotai/board_ops.h": "Board",
}
GROUPS = ("OS", "KV", "Log", "Time", "Net", "Board")

# 移植层以外的平台符号：出现即失败（各层只能经 port/ 的公开头碰平台）。
VENDOR = re.compile(r"^(esp_|ESP_|bk_|BK_|rtos_|os_malloc|os_free|lwip_|tirtc|TiRtc|pthread_|sem_|mq_|"
                    r"vTaskDelay|heap_caps_|nvs_|gpio_|i2c_|i2s_|spi_|uart_|ef_)")
# C 库白名单：探针的那份，加上 net/、common/at 等层多用到的几个。
LIBC = set(probe_m33.LIBC_WHITELIST) | {
    "strcat", "strncat", "strspn", "strcspn", "strpbrk", "strtok_r", "memrchr", "qsort", "bsearch",
    "atoi", "atol", "isalnum", "isalpha", "isdigit", "isspace", "isxdigit", "islower", "isupper", "tolower",
    "toupper", "sscanf", "vsscanf", "sprintf", "printf", "vprintf", "puts", "putchar", "fputs", "fwrite",
    "__ctype_ptr__", "_impure_ptr", "__errno", "strerror", "abs", "labs", "llabs", "div", "ldiv",
    "lroundf", "lround", "roundf", "round", "floorf", "floor", "ceilf", "ceil", "sqrtf", "sqrt", "fabsf",
    "fabs", "log10", "log10f", "logf", "log", "expf", "exp", "powf", "pow", "sinf", "cosf", "sin", "cos",
    "atan2f", "atan2", "fmodf", "fmod",
    "__aeabi_f2iz", "__aeabi_f2uiz", "__aeabi_i2f", "__aeabi_ui2f", "__aeabi_fadd", "__aeabi_fsub",
    "__aeabi_fmul", "__aeabi_fdiv", "__aeabi_fcmpeq", "__aeabi_fcmplt", "__aeabi_fcmple", "__aeabi_fcmpgt",
    "__aeabi_fcmpge", "__aeabi_fcmpun", "__aeabi_l2f", "__aeabi_ul2f", "__aeabi_f2lz", "__aeabi_f2ulz",
    "__aeabi_idiv", "__aeabi_uidiv", "__aeabi_idivmod", "__aeabi_uidivmod", "__aeabi_lmul", "__aeabi_llsl",
    "__aeabi_llsr", "__aeabi_lasr", "__aeabi_lcmp", "__aeabi_ulcmp", "__aeabi_memset4", "__aeabi_memset8",
    "__aeabi_memcpy8", "__aeabi_memclr8", "__aeabi_memmove4", "__aeabi_memmove8",
    "__atomic_load_8", "__atomic_store_8", "__atomic_fetch_add_8", "__atomic_compare_exchange_8",
    "__atomic_exchange_8", "__atomic_fetch_sub_8", "__atomic_fetch_or_8", "__atomic_fetch_and_8",
    "__sync_synchronize", "time", "gmtime_r", "localtime_r", "mktime", "strftime", "rand", "srand",
}
# newlib 4.4 的 <inttypes.h> 只在 __int64_t_defined 为真时给 PRId64 等 64 位格式宏，而它的
# <sys/_stdint.h> 不再定义这个名字（Ubuntu 24.04 的 libnewlib-arm-none-eabi 就是这样）。int64_t 本身
# 是有的，这里补上开关；别的工具链多定义一次也无妨。
NEWLIB_FIXES = ["-D__int64_t_defined=1"]
DECL_RE = re.compile(r"\b((?:xiaotai|net_platform|net_probe_platform)_[a-z0-9_]+)\s*\(")


def declarations() -> dict[str, str]:
    """移植函数 → 分组（按声明它的头文件）。"""
    groups: dict[str, str] = {}
    for header, group in GROUP_OF_HEADER.items():
        path = ROOT / header
        if not path.is_file():
            continue
        text = re.sub(r"/\*.*?\*/|//[^\n]*", "", path.read_text(encoding="utf-8"), flags=re.S)
        text = re.sub(r"^\s*#\s*define[^\n]*(\\\n[^\n]*)*", "", text, flags=re.M)
        for name in DECL_RE.findall(text):
            groups.setdefault(name, group)
    return groups


def collect_sources(root: Path = ROOT) -> list[Path]:
    """收集待审计的纯 C 源文件；尚未落地的可选目录跳过，存在即自动纳管。"""
    sources: list[Path] = []
    for folder in SOURCE_DIRS:
        directory = root / folder
        if not directory.is_dir():
            if folder in OPTIONAL_DIRS:
                continue
            raise FileNotFoundError(f"缺少必选源码目录：{folder}")
        sources.extend(sorted(directory.glob("*.c")))
    return sources


def collect_include_dirs(root: Path = ROOT) -> list[Path]:
    """收集待审计的头文件搜索目录；尚未落地的可选目录跳过，存在即自动纳管。"""
    dirs: list[Path] = []
    for folder in INCLUDE_DIRS:
        directory = root / folder
        if not directory.is_dir():
            if folder in OPTIONAL_DIRS:
                continue
            raise FileNotFoundError(f"缺少必选头文件目录：{folder}")
        dirs.append(directory)
    return dirs


def compile_layers(gcc: Path) -> tuple[list[str], list[str], int]:
    """编译全部纯 C 层；返回（问题，外部符号，源文件数）。"""
    sources = collect_sources()
    include_dirs = collect_include_dirs()
    problems: list[str] = []
    with tempfile.TemporaryDirectory(prefix="xiaotai-contract-") as tmp:
        work = Path(tmp)
        for name, text in probe_m33.PROBE_HEADERS.items():
            (work / name).write_text(text, encoding="utf-8")
        flags = [*probe_m33.CFLAGS, *NEWLIB_FIXES, f"-I{work}", *[f"-I{path}" for path in include_dirs]]
        objects = []
        for index, source in enumerate(sources):
            out = work / f"{index:03d}_{source.stem}.o"
            result = subprocess.run([str(gcc), *flags, f"-I{source.parent}", "-c", str(source), "-o", str(out)],
                                    capture_output=True, text=True, encoding="utf-8", errors="replace")
            if result.returncode != 0:
                problems.append(f"编译失败 {source.relative_to(ROOT).as_posix()}：\n{result.stderr[-1500:]}")
            else:
                objects.append(out)
        if problems:
            return problems, [], len(sources)
        merged = work / "layers_m33.o"
        subprocess.run([probe_m33.tool(gcc, "ld"), "-r", *map(str, objects), "-o", str(merged)], check=True)
        undefined = subprocess.run([probe_m33.tool(gcc, "nm"), "-u", str(merged)], capture_output=True, text=True,
                                   check=True).stdout.split()
    return [], sorted({word for word in undefined if word != "U"}), len(sources)


def classify(symbols: list[str], declared: dict[str, str]) -> dict[str, object]:
    groups: dict[str, list[str]] = {group: [] for group in GROUPS}
    forbidden, unregistered, libc = [], [], []
    for symbol in symbols:
        if symbol in probe_m33.PROBE_HOOKS:
            continue
        if probe_m33.FORBIDDEN.match(symbol) or VENDOR.match(symbol):
            forbidden.append(symbol)
        elif symbol in declared:
            groups[declared[symbol]].append(symbol)
        elif symbol in LIBC:
            libc.append(symbol)
        else:
            unregistered.append(symbol)
    return {"groups": groups, "forbidden": forbidden, "unregistered": unregistered, "libc": libc}


def contract_diff(groups: dict[str, list[str]], registered: dict[str, list[str]]) -> list[str]:
    """这次用到的与登记的差在哪；空表示一致。"""
    diff = []
    for group in GROUPS:
        have, want = set(groups.get(group, [])), set(registered.get(group, []))
        if have - want:
            diff.append(f"{group} 多用了 {sorted(have - want)}")
        if want - have:
            diff.append(f"{group} 不再用 {sorted(want - have)}")
    unknown = sorted(set(registered) - set(GROUPS))
    if unknown:
        diff.append(f"契约里有不认识的分组 {unknown}")
    return diff


def optional_interfaces() -> dict[str, dict[str, object]]:
    """Opt-in headers are tracked separately from the mandatory M33 link probe."""
    headers = {
        "av.h": "PCM and camera stream v1 operations and integrated device controls",
        "entry.h": "Process lifecycle and immutable registration source",
        "inference.h": "Local person detection",
        "kws_model.h": "Quantized tensor inference for a software wake pipeline",
        "panel.h": "Display stream v1 operations, brightness and touch",
        "scaler.h": "Pixel scaling for local inference",
        "wifi.h": "Wireless scan and provisioning",
        "wifi_types.h": "Wireless scan and provisioning types",
        "worker.h": "Joinable tasks with bounded shutdown",
    }
    optional = {}
    for name, purpose in headers.items():
        header = ROOT / "port/include/xiaotai/port" / name
        text = re.sub(r"/\*.*?\*/|//[^\n]*", "", header.read_text(encoding="utf-8"), flags=re.S)
        text = re.sub(r"(?m)^\s*typedef\b[^;{]+;", "", text)
        symbols = re.findall(r"\b((?:xiaotai|xt|app_kws_model)_\w+)\s*\(", text)
        optional[name] = {"purpose": purpose, "symbols": sorted(set(symbols))}
    return optional


def contract_document(groups: dict[str, list[str]]) -> dict[str, object]:
    return {
        "schema_version": 1,
        "note": "Generated by tools/check_port_contract.py --write: the functions the portable 3.0 layers "
                "need from a platform port (port/<platform>), its network driver (net_platform.h) and the "
                "board package (board_ops.h), audited on Cortex-M33 hard-float. CI fails when the layers "
                "need a function not listed here, or no longer need one that is.",
        "target": "cortex-m33 hard-float (arm-none-eabi-gcc)",
        "groups": {group: sorted(groups[group]) for group in GROUPS},
        "optional_interfaces": optional_interfaces(),
    }


def main(argv: list[str]) -> int:
    probe_m33.utf8_output()
    parser = argparse.ArgumentParser(description="3.0 移植契约：新芯片最少要实现哪些移植函数")
    parser.add_argument("--gcc", help="arm-none-eabi-gcc 的路径")
    parser.add_argument("--report", action="store_true", help="打印分组清单")
    parser.add_argument("--json", action="store_true", help="只输出机器可读的分组清单")
    parser.add_argument("--write", action="store_true", help="按这次的结果重写 port/contract.json")
    args = parser.parse_args(argv)
    gcc = probe_m33.find_gcc(args.gcc)
    if not gcc:
        print("FAIL：找不到 arm-none-eabi-gcc；用 --gcc 或 XIAOTAI_ARM_GCC 指定（本工具不下载编译器）")
        return 2
    problems, symbols, count = compile_layers(gcc)
    if problems:
        print("\n".join(problems))
        print(f"FAIL：{len(problems)}/{count} 个源文件编译失败")
        return 1
    result = classify(symbols, declarations())
    groups = result["groups"]
    document = contract_document(groups)
    if args.json:
        print(json.dumps(document, ensure_ascii=False, indent=2))
    if args.write:
        CONTRACT.write_text(json.dumps(document, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        if not args.json:
            print(f"已写 {CONTRACT.relative_to(ROOT).as_posix()}")
    try:
        stored = json.loads(CONTRACT.read_text(encoding="utf-8"))
        registered = stored["groups"]
    except (OSError, ValueError, KeyError):
        registered = None
    total = sum(len(names) for names in groups.values())
    checks = [("源码全部编译通过", True, ""),
              ("没有 FreeRTOS、C++、原厂 SDK、POSIX 线程符号", not result["forbidden"],
               " ".join(result["forbidden"])),
              ("其余符号都声明在移植头里或在 C 库白名单", not result["unregistered"],
               "未登记 " + " ".join(result["unregistered"]))]
    if registered is None:
        checks.append(("port/contract.json 可读", False, "缺文件或格式不对；用 --write 生成"))
    else:
        checks.append(("可选移植接口与登记一致", stored.get("optional_interfaces") == document["optional_interfaces"],
                       "可选头文件变更，请核实后用 --write 更新登记"))
        diff = contract_diff(groups, registered)
        checks.append((f"与 port/contract.json 一致（{total} 个）", not diff,
                       "；".join(diff) + "（有意改动就用 --write 重写并在 PR 里说明）"))
    if args.json:
        return 0 if all(ok for _, ok, _ in checks) else 1
    print(f"编译：{count}/{count} 个源文件（{' '.join(probe_m33.CFLAGS[:4])}）；外部符号 {len(symbols)} 个："
          + "、".join(f"{group} {len(groups[group])}" for group in GROUPS)
          + f"、C 库 {len(result['libc'])}")
    if args.report:
        print("\n最小 L5 移植函数清单（新芯片在 port/<平台> 和板级包里实现）：")
        for group in GROUPS:
            print(f"  {group}（{len(groups[group])}）：" + (" ".join(groups[group]) or "—"))
    for title, ok, detail in checks:
        print(f"  {'通过' if ok else '不符'}：{title}" + ("" if ok else f" —— {detail}"))
    ok = all(ok for _, ok, _ in checks)
    print(f"{'PASS' if ok else 'FAIL'}：{sum(ok for _, ok, _ in checks)}/{len(checks)} 项")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
