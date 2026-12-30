# SPDX-License-Identifier: MIT
"""在主机上模拟 Windows GBK 默认编码，检查 Git 和 nm 输出的解码。"""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import check_commit_hygiene as hygiene
import check_dco as dco
import check_licenses as licenses
import check_port_contract as contract


class CheckScriptsUtf8(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.repo = Path(tmp.name)
        self.git("init")
        self.git("config", "core.quotePath", "false")
        self.git("commit", "--allow-empty", "-m", "基线")
        (self.repo / "中文说明.txt").write_text("中文内容\n", encoding="utf-8")
        self.git("add", ".")
        self.git("commit", "-m", "新增中文说明")

    def git(self, *args):
        subprocess.run(["git", "-c", "user.name=Tester", "-c", "user.email=test@example.org",
                        "-c", "commit.gpgsign=false", *args], cwd=self.repo, check=True,
                       capture_output=True)

    def test_dco_preserves_chinese_subject(self):
        with patch("subprocess.run", side_effect=run_with_gbk_default):
            self.assertIn("新增中文说明", dco.check_commit(self.repo, "HEAD"))

    def test_license_diff_preserves_chinese_path(self):
        with patch("subprocess.run", side_effect=run_with_gbk_default):
            self.assertEqual(licenses.changed_files(self.repo, "HEAD^", "HEAD"), [("A", "中文说明.txt")])

    def test_history_uses_utf8_only_for_text(self):
        # rev-list 仅返回 ASCII 哈希，显式核对编码。路径和对象仍须按字节处理。
        with patch("subprocess.run", side_effect=run_with_gbk_default) as run:
            self.assertEqual(hygiene.scan_history(self.repo, "HEAD^"), [])
        self.assertEqual(run.call_args_list[0].kwargs.get("encoding"), "utf-8")

    def test_nm_preserves_chinese_symbol(self):
        def run_tool(cmd, **kwargs):
            if cmd[0] == "nm":
                return run_with_gbk_default(
                    [sys.executable, "-c", "import sys; sys.stdout.buffer.write('U 中文符号'.encode())"],
                    **kwargs,
                )
            return subprocess.CompletedProcess(cmd, 0)

        with patch.object(contract, "collect_sources", return_value=[]), \
                patch("subprocess.run", side_effect=run_tool):
            self.assertEqual(contract.compile_layers(Path("gcc")), ([], ["中文符号"], 0))


run_process = subprocess.run


def run_with_gbk_default(cmd, **kwargs):
    if kwargs.get("text"):
        kwargs.setdefault("encoding", "gbk")
    return run_process(cmd, **kwargs)


if __name__ == "__main__":
    unittest.main()
