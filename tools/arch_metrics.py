#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""3.0 architecture metrics. --diff compares the Git merge base
with the current worktree (including untracked, non-ignored sources).
Counts are lexical, without preprocessing. History uses available non-merge
commits. Rewrite factor = added + deleted lines divided by current LOC.
"""
from __future__ import annotations

import argparse
import ast
from collections import Counter
from contextlib import redirect_stdout
from dataclasses import dataclass, field
from functools import lru_cache
import io
import json
from pathlib import Path
import posixpath
import re
import subprocess
import sys
import time
import tokenize

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_3_0_boundaries import (
    CR02_SOURCE_RE, HEADER_SUFFIXES, LAYERS, PLUGIN_ROOT, PRODUCT_LEDGER, SOURCE_SUFFIXES,
    VENDOR_RE, classify_repo_path, is_module_test_file,
)
from github_guardrails import is_protected_path

TABLE = "tools/3_0_header_layers.json"
LAYOUT = "tools/firmware_layout_allowlist.txt"
POLICY = "tools/3_0_policy.json"
DUAL = "tools/3_0_dual_track_ledger.json"
EXCEPTIONS = "tools/3_0_boundary_exceptions.json"
ROOTS = {"assembly", "app", "core", "common", "net", "media", "hal", "port", "boards", "firmware"}
LABELS = [
    "边界例外与政策", "头层登记", "生产源码行数", "live_state_t bool",
    "①–④ 芯片条件编译", "② 线协议", "跨层暗门", "受保护头与无版本 ops",
    "双轨台账", "live_assembly.h 扇入", "core/live 与 core/desk 占②层源码行数", "①–④ 忙等",
]
C_FILES = tuple(SOURCE_SUFFIXES)
BUILD = ("CMakeLists.txt", ".cmake")
FRICTION_BUDGETS = {"same_chip_boards": 4, "new_chips": 8}
NON_CHIP_PORTS = {"common", "include", "tests", "host", "win32"}


THRESHOLD_KEYS = {
    "red": {
        "R1": {"ledger_growth"}, "R2": {"new_stale_or_wrong"},
        "R3": {"new_cross_layer"}, "R4": {"new_hardware"},
        "R5": {"live_bool_growth"}, "R6": {"new_wire"},
        "R7": {"new_busy_wait"}, "R8": {"hot_file_lines", "max_growth"},
    },
    "yellow": {
        "size": {"new_file_lines", "function_lines"},
        "contracts": {"header_growth", "monthly_growth_percent", "new_unversioned_ops", "new_missing"},
        "fan_in": {"file_growth", "new_layers"},
    },
}


def check_keys(value, expected, name):
    if not isinstance(value, dict):
        raise ValueError(f"{name}: expected object")
    missing = sorted(set(expected) - value.keys())
    unknown = sorted(value.keys() - set(expected))
    if missing or unknown:
        raise ValueError(f"{name}: missing {missing}, unknown {unknown}")


def thresholds():
    path = Path(__file__).with_name("arch_metrics_thresholds.json")
    config = json.loads(path.read_text(encoding="utf-8"))
    check_keys(config, THRESHOLD_KEYS, "root")
    for group, rules in THRESHOLD_KEYS.items():
        check_keys(config[group], rules, group)
        for rule, keys in rules.items():
            values = config[group][rule]
            check_keys(values, keys, f"{group}.{rule}")
            for key, value in values.items():
                if type(value) is not int or value < 0:
                    raise ValueError(f"{group}.{rule}.{key}: expected non-negative integer")
    return config["red"], config["yellow"]


try:
    RED, YELLOW = thresholds()
except (OSError, ValueError) as exc:
    if __name__ != "__main__":
        raise
    sys.exit(f"arch_metrics: arch_metrics_thresholds.json: {exc}")

HOT_LINES = RED["R8"]["hot_file_lines"]
FUNCTION_LINES = YELLOW["size"]["function_lines"]


@lru_cache(maxsize=1)
def repo_root():
    return Path(subprocess.check_output(["git", "-C", ".", "rev-parse", "--show-toplevel"],
                                        text=True).rstrip("\n"))


def git(*args, data=None):
    return subprocess.run(["git", "-C", repo_root(), *args], input=data, stdout=subprocess.PIPE,
                          check=True).stdout


def relevant(path):
    if re.search(r"/(?:shards/\w+_font_\w+\.inc|ui_font_cn_\d+\.c)$", path):
        return False
    return (path in (TABLE, POLICY, PRODUCT_LEDGER, DUAL, EXCEPTIONS, LAYOUT)
            or path.lower().endswith(C_FILES + (".py",))
            or path.endswith(BUILD + (".lua", ".sh"))
            or path.startswith("products/") and path.endswith("/product.json"))


def worktree():
    root = repo_root()
    files = {}
    for raw in git("ls-files", "-z", "--cached", "--others", "--exclude-standard").split(b"\0"):
        name = raw.decode()
        if relevant(name):
            path = root / name
            if not path.is_symlink() and path.is_file():
                files[name] = path.read_text(encoding="utf-8", errors="replace")
    return files


def merge_base(ref):
    commit = git("rev-parse", "--verify", "--end-of-options", ref + "^{commit}").strip()
    try:
        return git("merge-base", commit, "HEAD").decode().strip()
    except subprocess.CalledProcessError as exc:
        if exc.returncode != 1 or git("rev-parse", "--is-shallow-repository").strip() != b"true":
            raise
        print("WARNING shallow history, comparing against", ref, file=sys.stderr)
        return commit.decode()


def protected_header(path):
    return path.endswith((".h", ".hpp")) and is_protected_path(path)


def baseline(ref, include=relevant):
    """Batch-read blobs without checking out or executing code from ref."""
    tree = git("rev-parse", "--verify", "--end-of-options", ref + "^{tree}").strip()
    blobs = {}
    for row in git("ls-tree", "-rz", tree).split(b"\0"):
        if row.startswith(b"100"):
            meta, name = row.split(b"\t", 1)
            if include(name.decode()):
                blobs[name.decode()] = meta.split()[-1]
    stream = io.BytesIO(git("cat-file", "--batch", data=b"".join(v + b"\n" for v in blobs.values())))
    files = {}
    for name in blobs:
        size = int(stream.readline().split()[2])
        files[name] = stream.read(size).decode(errors="replace")
        stream.read(1)
    return files


def layer(path):
    if path.startswith(("core/media/", "core/media_plugins/")):
        return "media"
    if path.startswith("common/framework/"):
        return "framework"
    if path.startswith("net/"):
        return "net"
    return classify_repo_path(path) or path.split("/")[0]


def quota(row):
    count = row.get("count", 1) if isinstance(row, dict) else 1
    if type(count) is not int or count < 0:
        raise ValueError(f"invalid ledger count: {count!r}")
    return count


def ledger_count(value, weight=quota):
    """Lists are row collections. Nested policy sections may group multiple lists."""
    if isinstance(value, list):
        return sum(weight(row) for row in value)
    if isinstance(value, dict):
        if "path" in value or "issue" in value or "count" in value:
            return weight(value)
        return sum(ledger_count(v, weight) for k, v in value.items() if not k.startswith("_"))
    return 0


def header_errors(files):
    table = json.loads(files.get(TABLE, "{}")).get("headers", {})
    actual = {}
    duplicates = []
    # Match header_index for both namespaced and flat public include paths.
    roots = {top: i for i, top in enumerate((*LAYERS, "boards"))}
    headers = (path for path in files if "/include/" in path and path.split("/")[0] in roots)
    for path in sorted(headers, key=lambda p: (roots[p.split("/")[0]], Path(p))):
        if (Path(path).suffix.lower() not in HEADER_SUFFIXES or path.startswith(PLUGIN_ROOT)
                or is_module_test_file(path)):
            continue
        owner = classify_repo_path(path)
        if owner != "port":
            key = path.rsplit("/include/", 1)[1]
            if key in actual:
                duplicates.append(f"{key} ({path})")
            actual[key] = owner
    return {"duplicate": duplicates, "stale": sorted(table.keys() - actual.keys()),
            "missing": sorted(actual.keys() - table.keys()),
            "wrong": sorted(k for k in actual.keys() & table.keys() if actual[k] != table[k])}


# Preserve newlines for LOC and preserve literals only for include/JSON checks.
TOKEN = re.compile(r"""//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'""", re.S)
INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.M)
CHIP = re.compile(r"(?i)(?:^|_)(?:esp32\w*|esp_platform|esp_idf\w*|bk7\d{3}\w*|"
                  r"beken|armino|freertos|sf32\w*|rv11\d\d|xtensa)(?:_|$)")
GUARD = re.compile(r"^\s*#\s*(?:if|ifdef|ifndef|elif)\b(.*)", re.M)
COMMAND = re.compile(
    r"(?:^\s*#\s*define\s+(\w+)[ \t]+|\b(\w+)\s*=(?!=)\s*)"
    r"(?:\(\s*(?:\w+\s*\)\s*)?)*(0x[\da-f]{4})[ul]*\b", re.M | re.I)
COMMAND_NAME = re.compile(r"(?:^|_)(?:CMD|COMMAND|OPCODE|WIRE|PROTO(?:COL)?|MSG_ID)(?:_|$)", re.I)
WECHAT = re.compile(r'\b(?:\w*openid\w*|wx_(?:user|id)\w*)\b|"wx_\w+"', re.I)
UI_CONTRACTS = {"common/framework/include/xiaotai/" + name
                for name in ("ui_contract.h", "desk_ui_contract.h", "ui_surface.h")}
EXTERN = re.compile(r"\bextern\s+(?:\w+[\s*]+)+xiaotai_(hal|net|media|ui)_(\w+)\s*\([^;{}]*\)\s*;")
CROSS = re.compile(r"(?:^|(?<=[;}]))\s*(?!return\b)(?:\w+[\s*]+)+"
                   r"(xiaotai_(?:hal|net|media|ui)_\w+)\s*\([^;{}]*\)\s*;", re.M)
WEAK = re.compile(r"__attribute__\s*\(\s*\(\s*(?:__)?weak(?:__)?\s*\)\s*\)")
FUNCTION = re.compile(r"(\w+)\s*\([^;{}]*\)\s*$")
STRUCT = re.compile(r"typedef\s+struct(?:\s+\w+)?\s*$")


def strip_comments(text):
    return TOKEN.sub(lambda m: " " + "\n" * m[0].count("\n") if m[0][0] == "/" else m[0], text)


def blocks(code):
    """Yield top-level brace pairs, including nested structs in their parent."""
    depth = 0
    for token in re.finditer(r"[{}]", code):
        if token[0] == "{":
            if depth == 0:
                start = token.start()
            depth += 1
        elif depth:
            depth -= 1
            if depth == 0:
                yield start, token.end()


def stmt_end(tokens, pairs, start):
    """Return the first token after one C statement, including an attached else."""
    if start >= len(tokens):
        return start
    head = tokens[start]
    if head == "{":
        return pairs.get(start, start) + 1
    if head in ("if", "while", "for", "switch") and start + 1 in pairs:
        end = stmt_end(tokens, pairs, pairs[start + 1] + 1)
        if head == "if" and tokens[end:end + 1] == ["else"]:
            return stmt_end(tokens, pairs, end + 1)
        return end
    if head == "do":
        end = stmt_end(tokens, pairs, start + 1)
        if tokens[end:end + 2] == ["while", "("] and end + 1 in pairs:
            end = pairs[end + 1] + 1
            end += int(tokens[end:end + 1] == [";"])
        return end
    end = start
    while end < len(tokens) and tokens[end] not in (";", "}"):
        end = pairs.get(end, end) + 1
    return end + int(tokens[end:end + 1] == [";"])


def busy_loops(code):
    """Match balanced loop headers and bodies, ignoring the trailing while of do."""
    if "xiaotai_delay_ms" not in code:
        return
    tokens = re.findall(r"\w+|[^\s]", code)
    pairs, stack = {}, []
    for i, token in enumerate(tokens):
        if token in ("(", "{"):
            stack.append(i)
        elif stack and (tokens[stack[-1]], token) in (("(", ")"), ("{", "}")):
            pairs[stack.pop()] = i
    tails = set()
    for i, token in enumerate(tokens):
        if token not in ("while", "for", "do") or i in tails:
            continue
        start = i + 1
        if token != "do":
            if start not in pairs or tokens[start] != "(":
                continue
            start = pairs[start] + 1
        if start >= len(tokens) or tokens[start] == ";":
            continue
        end = stmt_end(tokens, pairs, start)
        if token == "do" and tokens[end:end + 2] == ["while", "("] and end + 1 in pairs:
            tails.add(end)  # Macro definitions often omit the final semicolon.
            if tokens[end + 2:pairs[end + 1]] in (["0"], ["false"]):
                continue
        if any(tokens[j] == "xiaotai_delay_ms" and tokens[j + 1] == "("
               for j in range(start, min(end, len(tokens) - 1))):
            yield token


def bool_fields(body):
    body = re.sub(r"(?m)^[ \t]*#.*$", "", body)
    body = re.sub(r"\b_Atomic\s*\(\s*(?:bool|_Bool)\s*\)", "_Atomic_bool", body)
    body = re.sub(r"\[[^;{}]*?\]", "[]", body)
    pattern = r"\s*(?:(?:const|volatile|_Atomic)\s+)*(?:bool|_Bool|_Atomic_bool)\b"
    for declaration in re.split(r"[;{}]", body):
        prefix = re.match(pattern, declaration)
        if not prefix or "(" in declaration:
            continue
        for field_name in declaration[prefix.end():].split(","):
            if re.fullmatch(r"\s*(?:(?:const|volatile)\s+)*\w+\s*(?:\[\]\s*)*(?::[^,]+)?", field_name):
                yield field_name


def module(path):
    parts = path.split("/")
    return parts[:1] if len(parts) < 2 or parts[1] in ("src", "include", "internal") else parts[:2]


def private_import(path, target):
    if "../" not in target or "src" not in target.split("/"):
        return False
    dest = posixpath.normpath(posixpath.join(posixpath.dirname(path), target))
    return module(path) != module(dest)


PORT_HEADERS = "port/include/xiaotai/port/"
OPS_SNAPSHOT = "tests/host/format_ops_contract.c"
OPS_PREFIX = re.compile(r"\s*(?:uint16_t\s+major\s*(?:,|;\s*uint16_t)\s*minor\s*;\s*"
                        r"uint32_t\s+size|xiaotai_ops_version_t\s+\w+)\s*;")


def ops_guards(files):
    """Read ABI snapshot invocations from the tree being measured, including --diff's base."""
    abi = TOKEN.sub(" ", files.get(OPS_SNAPSHOT, ""))
    guards = {("ops_version", f"xiaotai_{name}_t") for name in
              re.findall(r"(?m)^\s*TAIL\(\s*(\w+_ops)\s*,[^;]+?\)\s*;", abi)}
    guards.update(("struct_size", f"xiaotai_{name}_t") for name in
                  re.findall(r"(?m)^\s*FIELD\(\s*(\w+_ops)\s*,\s*struct_size\s*,[^;]+?\)\s*;", abi))

    chip = TOKEN.sub(" ", files.get(PORT_HEADERS + "chip.h", ""))
    cap = re.search(r"typedef\s+struct(?:\s+\w+)?\s*\{([^{}]*)\}\s*xiaotai_chip_cap_t\s*;", chip)
    if not cap or not all(re.search(pattern, cap[1]) for pattern in (
            r"\buint32_t\s+struct_size\s*;", r"\buint32_t\s+id\s*;",
            r"\buint32_t\s+major\s*,\s*minor\s*,\s*patch\s*;",
            r"\buint32_t\s+ops_size\s*;", r"\bconst\s+void\s*\*\s*ops\s*;")):
        return guards

    ids = set(re.findall(r"(?m)^\s*#\s*define\s+XIAOTAI_CHIP_(\w+)\s+\d+[uU]?\s*$", chip))
    snapshots = set(re.findall(r"(?m)^\s*CHIP_OPS\(\s*(\w+)\s*,\s*\w+\s*,\s*\w+\s*,\s*\d+\s*\);", abi))
    families = {}
    for path, text in files.items():
        if not re.fullmatch(PORT_HEADERS + r"\w+\.h", path):
            continue
        family = "cache" if path.endswith("/mem.h") else Path(path).stem
        code = TOKEN.sub(" ", text)
        versions = re.findall(rf"(?m)^\s*#\s*define\s+XIAOTAI_{family.upper()}_API_VERSION_"
                              r"(MAJOR|MINOR|PATCH)\s+\d+[uU]?\s*$", code)
        if set(versions) == {"MAJOR", "MINOR", "PATCH"}:
            families[family] = (path, code)

    for family, (path, code) in families.items():
        if family.upper() not in ids:
            continue
        for name in snapshots:
            if name == family or name.startswith(family + "_"):
                guards.add((path, f"xiaotai_{name}_ops_t"))
        # STREAM has no discovery ID. Its users alias it as their base ops.
        if ("stream" in snapshots and "stream" in families and
                re.search(rf"\btypedef\s+xiaotai_stream_ops_t\s+xiaotai_{family}_ops_t\s*;", code)):
            guards.add((families["stream"][0], "xiaotai_stream_ops_t"))
    return guards


def versioned_ops(path, name, body, guards):
    if OPS_PREFIX.match(body) or (path, name) in guards:
        return True
    for kind, member in (("xiaotai_ops_version_t", "ops_version"), ("size_t", "struct_size")):
        if (member, name) in guards and re.search(rf";\s*{kind}\s+{member}\s*;\s*$", body):
            return True
    return False


@dataclass
class Scan:
    ledgers: dict
    headers: dict
    rows: dict
    sizes: dict = field(default_factory=dict)
    protected: dict = field(default_factory=dict)
    ops: set = field(default_factory=set)
    ops_guards: set = field(default_factory=set)
    functions: dict = field(default_factory=dict)
    hub: set = field(default_factory=set)
    hits: Counter = field(default_factory=Counter)
    flags: int = 0
    guards: int = 0

    def production(self):
        return {p: n for p, n in self.sizes.items()
                if p.split("/")[0] in ROOTS and p.endswith(C_FILES + (".lua",))}

    def hit(self, rule, path, kind, detail=""):
        self.hits[rule, path, kind, detail] += 1

    def python_functions(self, path, text):
        try:
            tree = ast.parse(text)
        except SyntaxError:
            return  # Syntax is checked separately, never turn a warning into a failure.
        for node in ast.walk(tree):
            if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
                size = node.end_lineno - node.lineno + 1
                if size > FUNCTION_LINES:
                    self.functions[path, node.name] = size

    def structures(self, path, code):
        previous = 0
        for start, end in blocks(code):
            prefix = code[previous:start].rsplit(";", 1)[-1]
            previous = end
            if STRUCT.search(prefix):
                name = re.match(r"\s*(\w+)\s*;", code[end:end + 200])
                if not name:
                    continue
                body = code[start + 1:end - 1]
                if name[1] == "live_state_t":
                    self.flags += sum(1 for _ in bool_fields(body))
                if (path in self.protected and name[1].endswith("_ops_t")
                        and not versioned_ops(path, name[1], body, self.ops_guards)):
                    self.ops.add((path, name[1]))
            elif end - start > FUNCTION_LINES:
                func = FUNCTION.search(prefix)
                if func:
                    signature = prefix[func.start():]
                    lines = code.count("\n", start, end) + 1 + signature.count("\n")
                    if lines > FUNCTION_LINES:
                        self.functions[path, func[1]] = lines

    def source(self, path, text, allowed):
        group = layer(path)
        clean = re.sub(r'extern\s+"C"\s*\{', ' ', strip_comments(text))
        code = TOKEN.sub(lambda m: " " + "\n" * m[0].count("\n"), clean)
        if protected_header(path):
            self.protected[path] = self.sizes[path]
        self.structures(path, code)
        if path.split("/")[0] not in ROOTS:
            return
        upper = group in ("assembly", "app", "contract", "core", "framework")
        for header in INCLUDE.findall(clean):
            if header.split("/")[-1] == "live_assembly.h":
                self.hub.add(path)
            if private_import(path, header):
                self.hit(3, path, "private-include", header)
            if upper and (VENDOR_RE.match(header) or CR02_SOURCE_RE.search(header)):
                self.hit(4, path, "vendor", header)
            if group == "core" and re.search(r"(^|/)c?json[^/]*\.h$", header, re.I):
                self.hit(6, path, "json", header)
        if path.startswith("common/") and "/include/" in path:
            for match in CROSS.finditer(code):
                if path in UI_CONTRACTS and match[1].startswith("xiaotai_ui_"):
                    continue
                if (path == "common/framework/include/xiaotai/ota_writer.h"
                        and match[1] in {"xiaotai_hal_ota_writer", "xiaotai_hal_ota_observer"}):
                    continue
                self.hit(3, path, "common", match[1])
        if path.endswith((".c", ".cc", ".cpp", ".cxx")):
            owner = "ui" if group in ("app", "contract") else group.split("_")[0]
            for prefix, name in EXTERN.findall(code):
                if prefix != owner:
                    self.hit(3, path, "extern", f"xiaotai_{prefix}_{name}")
        if path not in allowed:
            for _ in WEAK.finditer(code):
                self.hit(3, path, "weak")
        if upper or group in ("net", "media"):
            for condition in GUARD.findall(code):
                for word in re.findall(r"\w+", condition):
                    if CHIP.search(word):
                        self.guards += 1
                        if upper:
                            self.hit(4, path, "chip", word)
                        break
            for _ in busy_loops(code):
                self.hit(7, path, "busy-wait")
        if upper:
            for match in CR02_SOURCE_RE.finditer(code):
                self.hit(4, path, "hardware", match[0])
            for call in re.findall(r"\b((?:esp|bk)_\w+)\s*\(", code):
                self.hit(4, path, "sdk", call)
        if group == "core":
            for macro, enum, value in COMMAND.findall(code):
                name = macro or enum
                if COMMAND_NAME.search(name):
                    self.hit(6, path, "command", name + "=" + value.lower())
            for word in WECHAT.findall(clean):
                self.hit(6, path, "wechat", word)


def python_names(text):
    # Keep complete names already read if a worktree edit ends mid-expression.
    try:
        for token in tokenize.generate_tokens(io.StringIO(text).readline):
            if token.type == tokenize.NAME:
                yield token.string
    except (tokenize.TokenError, IndentationError):
        return


def has_marker(files, path, marker):
    text = files.get(path, "")
    if path.lower().endswith(".py"):
        return marker in python_names(text)
    return re.search(r"(?<!\w)" + re.escape(marker) + r"(?!\w)", strip_comments(text)) is not None


def dual_tracks(files):
    entries = json.loads(files.get(DUAL, "[]"))
    if not isinstance(entries, list):
        raise ValueError("expected a list")
    tracks = {}
    seen = set()
    fields = {"id", "name", "layer", "introduced_for", "remove_when", "status"}
    for index, row in enumerate(entries):
        check_keys(row, fields | {"owner_issue", "markers"}, f"entry {index}")
        for key in fields:
            if not isinstance(row[key], str) or not row[key].strip():
                raise ValueError(f"entry {index}: invalid {key}")
        name = row["id"]
        if not re.fullmatch(r"[a-z][a-z0-9-]*", name) or name in tracks:
            raise ValueError(f"invalid or duplicate id {name}")
        if type(row["owner_issue"]) is not int or row["owner_issue"] <= 0:
            raise ValueError(f"{name}: invalid owner_issue")
        if row["status"] != "active":
            raise ValueError(f"{name}: expected active status")
        markers = row["markers"]
        if not isinstance(markers, dict) or not markers:
            raise ValueError(f"{name}: expected markers")
        for path, marker in markers.items():
            if (path == DUAL or path not in files or layer(path) != row["layer"]
                    or not isinstance(marker, str) or not marker.strip()
                    or not has_marker(files, path, marker)):
                raise ValueError(f"{name}: stale or invalid marker {path} {marker}")
            if (path, marker) in seen:
                raise ValueError(f"{name}: duplicate marker {path} {marker}")
            seen.add((path, marker))
        tracks[name] = markers
    return tracks


# Detect new legacy identifiers even when the ledger itself was not touched.
COMPAT_SYMBOL = re.compile(r"\b(?:\w+_)?legacy_\w+\b", re.I)


def compat_symbols(path, text):
    if path.lower().endswith(".py"):
        return {name for name in python_names(text) if COMPAT_SYMBOL.fullmatch(name)}
    return set(COMPAT_SYMBOL.findall(TOKEN.sub(" ", text)))


def nonproduction(path, text):
    parts = path.split("/")
    return (bool({"tests", "test", "generated", "third_party", "vendor"} & set(parts))
            or parts[-1].startswith("test_") or path.endswith(("_test.c", "_test.h", "_test.cpp"))
            or bool(re.search(r"(?i)auto.generated|generated by|@generated|do not edit", text[:300])))


def check_dual_diff(old, files, unchanged):
    before, after = dual_tracks(old), dual_tracks(files)
    if DUAL in old and DUAL not in files:
        raise ValueError("retain the ledger even when empty")
    if DUAL not in old and DUAL in files:
        # Bootstrap only paths independently verified in the merge base.
        # R1 then compares the same inventory on both sides.
        dual_tracks({**old, DUAL: files[DUAL]})
        old[DUAL] = files[DUAL]
    else:
        for name, markers in after.items():
            if not markers.items() <= before.get(name, {}).items():
                raise ValueError(f"new or replaced track {name}")
        for name, markers in before.items():
            for path, marker in sorted(markers.items() - after.get(name, {}).items()):
                if has_marker(files, path, marker):
                    raise ValueError(f"{name}: unregistered marker {path} {marker}")
    watched = {(path.lower().endswith(".py"), marker)
               for markers in (before or after).values() for path, marker in markers.items()}
    for path in sorted(files.keys() - unchanged):
        if files[path] == old.get(path):
            continue
        if (path.split("/")[0] not in ROOTS | {"tools"} or nonproduction(path, files[path])
                or not path.lower().endswith(C_FILES + (".py",))):
            continue
        for python, marker in sorted(watched):
            if (path.lower().endswith(".py") == python and marker in files[path]
                    and has_marker(files, path, marker) and not has_marker(old, path, marker)):
                raise ValueError(f"unregistered marker {path} {marker}")
        added = compat_symbols(path, files[path]) - compat_symbols(path, old.get(path, ""))
        if added:
            raise ValueError(f"unregistered legacy symbols {path} {sorted(added)}")


def scan(files, *, unchanged=frozenset()):
    ledgers = {p: json.loads(files.get(p, "[]")) for p in (EXCEPTIONS, POLICY, DUAL)}
    rows = {p: ledger_count(v, lambda _: 1) for p, v in ledgers.items()}
    result = Scan(ledgers={p: rows[p] if p == POLICY else ledger_count(v) for p, v in ledgers.items()},
                  rows=rows,
                  headers=header_errors(files), ops_guards=ops_guards(files))
    policy = ledgers[POLICY]
    weak = policy.get("weak_allowlist", []) if isinstance(policy, dict) else []
    if not isinstance(weak, list):
        raise ValueError("weak_allowlist must be a list")
    allowed = set()
    for item in weak:
        path = item.get("path") if isinstance(item, dict) else item
        if not isinstance(path, str) or not path.strip():
            raise ValueError("weak_allowlist requires a non-empty path")
        allowed.add(path)
    for path, text in files.items():
        # Equal per-file counts cancel. Keep all paths for header_errors above and
        # all hub consumers for the set of layers, including unchanged ones.
        # Changing only chip.h or an ABI snapshot can invalidate unchanged ops.
        if (path in unchanged and "live_assembly.h" not in text and "live_state_t" not in text
                and not ("_ops_t" in text and protected_header(path))):
            continue
        parts = path.split("/")
        if path.endswith("_test.c") and "src" in parts:
            result.hit(3, path, "src-test")
        if nonproduction(path, text):
            continue
        if path.endswith(BUILD):
            for target in re.findall(r'(?:\.\./)+[\w./-]*?/src/?(?=["\s)]|$)', re.sub(r"#.*", "", text)):
                if private_import(path, target):
                    result.hit(3, path, "cmake", target)
        elif path.endswith(C_FILES + (".lua", ".py", ".sh")):
            result.sizes[path] = len(text.splitlines())
            if path.endswith(C_FILES):
                result.source(path, text, allowed)
            elif path.endswith(".py") and result.sizes[path] > FUNCTION_LINES:
                result.python_functions(path, text)
        elif path.endswith("/product.json"):
            for match in CR02_SOURCE_RE.finditer(text):
                result.hit(4, path, "product", match[0])
    return result


def history(sizes, head):
    now = time.time()
    days = (7, 30)
    commits = {d: Counter() for d in days}
    churn = {d: Counter() for d in days}
    log = git("-c", "core.quotepath=false", "log", "--no-merges", "--no-renames", "--since=30 days ago",
              "--format=@%ct %s", "--numstat", head).decode(errors="replace") if head else ""
    windows = []
    for line in log.splitlines():
        if line.startswith("@"):
            stamp, _, subject = line[1:].partition(" ")
            windows = [d for d in days if now - int(stamp) <= d * 86400]
            kind = re.match(r"^(fix|refactor)(?:\([^)]*\))?!?[:：]", subject, re.I)
            if kind:
                for d in windows:
                    commits[d][kind[1].lower()] += 1
        elif line and line[0].isdigit():
            added, deleted, path = line.split("\t", 2)
            if sizes.get(path, 0) > HOT_LINES:
                for d in windows:
                    churn[d][path] += int(added) + int(deleted)
    result = {}
    for d, counts in commits.items():
        fix, refactor = counts["fix"], counts["refactor"]
        result[f"{d}d"] = dict(fix=fix, refactor=refactor,
                               fix_refactor=round(fix / refactor, 3) if refactor else None,
                               rewrite={p: round(n / sizes[p], 3) for p, n in churn[d].most_common()})
    result["shallow"] = git("rev-parse", "--is-shallow-repository").strip() == b"true"
    return result


def onboarding_changes(head, days, shallow):
    """Yield added paths and pre-existing paths, counting a rename once at its source."""
    if not head:
        return
    log = git("log", "--root", "--no-merges", "--find-renames", f"--since={days} days ago",
              "--format=%x00%H %P", "--name-status", "-z", head)
    # Extra NUL before each header. Git paths can contain tabs and newlines.
    for record in log.decode(errors="replace").strip("\0").split("\0\0"):
        header, _, changes = record.partition("\0")
        commit, _, parent = header.partition(" ")
        if not changes or (shallow and not parent):
            # A shallow boundary looks like a root adding the entire snapshot.
            continue
        added, existing = [], []
        fields = iter(changes.lstrip("\n").split("\0"))
        for status in fields:
            path = next(fields)
            if status.startswith("R"):
                next(fields)  # destination
            (added if status == "A" else existing).append(path)
        yield commit, parent, added, existing


def new_ports(parent, added):
    candidates = {path.split("/")[1] for path in added
                  if path.startswith("port/") and path.count("/") >= 2} - NON_CHIP_PORTS
    if parent and candidates:
        # The port may predate the window or have been added on another branch.
        directories = git("ls-tree", "-dz", "--name-only", parent, "--", "port/")
        candidates -= {path.removeprefix("port/") for path in
                       directories.decode(errors="replace").split("\0")}
    return sorted(candidates)


def board_platform(commit, path):
    # Only mixed commits need manifest contents. Older manifests can lack a platform.
    try:
        board = json.loads(git("cat-file", "blob", f"{commit}:{path}"))
    except (ValueError, RecursionError, subprocess.CalledProcessError):
        return None
    return board.get("platform") if isinstance(board, dict) else None


def onboarding_friction(head, days, shallow):
    boards, chips = [], []
    for commit, parent, added, existing in onboarding_changes(head, days, shallow):
        ports = new_ports(parent, added)
        for chip in ports:
            local = (f"port/{chip}/", f"firmware/{chip}/")
            files = sum(not path.startswith(local) for path in existing)
            chips.append(dict(commit=commit, path=f"port/{chip}", files=files,
                              over_budget=files > FRICTION_BUDGETS["new_chips"]))
        for path in added:
            if not re.fullmatch(r"boards/[^/]+/[^/]+/board\.json", path):
                continue
            if ports and board_platform(commit, path) in ports:
                continue  # The first board belongs to its new platform.
            board = posixpath.dirname(path)
            files = len(added) + len(existing)
            outside = sum(not p.startswith(board + "/") for p in added + existing)
            boards.append(dict(commit=commit, path=board, files=files, outside_board=outside,
                               over_budget=files > FRICTION_BUDGETS["same_chip_boards"] or outside > 0))

    def group(entries):
        return dict(count=len(entries), over_budget=sum(e["over_budget"] for e in entries), entries=entries)

    return dict(window_days=days, budgets=FRICTION_BUDGETS,
                same_chip_boards=group(boards), new_chips=group(chips))


def monthly_growth(head, lines):
    """Compare two M8 snapshots so renames, deletes, merges and local edits count once."""
    threshold = YELLOW["contracts"]["monthly_growth_percent"]
    ref = git("rev-list", "--first-parent", "-1", "--before=30 days ago", head).decode().strip() if head else ""
    if not ref:
        return dict(baseline=None, baseline_lines=None, delta_lines=None, growth_percent=None,
                    threshold_percent=threshold, warning=None)
    headers = baseline(ref, protected_header)
    before = sum(len(text.splitlines()) for path, text in headers.items() if not nonproduction(path, text))
    delta = lines - before
    # A new surface from a zero baseline warrants review, but has no finite percentage.
    return dict(baseline=ref, baseline_lines=before, delta_lines=delta,
                growth_percent=round(100 * delta / before, 2) if before else None,
                threshold_percent=threshold, warning=100 * delta > threshold * before)


def summarize(scan, head, friction_days):
    def totals(rule):
        counts = Counter()
        for (number, _, kind, _), n in scan.hits.items():
            if number == rule:
                counts[kind] += n
        return dict(counts)

    sizes = scan.production()
    core = sum(n for p, n in sizes.items() if layer(p) == "core")
    desk = sum(n for p, n in sizes.items() if p.startswith("core/desk/"))
    live = sum(n for p, n in sizes.items() if p.startswith("core/live/"))
    hub = sorted({layer(p) for p in scan.hub})
    recent = history(sizes, head)
    lines = sum(scan.protected.values())
    return {
        "M1": dict(exceptions=scan.ledgers[EXCEPTIONS], exception_rows=scan.rows[EXCEPTIONS],
                   policy=scan.rows[POLICY]),
        "M2": {k: len(v) for k, v in scan.headers.items()},
        "M3": dict(over_1500=sum(n > HOT_LINES for n in sizes.values()),
                   max_lines=max(sizes.values(), default=0),
                   largest=max(sizes, key=sizes.get, default=None)),
        "M4": scan.flags, "M5": scan.guards, "M6": totals(6), "M7": totals(3),
        "M8": dict(headers=len(scan.protected), lines=lines, unversioned_ops=len(scan.ops),
                   monthly_growth=monthly_growth(head, lines)),
        "M9": scan.ledgers[DUAL],
        "M10": dict(layers=len(hub), names=hub, files=len(scan.hub)),
        "M11": dict(live=live, live_ratio=round(live / core, 4) if core else None,
                    desk=desk, ratio=round(desk / core, 4) if core else None, core=core),
        "M12": sum(totals(7).values()), "history": recent,
        "onboarding_friction": onboarding_friction(head, friction_days, recent["shallow"]),
    }


def compare(old, new, *, dual_error=None):
    errors = [f"R1 {DUAL} {dual_error}"] if dual_error else []
    growth = RED["R1"]["ledger_growth"]
    contracts = YELLOW["contracts"]
    fan_in = YELLOW["fan_in"]
    for path, count in new.ledgers.items():
        if count > old.ledgers[path] + growth:
            errors.append(f"R1 {path} {old.ledgers[path]} -> {count}")
        elif new.rows[path] > old.rows[path] + growth:
            errors.append(f"R1 {path} rows {old.rows[path]} -> {new.rows[path]}")
    for kind, names in new.headers.items():
        added = sorted(set(names) - set(old.headers[kind]))
        if kind == "missing":
            if len(added) > contracts["new_missing"]:
                print("WARNING missing", added)
        elif len(added) > RED["R2"]["new_stale_or_wrong"]:
            errors.append(f"R2 {kind} {added}")
    limit = {3: RED["R3"]["new_cross_layer"], 4: RED["R4"]["new_hardware"],
             6: RED["R6"]["new_wire"], 7: RED["R7"]["new_busy_wait"]}
    for (rule, path, kind, detail), n in sorted((new.hits - old.hits).items()):
        if n <= limit[rule]:
            continue
        errors.append(f"R{rule} {path} {kind} {detail} +{n}")
    if new.flags > old.flags + RED["R5"]["live_bool_growth"]:
        errors.append(f"R5 live_state_t bool {old.flags} -> {new.flags}")
    production = new.production()
    for path, size in new.sizes.items():
        before = old.sizes.get(path, 0)
        if path in production and before > HOT_LINES and size > before + RED["R8"]["max_growth"]:
            errors.append(f"R8 {path} {before} -> {size}")
        if path not in old.sizes and size > YELLOW["size"]["new_file_lines"]:
            print(f"WARNING new-file {path} {size}")
    for key, value in new.functions.items():
        if value > old.functions.get(key, 0):
            print("WARNING function", *key, value)
    for path, size in new.protected.items():
        if size > old.protected.get(path, 0) + contracts["header_growth"]:
            print("WARNING protected", path, size)
    if len(new.ops - old.ops) > contracts["new_unversioned_ops"]:
        for item in sorted(new.ops - old.ops):
            print("WARNING ops", *item)
    layers = {layer(p) for p in new.hub} - {layer(p) for p in old.hub}
    if len(new.hub) > len(old.hub) + fan_in["file_growth"] or len(layers) > fan_in["new_layers"]:
        print("WARNING fan-in live_assembly.h", len(old.hub), "->", len(new.hub),
              sorted(new.hub ^ old.hub))
    for error in errors:
        print("ERROR", error)
    print(f"{len(errors)} regression(s)")
    return int(bool(errors))


def issue_numbers(value):
    if isinstance(value, list):
        for item in value:
            yield from issue_numbers(item)
    elif isinstance(value, dict):
        number = value.get("issue", value.get("owner_issue"))
        if type(number) is int and number > 0:
            yield number
        for item in value.values():
            yield from issue_numbers(item)


def layout_issues(files):
    for index, raw in enumerate(files.get(LAYOUT, "").splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        match = re.fullmatch(r"([^#\s]+)\s+#([1-9][0-9]*)", line)
        if not match:
            raise ValueError(f"{LAYOUT} line {index}: expected path #<issue>")
        yield index, match[1], int(match[2])


def issue_states(files):
    numbers = {n for path in (POLICY, PRODUCT_LEDGER, EXCEPTIONS, DUAL)
               for n in issue_numbers(json.loads(files.get(path, "[]")))}
    numbers.update(number for _, _, number in layout_issues(files))
    states = {}
    for number in sorted(numbers):
        try:
            state = subprocess.check_output(
                ["gh", "api", "repos/{owner}/{repo}/issues/" + str(number), "--jq",
                 'if .pull_request then "pull_request" else .state end'],
                text=True, timeout=10, stderr=subprocess.DEVNULL).strip()
        except (OSError, subprocess.SubprocessError):
            state = "unknown"
        states[number] = state if state in ("closed", "open", "pull_request") else "unknown"
    return states


def check_orphan_issues(files):
    states = issue_states(files)
    for path in (POLICY, PRODUCT_LEDGER, EXCEPTIONS, DUAL):
        field = "owner_issue" if path == DUAL else "issue"
        for index, row in enumerate(json.loads(files.get(path, "[]")), 1):
            number = row.get(field)
            if type(number) is not int or number <= 0:
                raise ValueError(f"{path} entry {index}: invalid {field}")
            if states[number] != "open":
                label = row.get("id") or row.get("path") or index
                print(f"{path} entry {index} ({label}): #{number} {states[number]}")
    for index, path, number in layout_issues(files):
        if states[number] != "open":
            print(f"{LAYOUT} line {index} ({path}): #{number} {states[number]}")
    if any(state in ("closed", "pull_request") for state in states.values()):
        return 1
    if "unknown" in states.values():
        print("Issue lookup failed. Check GitHub access or rate limits and retry.")
        return 2
    if LAYOUT in files:
        print(f"Checked {LAYOUT}")
    print(f"Verified {len(states)} open issues")
    return 0


def markdown_friction(audit):
    print(f"### 接入摩擦（近 {audit['window_days']} 天，仅供观察）\n")
    print("| 类型 | 文件预算 | 接入数 | 超预算数 |\n|---|---:|---:|---:|")
    groups = {"same_chip_boards": "同芯片新板", "new_chips": "新芯片"}
    for key, label in groups.items():
        group = audit[key]
        print(f"| {label} | {audit['budgets'][key]} | {group['count']} | {group['over_budget']} |")
    print("\n新板统计提交内全部文件，改动板目录外文件也算超预算。新芯片只统计改动的已有非本芯片文件。\n")
    for key in groups:
        for entry in audit[key]["entries"]:
            outside = f"（板目录外 {entry['outside_board']}）" if entry.get("outside_board") else ""
            status = "超预算" if entry["over_budget"] else "预算内"
            print(f"- `{entry['commit'][:12]}` `{entry['path']}` · {entry['files']} 文件{outside} · {status}")
    print()


def markdown(report):
    print("| 指标 | 名称 | 值 |\n|---|---|---|")
    for i, label in enumerate(LABELS, 1):
        value = report[f"M{i}"]
        if i == 8:
            value = {k: v for k, v in value.items() if k != "monthly_growth"}
        print(f"| M{i} | {label} | {json.dumps(value, ensure_ascii=False)} |")
    growth = report["M8"]["monthly_growth"]
    print("\n### 近 30 天受保护头总行数净增\n")
    if growth["baseline"] is None:
        print("缺少 30 天前的基线，暂不判断增速。")
    else:
        rate = growth["growth_percent"]
        label = "WARNING M8" if growth["warning"] else "M8"
        percent = f"{rate:+.2f}%" if rate is not None else "基线为零，增速不可算"
        print(f"{label} · 基线 `{growth['baseline'][:12]}` 共 {growth['baseline_lines']} 行，"
              f"净增 {growth['delta_lines']:+d} 行（{percent}）。"
              f"增速超过 {growth['threshold_percent']}% 或从零新增时预警。")
    print("\n### Git history\n")
    if report["history"]["shallow"]:
        print("浅克隆，仅统计本地可见的非合并提交。\n")
    for key in ("7d", "30d"):
        window = report["history"][key]
        ratio = window["fix_refactor"]
        print(f"#### {key} · fix / refactor = {window['fix']} / {window['refactor']}"
              f" ({ratio if ratio is not None else 'N/A'})\n")
        print("| 热点文件 | 改写倍数（增删行数 / 当前行数） |\n|---|---:|")
        for path, factor in window["rewrite"].items():
            print(f"| {path} | {factor} |")
        print()

    markdown_friction(report["onboarding_friction"])
    if "issues" in report:
        print("### 台账关联 Issue\n")
        for number, state in report["issues"].items():
            if state == "closed":
                print(f"- 🔴 #{number} 已关闭，台账仍有引用，请核查清理条件。")
            elif state == "pull_request":
                print(f"- 🔴 #{number} 为拉取请求，请转挂至开放的 Issue。")
            elif state == "unknown":
                print(f"- 🟡 #{number} 查询失败，状态待核实。")
            else:
                print(f"- #{number} 仍开放。")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--format", choices=("json", "md", "json,md"), default="json")
    parser.add_argument("--friction-days", type=int, default=30,
                        help="Onboarding history window in days (default 30)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--diff", metavar="REF")
    parser.add_argument("--check-orphan-issues", action="store_true",
                        help="Require open GitHub issues (online, exit 2 on lookup failure)")
    mode.add_argument("--weekly-dir", type=Path, help="Write metrics.json and metrics.md with issue status")
    args = parser.parse_args()
    if args.friction_days < 1:
        parser.error("--friction-days must be positive")
    files = worktree()
    if args.check_orphan_issues:
        status = check_orphan_issues(files)
        if status or not args.diff:
            return status
    if args.diff:
        old = baseline(merge_base(args.diff))
        # Policy changes can affect weak symbols even in untouched files.
        unchanged = set()
        if old.get(POLICY) == files.get(POLICY):
            unchanged = {p for p in files if files[p] == old.get(p)}
        dual_error = None
        try:
            check_dual_diff(old, files, unchanged)
        except ValueError as exc:
            # Invalid rows cannot be counted. Report R1 alongside independent rules.
            dual_error = exc
            old.pop(DUAL, None)
            files.pop(DUAL, None)
        return compare(scan(old, unchanged=unchanged), scan(files, unchanged=unchanged),
                       dual_error=dual_error)
    dual_tracks(files)
    head = git("rev-parse", "--revs-only", "HEAD").decode().strip()
    report = summarize(scan(files), head, args.friction_days)
    if args.weekly_dir:
        report["issues"] = issue_states(files)
        report["commit"] = head
        args.weekly_dir.mkdir(parents=True, exist_ok=True)
        (args.weekly_dir / "metrics.json").write_text(
            json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        with (args.weekly_dir / "metrics.md").open("w", encoding="utf-8") as out, redirect_stdout(out):
            print(f"## 架构健康周报 · {report['commit'][:12]}\n")
            markdown(report)
        return 0
    if "json" in args.format:
        print(json.dumps(report, ensure_ascii=False, indent=2))
    if args.format == "json,md":
        print()
    if "md" in args.format:
        markdown(report)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        sys.exit(f"arch_metrics: {exc}")
