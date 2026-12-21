#!/usr/bin/env python3
"""检查已跟踪文件中的密钥、凭证文件和未登记二进制。发现即失败。"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import github_guardrails as gates  # noqa: E402


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=str(gates.ROOT))
    args = parser.parse_args(argv)
    findings = gates.scan_repository(Path(args.root))
    if findings:
        sys.stderr.write("提交卫生检查失败：\n")
        for item in findings:
            sys.stderr.write(f"  {item}\n")
        return 1
    print("提交卫生检查通过")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
