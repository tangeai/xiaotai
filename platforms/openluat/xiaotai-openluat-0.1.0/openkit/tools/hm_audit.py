"""Audit the selected HM reference and the linked Air application, offline."""
import hashlib
import json
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Entry points give a link-time check. Functional assertions live in tests/.
FEATURES = {
    "air_aec": "air_echo_apply air_echo_reset air_echo_close speex_echo_state_init speex_echo_cancellation speex_echo_ctl xt_pcm_read_pair",
    "binding": "tirtc_platform_start demo_binding_task demo_formal_mqtt_connect demo_formal_mqtt_take_unbind",
    "network": "tirtc_network_start tirtc_network_action air_route_sample tirtc_network_note_call_rx",
    "ai_chat": "tirtc_ai_start_service tirtc_ai_interrupt tirtc_ui_publish_ai demo_ai_audio_record_20ms",
    "ai_contact": "ai_call_parse ai_call_reply_json tirtc_contacts_resolve_begin tirtc_calls_dial_contact air_json_id",
    "recorder": "rec_open rec_choose rec_scan rec_checkpoint rec_ogg_valid rec_upload rec_http air_menu_recorder",
    "contacts": "tirtc_contacts_start tirtc_contacts_action tirtc_contacts_lookup tirtc_ui_publish_contacts",
    "wechat": "calls_proto_wx_dial calls_proto_wx_reject demo_tirtc_whip_connect demo_ai_audio_record_wechat_20ms",
    "device_call": "calls_proto_device_dial calls_proto_device_info calls_dev_opus_encode_20ms calls_dev_opus_decode tirtc_dev_call_alaw16_tx",
    "video": "tirtc_video_start xt_camera_start_oriented tirtc_video_receive tirtc_port_present_call_video tirtc_video_set_enabled",
    "web_live": "tirtc_remote_start_service tirtc_remote_action air_home_remote_tap tirtc_video_start_live",
    "group_room": "demo_group_intercom_init tirtc_group_action tirtc_group_suspend tirtc_ui_publish_room",
    "settings": "tirtc_preferences_update tirtc_keys_ai_held air_touch_cancel air_screen_load air_screen_change air_screen_poll",
    "status": "tirtc_resources_publish tirtc_resources_read_layout tirtc_status_publish air_feature_status",
    "ownership": "demo_tirtc_session_claim demo_tirtc_session_release demo_tirtc_recorder_reserve demo_ai_audio_acquire demo_ai_audio_release",
}


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def audit(fw, version, strict=False):
    fw = Path(fw)
    ref = json.loads((ROOT / "hm-reference.json").read_bytes())
    reference = ROOT / "hm"
    found = {p.relative_to(reference).as_posix(): digest(p)
             for p in reference.rglob("*") if p.is_file()}
    changed = sorted(k for k in found.keys() | ref["files"].keys()
                     if found.get(k) != ref["files"].get(k))
    if changed and strict:
        raise ValueError("Changed HM reference files " + str(changed))
    if changed:
        print("HM reference has local changes", changed)
    dist = fw / "dist" / version
    api = json.loads((fw / "dist/base/runtime-api.json").read_bytes())
    image = dist / "xiaotai-app.bin"
    meta = json.loads((dist / "app.json").read_bytes())
    tool_dir = Path(json.loads((fw / "paths.json").read_bytes())["bin"])
    nm = tool_dir / "arm-none-eabi-nm.exe"
    if not nm.exists():
        nm = nm.with_suffix("")
    raw = subprocess.check_output([str(nm), "--defined-only", str(dist / "xiaotai.elf")])
    symbols = {s.split()[-1] for s in raw.decode("utf8","replace").splitlines() if len(s.split()) >= 3}
    missing = {k: sorted(set(v.split()) - symbols) for k, v in FEATURES.items()}
    missing = {k:v for k,v in missing.items() if v}
    if missing:
        raise ValueError("Missing HM application symbols " + str(missing))
    if (meta["sha256"] != digest(image) or meta["version"] != version or
            meta["runtime"] != api["base_package"] or meta["imports_crc"] != hex(api["crc"]) or
            meta["ram_used"] > api["ram_bytes"] or meta["image_bytes"] > api["limit"] or
            meta["image_bytes"] != image.stat().st_size or meta["platform_objects"] or
            meta["lua_vm_symbols"]):
        raise ValueError("Air application ABI or memory contract changed")
    report = dict(version=version, image_sha256=meta["sha256"],
                  source_revision=ref["revision"], reference_files=len(ref["files"]),
                  source_changes=changed, linked={name: syms.split() for name,syms in FEATURES.items()},
                  symbol_check_only=True, flash_margin=api["limit"] - meta["image_bytes"],
                  static_ram_margin=api["ram_bytes"] - meta["ram_used"],
                  platform_objects=meta["platform_objects"], lua_vm_symbols=meta["lua_vm_symbols"],
                  base_sha256=api["base_package"], abi_crc=meta["imports_crc"])
    (dist/"hm-audit.json").write_text(json.dumps(report,indent=2)+"\n",encoding="utf8")
    print("HM reference",len(found),"files, feature groups linked",len(FEATURES),
          "flash/static RAM margins",report["flash_margin"],report["static_ram_margin"])


if __name__ == "__main__":
    import argparse
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("fw",type=Path)
    cli.add_argument("version")
    cli.add_argument("--strict",action="store_true",help="Require the pinned HM reference unchanged")
    args=cli.parse_args()
    audit(args.fw,args.version,args.strict)
