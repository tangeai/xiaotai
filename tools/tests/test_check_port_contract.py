#!/usr/bin/env python3
"""tools/check_port_contract.py 的分组与核对逻辑（不需要 Arm 编译器）：移植函数按声明它的头文件分组，
原厂 SDK、FreeRTOS、C++、POSIX 线程符号一律拒绝，没登记的符号拒绝，登记的契约多一个少一个都算不一致；
仓库里的 port/contract.json 与头文件里的声明对得上。"""
from __future__ import annotations

import json
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import check_port_contract as contract  # noqa: E402


class Classify(unittest.TestCase):
    def setUp(self):
        self.declared = contract.declarations()

    def test_port_functions_are_grouped_by_header(self):
        result = contract.classify(["xiaotai_mutex_lock", "xiaotai_kv_get", "xiaotai_log_enabled",
                                    "xiaotai_restart", "xiaotai_http_perform", "net_platform_udp_open",
                                    "xiaotai_board_selected", "memcpy"], self.declared)
        groups = result["groups"]
        self.assertEqual(groups["OS"], ["xiaotai_mutex_lock"])
        self.assertEqual(groups["KV"], ["xiaotai_kv_get"])
        self.assertEqual(groups["Log"], ["xiaotai_log_enabled"])
        self.assertEqual(groups["Time"], ["xiaotai_restart"])
        self.assertEqual(groups["Net"], ["xiaotai_http_perform", "net_platform_udp_open"])
        self.assertEqual(groups["Board"], ["xiaotai_board_selected"])
        self.assertEqual(result["libc"], ["memcpy"])
        self.assertFalse(result["forbidden"] or result["unregistered"])

    def test_vendor_rtos_cxx_and_thread_symbols_are_refused(self):
        bad = ["esp_timer_get_time", "bk_reboot", "rtos_delay_milliseconds", "xTaskCreate", "vQueueDelete",
               "pvPortMalloc", "_ZdlPv", "__cxa_guard_acquire", "pthread_create", "heap_caps_malloc",
               "nvs_get_str", "TiRtcInit"]
        result = contract.classify(bad, self.declared)
        self.assertEqual(sorted(result["forbidden"]), sorted(bad))
        self.assertFalse(any(result["groups"].values()))

    def test_unknown_symbols_are_unregistered(self):
        result = contract.classify(["xiaotai_made_up_port_call", "some_vendor_call", "fopen"], self.declared)
        self.assertEqual(sorted(result["unregistered"]), ["fopen", "some_vendor_call", "xiaotai_made_up_port_call"])

    def test_probe_log_hook_is_ignored(self):
        result = contract.classify(["xiaotai_probe_log"], self.declared)
        self.assertFalse(any(result["groups"].values()) or result["unregistered"])


class Diff(unittest.TestCase):
    groups = {"OS": ["xiaotai_mutex_lock"], "KV": [], "Log": [], "Time": [], "Net": [], "Board": []}

    def test_same(self):
        self.assertEqual(contract.contract_diff(self.groups, {"OS": ["xiaotai_mutex_lock"]}), [])

    def test_one_more_one_less_and_unknown_group(self):
        diff = contract.contract_diff(self.groups, {"OS": ["xiaotai_mutex_unlock"], "GPU": ["x"]})
        self.assertEqual(len(diff), 3)
        self.assertIn("多用了 ['xiaotai_mutex_lock']", diff[0])
        self.assertIn("不再用 ['xiaotai_mutex_unlock']", diff[1])
        self.assertIn("GPU", diff[2])


class CommittedContract(unittest.TestCase):
    def test_every_registered_function_is_declared_in_its_group(self):
        document = json.loads(contract.CONTRACT.read_text(encoding="utf-8"))
        self.assertEqual(document["schema_version"], 1)
        self.assertEqual(list(document["groups"]), list(contract.GROUPS))
        declared = contract.declarations()
        for group, names in document["groups"].items():
            self.assertEqual(names, sorted(names))
            for name in names:
                self.assertEqual(declared.get(name), group, name)

    def test_each_group_is_not_empty(self):
        document = json.loads(contract.CONTRACT.read_text(encoding="utf-8"))
        for group in contract.GROUPS:
            self.assertTrue(document["groups"][group], group)


if __name__ == "__main__":
    unittest.main()
