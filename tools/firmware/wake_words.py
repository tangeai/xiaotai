# SPDX-License-Identifier: MIT
"""Offline pronunciation checks shared by v3 products and the Linux CLI."""
from functools import lru_cache
from pathlib import Path
import re

# Match the private media limits and Uni448 decoder, including the single head per word.
MAX_WORDS = 8
MAX_CHARS = 63
MAX_TOKENS = 16


@lru_cache(maxsize=1)
def _vocabulary():
    # Read the pinned tables only for explicit pronunciations. Do not maintain a
    # second copy or accept the upstream parser's permissive case/tone fallback.
    source = Path(__file__).resolve().parents[2] / "core/media/sense/third_party/xiaozhi-wake/src/xz_wake_vocab.c"
    text = source.read_text(encoding="utf-8")

    def table(name, count):
        match = re.search(rf'\b{name}\[\w+\]\s*=\s*\{{([^}}]+)\}};', text)
        tokens = set(re.findall(r'"([A-Za-z]+)"', match[1])) if match else set()
        if len(tokens) != count:
            raise ValueError(f"Uni448 词表 {name} 与发音校验不匹配")
        return tokens

    return table("kZhSyllables", 405), table("kEnPhones", 39)


def normalize(words):
    if not isinstance(words, list) or len(words) > MAX_WORDS:
        raise ValueError(f"必须是最多 {MAX_WORDS} 条的字符串数组")
    result = []
    seen = set()
    for word in words:
        if not isinstance(word, str) or not re.fullmatch(r"[a-zA-Z012 ]+", word):
            raise ValueError("只接受无声调拼音或大写 ARPAbet 发音")
        tokens = word.split()
        phrase = " ".join(tokens)
        if not 2 <= len(tokens) <= MAX_TOKENS or len(phrase) > MAX_CHARS:
            raise ValueError(f"每条需要 2..{MAX_TOKENS} 个音节或音素，最多 {MAX_CHARS} 个字符")
        zh, en = _vocabulary()
        if phrase.islower():
            # The parser maps these two alternate spellings to the same ids.
            key = tuple({"lue": "lve", "nue": "nve"}.get(t, t) for t in tokens)
            valid = all(t in zh for t in key)
        else:
            key = tuple(t[:-1] if t[-1] in "012" else t for t in tokens)
            valid = all(t in en for t in key)
        if not valid:
            raise ValueError(f"发音不在同一组拼音或 ARPAbet 词表中：{phrase!r}")
        if key in seen:
            raise ValueError(f"发音重复：{phrase!r}")
        seen.add(key)
        result.append(phrase)
    return result
