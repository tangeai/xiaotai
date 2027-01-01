# SPDX-License-Identifier: MIT
"""Product policy schema and normalization, independent of physical board selection."""
from copy import deepcopy
import re
from pathlib import Path
from urllib.parse import urlsplit

from . import wake_words
from .board_registry import USER_KEYS

ARBITRATION_POLICIES = {"phone", "doorbell", "care", "custom"}
# Order is the ABI of xiaotai_arb_domain_t, not the product's precedence order.
DOMAINS = ("alarm", "emergency", "call", "live_view", "room", "ai_talk")
INTENTS = {"call_contact", "call_answer", "call_reject", "call_hangup", "room_join", "room_leave",
           "room_create", "room_ptt", "provisioning", "factory_reset", "volume", "ai_talk"}
TIMINGS = dict(debounce_ms=20, long_ms=700, double_window_ms=320, room_ptt_ms=250, reprovision_ms=3000)
DEFAULTS = {
    "call_policy": dict(answer_mode="manual", auto_answer_delay_s=0, camera_permit="manual_confirm",
                        video_mismatch="reject", busy_policy="busy_reject", resume_room_after_call=False,
                        ring_timeout_s=30),
    "arbitration": dict(policy="phone", priorities=[]),
    "interaction": dict(key_timings=TIMINGS, key_bindings={},
                        rescue_key=dict(enabled=True, hold_ms=10000, combo_enabled=True),
                        voice=dict(force_wake_headless=True, allowed_intents=[], forbidden_intents=[],
                                   custom_skills_passthrough=False)),
    "binding": dict(require_local_confirm=False, headless_min_volume_pct=35),
    "ota": dict(headless_policy="cloud_confirmed"),
    "branding": dict(display_name=None, ap_ssid_prefix=None, bind_base_url=None, discovery_url=None,
                     portal=dict(title=None, subtitle=None, footer=None),
                     network_defaults=dict(timezone_offset_min=0, dns_servers=[], ntp_servers=[])),
}


def _text(value):
    return isinstance(value, str) and not re.search(r"[\x00-\x1f\x7f\ud800-\udfff]", value)


def valid_ap_guide_prompt(name):
    if name == "":
        return True
    if not isinstance(name, str) or not re.fullmatch(r"[A-Za-z0-9_-]+\.wav", name):
        return False
    path = Path(__file__).resolve().parents[2] / "product/assets/audio/prompts" / name
    return not path.is_symlink() and path.is_file()


def _web_url(value, schemes):
    if not _text(value) or re.search(r"[\s\\]", value):
        return False
    try:
        url = urlsplit(value)
        return url.scheme in schemes and bool(url.hostname) and url.username is None and url.port != 0
    except ValueError:
        return False


def _discovery_url(value):
    if value is None:
        return True
    if not isinstance(value, str) or not 1 <= len(value) <= 255 or not value.isascii():
        return False
    # Check raw delimiters before urlsplit loses empty queries, fragments and ports.
    if not value.startswith(("http://", "https://")) or re.search(r'[?#"<>^`{|}]', value):
        return False
    authority, _, path = value.split("://", 1)[1].partition("/")
    # Match endpoint_url.c host characters, including the optional IPv6 zone.
    host = r"(?:[A-Za-z0-9.-]+|\[[0-9A-Fa-f:.]+(?:%[A-Za-z0-9%._~-]+)?\])"
    if not re.fullmatch(host + r"(?::[0-9]+)?", authority) or re.search(r"%(?![0-9a-fA-F]{2})", path):
        return False
    return _web_url(value, ("http", "https"))


def _names(value, choices):
    return (isinstance(value, list) and all(isinstance(v, str) and v in choices for v in value)
            and len(value) == len(set(value)))


def _servers(value):
    return isinstance(value, list) and all(_text(s) and re.fullmatch(r"[\w.:-]+", s) for s in value)


def _bindings(value):
    if not isinstance(value, dict):
        return False
    for name, action in value.items():
        parts = name.split(".")
        if (len(parts) != 3 or not re.fullmatch("[a-z][a-z0-9_]*", parts[0])
                or parts[1] not in USER_KEYS or parts[2] not in ("short", "double", "long", "hold")):
            return False
        if action is not None and (not isinstance(action, str) or not re.fullmatch(
                r"(?:custom:)?[a-z][a-z0-9_]*(?:[.-][a-z0-9_]+)*", action)):
            return False
    return True


def _integer(low, high):
    return lambda n: type(n) is int and low <= n <= high


def _boolean(value):
    return type(value) is bool


# Scalars are either enumerations or predicates. All objects are closed.
SCHEMA = {
    "call_policy": {
        "answer_mode": ("manual", "whitelist_auto", "always_auto"),
        "auto_answer_delay_s": _integer(0, 30),
        "camera_permit": ("manual_confirm", "whitelist_auto", "auto"),
        "video_mismatch": ("reject", "fallback_audio"),
        "busy_policy": ("busy_reject", "preempt_by_priority"),
        "resume_room_after_call": _boolean, "ring_timeout_s": _integer(5, 180),
    },
    "arbitration": {"policy": tuple(sorted(ARBITRATION_POLICIES)), "priorities": lambda v: _names(v, DOMAINS)},
    "interaction": {
        "profile": ("headless-key", "display-key", "touch-full"),
        "display_content": ("full", "status", "eyes", "custom", "none"),
        "layout": ("large", "compact", "none", "auto"),
        "key_timings": {name: _integer(0, 0xffffffff) for name in TIMINGS},
        "key_bindings": _bindings,
        "rescue_key": {"enabled": _boolean, "hold_ms": _integer(5000, 30000), "combo_enabled": _boolean},
        "voice": {"local": {"wake_words": lambda v: isinstance(v, list)},
                  "enabled": _boolean, "force_wake_headless": _boolean,
                  "allowed_intents": lambda v: _names(v, INTENTS),
                  "forbidden_intents": lambda v: _names(v, INTENTS), "custom_skills_passthrough": _boolean},
    },
    "binding": {"require_local_confirm": _boolean, "headless_min_volume_pct": _integer(0, 100)},
    "ota": {"headless_policy": ("cloud_confirmed", "auto_idle", "manual_only")},
    "branding": {
        "display_name": lambda s: _text(s) and 1 <= len(s.encode("utf-8")) <= 32,
        "ap_ssid_prefix": lambda s: _text(s) and s.isascii() and 1 <= len(s) <= 16,
        "bind_base_url": lambda s: _web_url(s, ("https",)),
        "discovery_url": _discovery_url,
        "portal": {"title": _text, "subtitle": _text, "footer": _text},
        "network_defaults": {"timezone_offset_min": _integer(-720, 840), "dns_servers": _servers,
                             "ntp_servers": _servers},
    },
}


def _validate(value, rule, path):
    if isinstance(rule, dict) and isinstance(value, dict):
        for name, item in value.items():
            yield from _validate(item, rule.get(name), f"{path}.{name}")
    elif rule is None:
        yield f"P1 不认识的字段 {path}"
    elif isinstance(rule, dict) or not (rule(value) if callable(rule) else value in rule):
        yield f"P1 {path} 的类型或取值不合法：{value!r}"


def validate(data):
    errors = [error for name, rule in SCHEMA.items() if name in data
              for error in _validate(data[name], rule, name)]
    if errors:
        return errors
    arb = data.get("arbitration", {})
    if arb.get("policy") == "custom" and not arb.get("priorities"):
        errors.append("P7 custom 需要非空 arbitration.priorities")
    voice = data["interaction"].get("voice", {})
    local = voice.get("local", {})
    if "wake_words" in local:
        try:
            wake_words.normalize(local["wake_words"])
        except ValueError as exc:
            errors.append(f"P1 interaction.voice.local.wake_words {exc}")
    if set(voice.get("allowed_intents", [])) & set(voice.get("forbidden_intents", [])):
        errors.append("P1 interaction.voice.allowed_intents 和 forbidden_intents 不能重复")
    return errors


def _merge(defaults, supplied):
    for name, value in supplied.items():
        if isinstance(value, dict):
            _merge(defaults.setdefault(name, {}), value)
        else:
            defaults[name] = deepcopy(value)


def normalize(data):
    """Fill defaults without changing a manifest or sharing tables between products."""
    policy = deepcopy(DEFAULTS)
    if data.get("schema_version", 2) == 2:
        legacy = data.get("arbitration", {})
        policy["arbitration"]["policy"] = legacy.get("policy", "phone")
        if "ring_timeout_s" in legacy:
            policy["call_policy"]["ring_timeout_s"] = legacy["ring_timeout_s"]
    else:
        _merge(policy, {k: data[k] for k in SCHEMA if k in data})
        local = policy["interaction"]["voice"].get("local", {})
        if "wake_words" in local:
            local["wake_words"] = wake_words.normalize(local["wake_words"])
    return policy
