#!/usr/bin/env python3
"""BK7258 方向的裸机探针：用 Arm GCC 按 Cortex-M33 硬浮点把 common/、hal/ 与 core/、app/ 样例的纯 C 源码
交叉编译一遍，`ld -r` 合成一个目标文件，再用 `nm -u` 审计它向外要的每一个符号。

通过条件：
  1. common/、hal/、net/rtc（会话核心与回环后端）、core/media、core/call、core/ai_chat、core/intercom、core/protocol、core/contacts、core/cloud、net/api（请求、回环服务、桌面协议和联系人编解码与实时帧泵）、core/desk、core/bridge、app/desk_console 的源码
     全部编译通过（-Wall -Werror）；
  2. 外部符号里没有任何 FreeRTOS 或 C++ 运行时符号；
  3. 要移植层提供的函数与受控白名单 PORT_WHITELIST 完全一致（不多不少），且每个都声明在
     port/include/ 的公开头里；除已登记的钩子与 RTC 对端外，其余符号都在 C 库白名单 LIBC_WHITELIST 里。
另外输出一张只读缺口表：白名单里每个移植函数，对照 2.x platforms/beken/ 里已经在用的 rtos_*。

本探针只读仓库、只在临时目录产出；不写 port/beken、不下载 BK SDK、不上板。

    python tools/probe_m33.py                       # 编译器从 --gcc、XIAOTAI_ARM_GCC 或 PATH 找
    python tools/probe_m33.py --gcc <...>/bin/arm-none-eabi-gcc --verbose
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MODULES = ("framework", "json", "eventlog")
# 除 common/ 外一起审计的纯 C 层：源码目录和公开头目录。
LAYERS = (("hal/src", "hal/include"), ("net/rtc/src", "net/rtc/include"), ("core/media/src", "core/media/include"),
          ("core/call/src", "core/call/include"), ("core/ai_chat/src", "core/ai_chat/include"),
          ("core/intercom/src", "core/intercom/include"),
          ("core/protocol/src", "core/protocol/include"), ("core/contacts/src", "core/contacts/include"),
          ("core/cloud/src", "core/cloud/include"),
          ("core/desk/src", "core/desk/include"), ("core/live/src", "core/desk/include"), ("core/bridge/src", "core/bridge/include"),
          ("app/desk_console/src", "app/desk_console/include"))
# 单个源文件进探针的：common/at 里只读现场诊断控制台自成一体，不带完整 AT 引擎。
# net/api 只取请求、回环服务、桌面协议和联系人编解码与实时帧泵：HTTP 客户端那一个文件属于联网移植（port/http.h），探针不带。
LIVE_SESSION_TESTS = (
    ROOT / "core/live/tests/live_session_inputs_test.c",
    ROOT / "core/live/tests/live_session_observe_test.c",
    ROOT / "core/live/tests/live_session_profile_test.c",
    ROOT / "core/live/tests/live_session_sound_test.c",
    ROOT / "core/live/tests/live_session_watch_test.c",
)
FILES = (("net/api/src/live_pump.c", "net/api/include"),
         ("common/at/src/at_diag.c", "common/at/include"),
         ("hal/tests/audio_aec_contract.c", "hal/include"),
         ("hal/tests/video_encoder_contract.c", "hal/include"),
         ("net/api/src/cloud_ai_wire.c", "net/api/include"),
         ("net/api/src/cloud_protocol.c", "net/api/include"),
         ("net/api/src/cloud_contacts.c", "net/api/include"),
         ("net/api/src/api.c", "net/api/include"), ("net/api/src/api_loopback.c", "net/api/include"))
# 板级包提供的函数（xiaotai/board_ops.h）：每块板各自定义，不属于移植层。
BOARD_HOOKS = {"xiaotai_board_selected"}
CFLAGS = ["-mcpu=cortex-m33", "-mthumb", "-mfpu=fpv5-sp-d16", "-mfloat-abi=hard", "-std=gnu11", "-Os",
          "-Wall", "-Wextra", "-Werror", "-ffunction-sections", "-fdata-sections"]

# 端口为 xiaotai/config.h 和 xiaotai/port/log.h 提供的两个钩子头。探针给最小版本：
# 配置取默认值；日志落到一个探针专用的输出函数（真端口换成自己的串口或日志）。
PROBE_HEADERS = {
    "xiaotai_config_port.h": "#pragma once\n#define XIAOTAI_CONFIG_KCONFIG 0\n"
                             "#define XIAOTAI_CONFIG_UNSET(default_value) default_value\n",
    "xiaotai_log_port.h": "#pragma once\n"
                          "void xiaotai_probe_log(int level, const char *tag, const char *format, ...);\n"
                          "#define XIAOTAI_LOG_PORT(level, letter, tag, format, ...) \\\n"
                          "    do { if (xiaotai_log_enabled((level), (tag))) "
                          "xiaotai_probe_log((level), (tag), format, ##__VA_ARGS__); } while (0)\n",
}
PROBE_HOOKS = {"xiaotai_probe_log"}
# live_pump 的内部对端由全层 check_port_contract 连同 cloud_rtc.c 一起链接。
RTC_PEERS = {"cloud_rtc_live_bind", "cloud_rtc_live_unbind", "cloud_rtc_live_is_connected",
             "cloud_rtc_live_is_stopping", "cloud_rtc_live_is_owner_thread", "cloud_rtc_live_set_notify"}

# common/ 要移植层提供的函数，受控：common/ 多用或少用一个，都要在这里改并说明。
PORT_WHITELIST = {
    # 时间与系统
    "xiaotai_time_us", "xiaotai_restart",
    # common/at 的只读现场诊断控制台：固件版本、芯片与 ELF 摘要，内存分配失败次数
    "xiaotai_firmware", "xiaotai_mem_failure",
    # net/api 的请求签名：HMAC-SHA256（X-Signature）
    "xiaotai_hmac_sha256",
    # app/desk_console 的 wait 命令
    "xiaotai_delay_ms",
    # 任务
    "xiaotai_task_create", "xiaotai_task_exit", "xiaotai_task_is_current", "xiaotai_task_borrow_current",
    "xiaotai_task_set_current_priority", "xiaotai_task_notify", "xiaotai_task_wait_notify", "xiaotai_task_list",
    # 互斥、信号、队列、临界区
    "xiaotai_mutex_init", "xiaotai_mutex_lock", "xiaotai_mutex_unlock", "xiaotai_mutex_deinit",
    "xiaotai_signal_init", "xiaotai_signal_give", "xiaotai_signal_take", "xiaotai_signal_deinit",
    "xiaotai_queue_init", "xiaotai_queue_send", "xiaotai_queue_receive", "xiaotai_queue_count",
    "xiaotai_queue_deinit",
    "xiaotai_critical_init", "xiaotai_critical_enter", "xiaotai_critical_exit",
    # 内存
    "xiaotai_mem_alloc", "xiaotai_mem_calloc", "xiaotai_mem_free", "xiaotai_mem_has_external",
    "xiaotai_mem_stats",
    # 持久存储与日志
    "xiaotai_kv_init_boot", "xiaotai_kv_get", "xiaotai_kv_set_async", "xiaotai_kv_flush",
    "xiaotai_log_enabled", "xiaotai_log_load",
}

# 允许的 C 库与编译器运行时符号（newlib / libgcc 的 AEABI 辅助函数）。
LIBC_WHITELIST = {
    "memcmp", "memcpy", "memmove", "memset", "memchr", "strchr", "strcmp", "strlen", "strncmp", "strnlen",
    "strncpy", "strrchr", "strstr", "strtod", "strtol", "strtoul", "strtoll", "strtoull",
    "strcpy", "snprintf", "vsnprintf", "abort", "__assert_func",
    "__aeabi_d2f", "__aeabi_d2lz", "__aeabi_d2iz", "__aeabi_dadd", "__aeabi_dcmpeq", "__aeabi_dcmpge",
    "__aeabi_dcmpgt", "__aeabi_dcmple", "__aeabi_dcmplt", "__aeabi_dcmpun", "__aeabi_ddiv", "__aeabi_dmul",
    "__aeabi_dsub", "__aeabi_f2d", "__aeabi_i2d", "__aeabi_l2d", "__aeabi_ui2d", "__aeabi_ul2d",
    "__aeabi_ldivmod", "__aeabi_uldivmod", "__aeabi_d2uiz", "__aeabi_d2ulz",
    "__aeabi_memcpy", "__aeabi_memcpy4", "__aeabi_memset", "__aeabi_memclr", "__aeabi_memclr4",
    "__aeabi_memmove",
}
FORBIDDEN = re.compile(
    r"^(_Z|__cxa_|__gxx_|_Unwind_|__dso_handle|"  # C++ 运行时
    r"(x|v|ux|pv|ul|e)(Task|Queue|Semaphore|EventGroup|Timer|Port|StreamBuffer|MessageBuffer)[A-Z]|"
    r"pvPortMalloc|vPortFree|xPortGetFreeHeapSize|port[A-Z_]|configASSERT)"  # FreeRTOS
)
# 白名单移植函数 → 2.x platforms/beken/ 里功能对应、已经在用的 BK 接口（只读对照，不代表 BK SDK 全部能力）。
BEKEN_CANDIDATES = {
    "xiaotai_time_us": ["rtos_get_time"],
    "xiaotai_delay_ms": ["rtos_delay_milliseconds"],
    "xiaotai_restart": ["bk_reboot"],
    "xiaotai_task_create": ["rtos_create_thread", "rtos_create_psram_thread", "rtos_create_sram_thread"],
    "xiaotai_task_exit": ["rtos_delete_thread"],
    "xiaotai_mutex_init": ["rtos_init_mutex"],
    "xiaotai_mutex_lock": ["rtos_lock_mutex", "rtos_lock_mutex_timeout", "rtos_trylock_mutex"],
    "xiaotai_mutex_unlock": ["rtos_unlock_mutex"],
    "xiaotai_mutex_deinit": ["rtos_deinit_mutex"],
    "xiaotai_signal_init": ["rtos_init_semaphore"],
    "xiaotai_signal_give": ["rtos_set_semaphore"],
    "xiaotai_signal_take": ["rtos_get_semaphore"],
    "xiaotai_signal_deinit": ["rtos_deinit_semaphore"],
    "xiaotai_queue_init": ["rtos_init_queue"],
    "xiaotai_queue_send": ["rtos_push_to_queue"],
    "xiaotai_queue_receive": ["rtos_pop_from_queue"],
    "xiaotai_queue_count": ["rtos_is_queue_empty"],
    "xiaotai_queue_deinit": ["rtos_deinit_queue"],
    "xiaotai_critical_enter": ["rtos_enter_critical"],
    "xiaotai_critical_exit": ["rtos_exit_critical"],
    "xiaotai_mem_alloc": ["os_malloc", "psram_malloc"],
    "xiaotai_mem_calloc": ["os_malloc", "psram_malloc"],
    "xiaotai_mem_free": ["os_free"],
    "xiaotai_mem_has_external": ["rtos_get_psram_free_heap_size"],
    "xiaotai_mem_stats": ["rtos_get_free_heap_size", "rtos_get_psram_free_heap_size",
                          "rtos_get_minimum_free_heap_size"],
    "xiaotai_kv_get": ["ef_get_env_blob"],
    "xiaotai_kv_set_async": ["ef_set_env_blob"],
    "xiaotai_log_enabled": ["BK_LOGI", "BK_LOGW", "BK_LOGE", "BK_LOGD"],
}
FALLBACK_NOTE = {
    "xiaotai_critical_init": "端口内部空实现（2.x 的 rtos_enter/exit_critical 不需要初始化）",
}
WORD_RE = re.compile(r"\b[A-Za-z_][A-Za-z0-9_]*\b")
DECL_RE = re.compile(r"\b(xiaotai_[a-z0-9_]+)\s*\(")


def source_include_flags(source: Path) -> list[str]:
    flags = [f"-I{source.parent}"]
    if source in LIVE_SESSION_TESTS:
        flags.append(f"-I{ROOT}/core/live/src")
    return flags


def find_gcc(option: str | None) -> Path | None:
    for candidate in (option, os.environ.get("XIAOTAI_ARM_GCC"), shutil.which("arm-none-eabi-gcc")):
        if candidate and Path(candidate).is_file():
            return Path(candidate)
    return None


def tool(gcc: Path, name: str) -> str:
    return str(gcc.with_name(gcc.name.replace("gcc", name)))


def port_declarations() -> set[str]:
    names = set()
    for header in (ROOT / "port" / "include").rglob("*.h"):
        text = re.sub(r"/\*.*?\*/|//[^\n]*", "", header.read_text(encoding="utf-8"), flags=re.S)
        text = re.sub(r"^\s*#\s*define[^\n]*(\\\n[^\n]*)*", "", text, flags=re.M)
        names.update(DECL_RE.findall(text))
    return names


def beken_usage() -> Counter:
    counts: Counter = Counter()
    wanted = {name for names in BEKEN_CANDIDATES.values() for name in names}
    base = ROOT / "platforms" / "beken"
    if base.is_dir():
        for path in base.rglob("*"):
            if path.suffix in (".c", ".h", ".cpp", ".cc") and path.is_file():
                counts.update(word for word in WORD_RE.findall(path.read_text(encoding="utf-8", errors="replace"))
                              if word in wanted)
    return counts


def gap_table(required: set[str]) -> list[str]:
    usage = beken_usage()
    rows = ["| 移植函数 | 2.x platforms/beken 已在用的对应（处数） | 判断 |", "|---|---|---|"]
    for name in sorted(required):
        found = [f"`{c}`×{usage[c]}" for c in BEKEN_CANDIDATES.get(name, []) if usage[c]]
        if found:
            verdict = "有对应，按语义包一层"
        elif name in FALLBACK_NOTE:
            verdict = f"缺口，可先用 {FALLBACK_NOTE[name]}"
        else:
            verdict = "缺口：2.x 未用到，需在 BK SDK 里确认"
        rows.append(f"| `{name}` | {'、'.join(found) or '—'} | {verdict} |")
    return rows


def utf8_output() -> None:
    """控制台编码装不下中文时（如 CI 的 cp1252 管道）改用 UTF-8 输出。"""
    for stream in (sys.stdout, sys.stderr):
        try:
            "中".encode(stream.encoding or "ascii")
        except (LookupError, UnicodeEncodeError):
            stream.reconfigure(encoding="utf-8", errors="replace")


def main(argv: list[str]) -> int:
    utf8_output()
    parser = argparse.ArgumentParser(description="Cortex-M33 裸机探针：common/ 向外要哪些符号")
    parser.add_argument("--gcc", help="arm-none-eabi-gcc 的路径")
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args(argv)
    gcc = find_gcc(args.gcc)
    if not gcc:
        print("FAIL：找不到 arm-none-eabi-gcc；用 --gcc 或 XIAOTAI_ARM_GCC 指定（本探针不下载编译器）")
        return 2

    sources = [path for module in MODULES for path in sorted((ROOT / "common" / module / "src").glob("*.c"))]
    sources += [path for source, _ in LAYERS for path in sorted((ROOT / source).glob("*.c"))]
    sources += [ROOT / "core/desk/tests/ui_contract_test.c", ROOT / "core/live/tests/live_business_contract_test.c"]
    sources += LIVE_SESSION_TESTS
    sources += [ROOT / source for source, _ in FILES]
    includes = [ROOT / "port" / "include", ROOT / "common" / "framework" / "internal"]
    includes += [ROOT / "common" / module / "include" for module in MODULES]
    includes += [ROOT / include for _, include in LAYERS]
    includes += [ROOT / include for _, include in FILES]
    problems: list[str] = []
    with tempfile.TemporaryDirectory(prefix="xiaotai-m33-") as tmp:
        work = Path(tmp)
        for name, text in PROBE_HEADERS.items():
            (work / name).write_text(text, encoding="utf-8")
        flags = [*CFLAGS, f"-I{work}", *[f"-I{path}" for path in includes]]
        objects = []
        for index, source in enumerate(sources):
            out = work / f"{index:02d}_{source.parent.parent.name}_{source.stem}.o"
            local = source_include_flags(source)
            result = subprocess.run([str(gcc), *flags, *local, "-c", str(source), "-o", str(out)],
                                    capture_output=True, text=True, encoding="utf-8", errors="replace")
            if result.returncode != 0:
                problems.append(f"编译失败 {source.relative_to(ROOT).as_posix()}：\n{result.stderr[-1500:]}")
            else:
                objects.append(out)
        print(f"编译：{len(objects)}/{len(sources)} 个 common/、hal/、net/、core/、app/ 源文件（{' '.join(CFLAGS[:4])}）")
        if problems:
            print("\n".join(problems))
            return 1
        merged = work / "common_m33.o"
        subprocess.run([tool(gcc, "ld"), "-r", *map(str, objects), "-o", str(merged)], check=True)
        size = subprocess.run([tool(gcc, "size"), str(merged)], capture_output=True, text=True, check=True)
        undefined = subprocess.run([tool(gcc, "nm"), "-u", str(merged)], capture_output=True, text=True,
                                   check=True).stdout.split()
        symbols = sorted({word for word in undefined if word != "U"})
        print(f"体积（text data bss dec）：{' '.join(size.stdout.splitlines()[-1].split()[:4])}")

    declared = port_declarations()
    forbidden = [s for s in symbols if FORBIDDEN.match(s)]
    port_used = {s for s in symbols if s.startswith("xiaotai_") and s not in PROBE_HOOKS | BOARD_HOOKS}
    hooks = {s for s in symbols if s in PROBE_HOOKS | BOARD_HOOKS | RTC_PEERS}
    others = sorted(set(symbols) - port_used - hooks - set(forbidden))
    libc_unknown = [s for s in others if s not in LIBC_WHITELIST]
    missing = sorted(PORT_WHITELIST - port_used)
    extra = sorted(port_used - PORT_WHITELIST)
    undeclared = sorted(port_used - declared)

    print(f"外部符号共 {len(symbols)} 个：移植函数 {len(port_used)}、日志/板级钩子及 RTC 对端 {len(hooks)}、"
          f"C 库 {len(others) - len(libc_unknown)}、FreeRTOS/C++ {len(forbidden)}、未归类 {len(libc_unknown)}")
    if args.verbose:
        print("  实时帧泵：net/api/src/live_pump.c，64 位原子依赖："
              + str(sum(bool(re.fullmatch(r"__atomic_.*_8", name)) for name in symbols)))
        print("  移植函数：" + " ".join(sorted(port_used)))
        print("  C 库：" + " ".join(others))
    checks = [
        ("FreeRTOS/C++ 符号为 0", not forbidden, " ".join(forbidden)),
        (f"移植函数与白名单一致（{len(port_used)}/{len(PORT_WHITELIST)}）", not missing and not extra,
         f"白名单有但没用到 {missing}；用到但不在白名单 {extra}"),
        ("移植函数都声明在 port/include/", not undeclared, " ".join(undeclared)),
        ("其余符号都在 C 库白名单", not libc_unknown, " ".join(libc_unknown)),
    ]
    for title, ok, detail in checks:
        print(f"  {'通过' if ok else '不符'}：{title}" + ("" if ok else f" —— {detail}"))
    print("\n缺口表（只读对照 platforms/beken/ 的 2.x 用法）：")
    print("\n".join(gap_table(port_used)))
    ok = all(ok for _, ok, _ in checks)
    print(f"\n{'PASS' if ok else 'FAIL'}：{sum(ok for _, ok, _ in checks)}/{len(checks)} 项")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
