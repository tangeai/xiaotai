#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check 3.0 task creation sites against common/threads.json without a target SDK."""
import argparse
import ast
from collections import defaultdict
import json
import operator
from pathlib import Path
import re
import sys

LAYERS = {"app": "1", "core": "2", "common": "common", "net": "4a", "hal": "5",
          "boards": "5", "port": "7", "firmware": "7"}
EXCLUDED = {"tests", "test", "examples", "samples", "vendor", "third_party", "managed_components",
            "build", "generated", "tools", "legacy", "experiments"}
CALL = re.compile(r"\b(xiaotai_task_create|xiaotai_scope_start|xTaskCreate\w*|pthread_create|"
                  r"rtos_create_(?:\w+_)?thread|CreateThread|_beginthreadex|thrd_create|OSTaskCreate\w*)\s*\(")
LEXEME = re.compile(r'''//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*' ''', re.S | re.X)
DEFINE = re.compile(r"^[ \t]*#[ \t]*define\s+(\w+)[ \t]+([^\n]+)", re.M)
IDENT = re.compile(r"\b[A-Za-z_]\w*\b")
ARITHMETIC = {ast.Add: operator.add, ast.Sub: operator.sub, ast.Mult: operator.mul}


def sources(root):
    for directory in LAYERS:
        for path in sorted((root / directory).rglob("*")):
            if path.suffix.lower() not in {".c", ".h", ".inc", ".cpp", ".cc", ".hpp", ".cxx"}:
                continue
            relative = path.relative_to(root)
            if EXCLUDED.intersection(relative.parts) or any(p.startswith(".") for p in relative.parts):
                continue
            if relative.parts[:2] in {("port", "byle"), ("firmware", "byle"), ("app", "lua_ui")}:
                continue
            if directory == "firmware" and (len(relative.parts) < 4 or relative.parts[2] not in {"app", "common"}):
                continue
            yield relative, path.read_text(encoding="utf-8")


def mask(match):
    return re.sub(r"[^\n]", " ", match[0])


def constants(text):
    # Inspect unconfigured C defaults. Ignore CONFIG_ aliases from sdkconfig.
    result = {}
    for key, value in DEFINE.findall(text):
        if not value.strip().startswith("CONFIG_"):
            result[key] = value.strip()
    for body in re.findall(r"\benum\s*\w*\s*\{([^{}]*)\}", text):
        result.update(re.findall(r"\b(\w+)\s*=\s*([^,}]+)", body))
    return result


def expand_constants(expr, symbols, active=()):
    """Expand macros as written. An unparenthesized replacement is not an operand."""
    def expand(match):
        key = match[0]
        if key not in symbols or key in active:
            return key
        return expand_constants(symbols[key], symbols, (*active, key))

    return IDENT.sub(expand, expr)


def fold_integer(expr):
    """Evaluate a complete integer expression or keep it intact, including calls."""
    def compute(node):
        if isinstance(node, ast.Constant) and type(node.value) is int:
            return node.value
        if isinstance(node, ast.BinOp) and type(node.op) in ARITHMETIC:
            return ARITHMETIC[type(node.op)](compute(node.left), compute(node.right))
        raise ValueError("unsupported expression")

    if not re.fullmatch(r"[0-9 ()+*-]+", expr):
        return expr
    try:
        return compute(ast.parse(expr, mode="eval").body)
    except (SyntaxError, ValueError, RecursionError):
        return expr


def normalize(expr, symbols):
    expr = expand_constants(expr, symbols)
    expr = re.sub(r"\((?:u?int\d+_t|size_t)\)", "", expr)
    expr = re.sub(r"\b(0[xX][\da-fA-F]+|\d+)[uUlL]*\b", lambda m: str(int(m[1], 0)), expr)
    expr = " ".join(expr.split())
    # A conditional stack limit can have integer operands on either side
    # of the comparison and in each branch. Never split at arithmetic operators.
    if " ? " in expr:
        parts = re.split(r" ([<>]=?|[?:]) ", expr)
        return " ".join(str(fold_integer(part)) for part in parts)
    return fold_integer(expr)


def local_start(masked, end):
    """Keep enclosing blocks of this call, excluding earlier functions."""
    openings = []
    for token in re.finditer(r"[{}]", masked[:end]):
        if token[0] == "{":
            openings.append(token.end())
        elif openings:
            openings.pop()
    return openings[0] if openings else 0


def arguments(text, masked, start, closing=")"):
    """Split a call or initializer only at top-level commas."""
    args = []
    depth = 0
    start_arg = start
    for token in re.finditer(r"[(),{}\[\]]", masked[start:]):
        end = start + token.start()
        if not depth and token[0] in (",", closing):
            args.append(text[start_arg:end].strip())
            if token[0] == closing:
                return args
            start_arg = end + 1
        elif token[0] in "({[":
            depth += 1
        elif token[0] in ")}]":
            depth -= 1
    raise ValueError("unterminated task call")


def task_config(arg, before):
    if "{" in arg:
        return arg
    var = re.fullmatch(r"&\s*(\w+)", arg)
    if not var:
        raise ValueError(f"cannot resolve task config {arg}")
    definitions = list(re.finditer(r"\bxiaotai_task_config_t\s+" + var[1] + r"\s*=\s*([^;]+);", before))
    if not definitions:
        raise ValueError(f"missing initializer for {arg}")
    last = definitions[-1]
    after = before[last.end():]
    forwarding = last[1].strip() == "*config"
    entry = "config->entry"
    assignment = rf"\b{var[1]}\s*\.\s*(name|entry|stack_bytes|priority)\s*((?:<<|>>|[-+*/%&|^])?=)(?!=)"
    for change in re.finditer(assignment, after):
        if forwarding and change.groups() == ("entry", "="):
            entry = after[change.end():].split(";", 1)[0].strip()
        else:
            raise ValueError(f"task budget reassigned after initialization of {arg}")
    if forwarding:
        return (f"{{.name = config->name, .entry = {entry}, .stack_bytes = config->stack_bytes, "
                ".priority = config->priority}")
    return last[1]


def describe(api, args, before, symbols, defaults):
    def resolved(expr):
        if expr in defaults:
            return f"{expr} (default {normalize(defaults[expr], symbols)})"
        return normalize(expr, symbols)

    def value(expr, prefix=before):
        # Local stack aliases may have a configured value and a constant fallback.
        if re.fullmatch(r"[a-z_]\w*", expr):
            assignments = list(re.finditer(
                rf"\b(?:size_t|uint32_t|uint8_t|unsigned|int)\s+{expr}\s*=\s*([^;]+);", prefix))
            if assignments:
                last = assignments[-1]
                overrides = re.findall(rf"(?<![.>])\b{expr}\s*=(?!=)\s*([^;]+);", prefix[last.end():])
                expr = last[1]
                if overrides:
                    return [resolved(item) for item in [expr, *overrides]]
        return resolved(expr)

    if api in ("xiaotai_task_create", "xiaotai_scope_start"):
        config = task_config(args[1] if api == "xiaotai_scope_start" else args[0], before)
        fields = defaultdict(list)
        for item in arguments(config, LEXEME.sub(mask, config), config.index("{") + 1, "}"):
            match = re.search(r"\.(\w+)\s*=\s*(.+)", item, re.S)
            if match:
                fields[match[1]].append(match[2])

        def field(key):
            matches = fields[key]
            if not matches:
                raise ValueError(f"missing .{key} in {config}")
            values = [" ".join(m.split()) if key in ("entry", "name") else value(m.strip()) for m in matches]
            return values[0] if len(values) == 1 else values

        name = field("name")
        if re.fullmatch(r'"[^"]*"', name):
            name = name[1:-1]
        return name, field("entry"), field("stack_bytes"), field("priority")
    if api.startswith("xTaskCreate"):
        return args[1].strip('"'), args[0], value(args[2]), value(args[4])
    if api.startswith("rtos_create_"):
        return args[2].strip('"'), args[3], value(args[4]), value(args[1])
    if api == "pthread_create":
        stack = "OS default"
        if args[1] != "NULL":
            masked = LEXEME.sub(mask, before)
            target = "".join(args[1].split())
            for call in re.finditer(r"\bpthread_attr_setstacksize\s*\(", masked):
                attr, size = arguments(before, masked, call.end())
                if "".join(attr.split()) == target:
                    stack = value(size, before[:call.start()])
        return args[2], args[2], stack, "OS default"
    raise ValueError(f"unregistered thread API {api}, add a decoder")


def scan(root):
    headers = defaultdict(set)
    defaults = {}
    units = []
    for path, source in sources(root):
        text = LEXEME.sub(lambda m: mask(m) if m[0].startswith("/") else m[0], source)
        # Runtime configuration may be resolved outside the creating function.
        for key, expr in re.findall(
                r"(s_config\.task_(?:stack_bytes|priority)|s_fw->config\.owner_stack_bytes|"
                r"config\.reader_(?:stack_bytes|priority))\s*=(?!=)\s*([^;]+);", text):
            defaults[key.replace("config.reader_", "config->reader_")] = expr
        if path.suffix in {".h", ".hpp"}:
            for key, value in constants(text).items():
                headers[key].add(value)
        if CALL.search(text):
            units.append((path, text))
    shared = {key: next(iter(values)) for key, values in headers.items() if len(values) == 1}
    for path, text in units:
        masked = LEXEME.sub(mask, text)
        symbols = {**shared, **constants(text)}
        layer = {("core", "media"): "4b", ("hal", "drivers"): "6"}.get(path.parts[:2], LAYERS[path.parts[0]])
        for match in CALL.finditer(masked):
            api = match[1]
            line = text.count("\n", 0, match.start()) + 1
            location = f"{path.as_posix()}:{line}"
            try:
                args = arguments(text, masked, match.end())
                if re.match(r"(?:const\s+)?xiaotai_task_(?:config|scope)_t\s*\*", args[0]):
                    continue  # public declaration or port implementation
                before = text[local_start(masked, match.start()):match.start()]
                name, entry, stack, priority = describe(api, args, before, symbols, defaults)
            except (ValueError, IndexError) as exc:
                raise ValueError(f"{location}: {api}: {exc}") from exc
            yield location, dict(source=path.as_posix(), layer=layer, api=api, name=name,
                                 entry=entry, stack_bytes=stack, priority=priority)


def priority_errors(rows):
    # port/os.h: higher runs first. Compare logical tasks, not native OS
    # forwarding calls, GPIO interrupt dispatch, panel DMA or cloud requests.
    ui = []
    media = []
    for row in rows:
        source = row["source"]
        if row["layer"] == "1" or source == "hal/src/live_display.c":
            group = ui
        elif row["layer"] == "4b" or re.fullmatch(r"port/[^/]+/pcm(?:_\w+)?\.c", source):
            group = media
        else:
            continue
        priority = row["priority"]
        label = f"{source} ({row['name']})"
        if type(priority) is not int:
            yield f"{label}: unresolved priority {priority!r}"
        else:
            group.append((priority, label))
    if ui and media:
        highest, task = max(ui)
        lowest, pipeline = min(media)
        if highest >= lowest:
            yield f"priority inversion: UI/input {task} {highest} >= media {pipeline} {lowest}"


def check(root):
    rows = json.loads((root / "common/threads.json").read_text(encoding="utf-8"))["threads"]
    if not isinstance(rows, list):
        raise ValueError("threads must be an array")
    expected = {}
    seen = set()
    errors = []

    def key(row):
        return row["source"], row["api"], row["entry"]

    for index, row in enumerate(rows):
        site = key(row)
        if site in expected:
            errors.append(f"duplicate registration {site}")
        if not isinstance(row.get("condition"), str) or not row["condition"].strip():
            errors.append(f"threads[{index}]: missing condition")
        expected[site] = row
    for location, actual in scan(root):
        site = key(actual)
        if site in seen:
            errors.append(f"{location}: duplicate call {site}")
        seen.add(site)
        if site not in expected:
            errors.append(f"{location}: unregistered {actual}")
            continue
        for field, value in actual.items():
            registered = expected[site].get(field)
            if type(registered) is not type(value) or value != registered:
                errors.append(f"{location}: {actual['name']} {field}: registered {registered!r}, source {value!r}")
    errors.extend(priority_errors(rows))
    errors.extend(f"stale registration {site}" for site in sorted(expected.keys() - seen))
    if errors:
        raise ValueError("\n".join(errors))
    print(f"Verified {len(seen)} thread creation sites")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    try:
        check(parser.parse_args().root)
    except (ValueError, OSError, KeyError, TypeError) as error:
        sys.exit(f"threads: {error}")
