#!/usr/bin/env python3
"""列出 PR 或本地改动中的受保护框架与契约路径。公开头混提时失败。"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import github_guardrails as gates  # noqa: E402


if __name__ == "__main__":
    raise SystemExit(gates.main())
