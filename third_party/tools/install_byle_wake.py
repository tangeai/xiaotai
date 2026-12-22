"""Install the authorized ACE86S wake section into a private SDK build copy."""
import argparse
import hashlib
import re
import struct
import zipfile
from pathlib import Path


SECTION = Path(__file__).resolve().parents[2] / "platforms/byle/kws/xiaotai-wake/wake_section.bin"
SECTION_SHA = "302241fad2279392292ae542b808eb030d608e6fcced6af355c7e9b25a0d87e1"
MODEL = "3193ed342dc8e26818e5e552e6f03cecca3d37abff63933e1051ad154e3f0071"
MAPPING = "e79993aacc27cc211cee93f0267c0c8622716310585bcb01aa7059c12d6c937b"
MERGED = "079c82d4252851b29085e48ca56903a93e9ea47f6dc0cdccfc19527689bcc6f2"
KIT = "0f722ea6420b5a3930da81b4f7a0d42dc99f3f1481599365a91cb1702a1e2fcf"
ORIGINAL = "80f85099f6e11e5cb1cd4c0116dbbe06e28fab6ea1328f073dac6d39387b3753"
OLD, NEW = "小艺小艺".encode(), "小钛小钛".encode()


def require(value, why):
    if not value:
        raise ValueError(why)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def splice(original, section):
    require(len(section) == 504 and len(original) > 504, "unexpected wake size")
    require(section[:8] == original[:8] == struct.pack("<II", 2, 492), "layout")
    require(struct.unpack_from("<I", original, 8)[0] == len(original)-504, "grammar2 length")
    for buf in (original, section):
        require(buf[12:].startswith(b"UNISOUND_KWS_GRAMMAR") and
                b"v3.2" in buf[12:128] and b"v5.0.0_cmn_864" in buf[12:160], "engine")
    return original[:12] + section[12:] + original[504:]


def define(data, name):
    found = re.findall(rb"(?m)^#define\s+" + name + rb"\s+(\S+)", data)
    require(len(found) == 1, "missing or ambiguous SDK field")
    return found[0]


def verify_kit(package, section):
    require(digest(package.read_bytes()) == KIT, "unexpected kit")
    with zipfile.ZipFile(package) as z:
        kit = {Path(f).name: z.read(f) for f in z.namelist()}
    checks = kit["checksums.txt"].decode().splitlines()
    require(len(checks) == 7, "incomplete checksums")
    for line in checks:
        expected, name = line.split()
        require(digest(kit[name.lstrip("*")]) == expected, "invalid payload")
    require(section == kit["wake_section.bin"] == kit["keyword.bin"][:504], "section mismatch")


def install(sdk, package=None):
    section = SECTION.read_bytes()
    require(digest(section) == SECTION_SHA, "unexpected XiaoTai wake section")
    if package is not None:
        verify_kit(package, section)
    k = sdk / "apps/bylesdk/byle_kws_app"
    resources = k / "kwsA_source"
    model = (resources / "kwsmodel.bin").read_bytes()
    require(digest(model) == MODEL and
            model == (k / "kwsAmodel/KwsA_USE_SDK_LIB_cn_SIZE_XL.bin").read_bytes(),
            "wrong acoustic model")
    auth = (sdk / "src/tool_bylesdk_define.h").read_bytes()
    require(define(auth, b"Byle_Authorization_file") == b"Byle_Authorization_keyI",
            "unexpected Byle authorization type")
    config = sdk / "src/tool_kws_define.h"
    table = config.read_bytes()
    require(define(table, b"Fix_Lib_size") == b"SIZE_XL", "wrong SDK size")
    mapping = resources / "byle_kws_lib.h"
    original = mapping.read_bytes()
    require(define(original, b"kwsversion") == b'"6.1"', "SDK version")
    # Pin the whole known SDK header, including KWS application identity, without
    # copying credentials. Allow CRLF and the exact result of a previous install.
    vendor = original.replace(NEW, OLD).replace(b"2097082204U", b"2846954666U")
    require(digest(vendor.replace(b"\r\n", b"\n")) == MAPPING, "unexpected SDK KWS header")
    mapped = vendor.replace(OLD, NEW).replace(b"2846954666U", b"2097082204U")
    for header in (mapping, k / mapping.name):
        require(header.read_bytes() in (vendor, mapped), "inconsistent SDK KWS headers")
    grammar = resources / "keyword.bin"
    before = grammar.read_bytes()
    require(digest(before) in (ORIGINAL, MERGED), "unexpected original grammar")
    after = splice(before, section)
    require(digest(after) == MERGED, "unexpected merged grammar")
    require(define(original, b"kws_keyword_size") == str(len(after)).encode(), "SDK size mapping")
    updated = table.replace(OLD, NEW)
    require(mapped.count(NEW) == 4 and updated.count(NEW) == 1 and
            b'2097082204U,eCMD_wakeup_uni, "' + NEW + b'"' in mapped and
            b'kws_wakeup_table {{"' + NEW + b'"' in updated, "unexpected header layout")
    # SDK pre_build skips keyword.h when it already exists. Refresh cached bytes
    # without touching the other grammar, vendor attributes or tone layout.
    cached = resources/"keyword.h"
    changes = {grammar: after, mapping: mapped, k/"byle_kws_lib.h": mapped, config: updated}
    if cached.exists():
        raw = cached.read_bytes()
        pattern = rb"0x[0-9a-fA-F]{2}"
        data = bytes(int(i,16) for i in re.findall(pattern, raw))
        require(data in (before, after), "stale SDK keyword cache")
        it = iter(after)
        changes[cached] = re.sub(pattern, lambda _: b"0x%02x" % next(it), raw)
    for path, data in changes.items():
        if not path.exists() or path.read_bytes() != data:
            path.write_bytes(data)
    print("KWS 6.1 / v3.2 XL, wake=2097082204, grammar SHA256", digest(after))


def verify_image(sdk, image):
    grammar = (sdk / "apps/bylesdk/byle_kws_app/kwsA_source/keyword.bin").read_bytes()
    require(digest(grammar) == MERGED and grammar in image.read_bytes(),
            "XiaoTai wake grammar missing from linked image. Use a clean patched SDK copy.")
    print("Verified linked KWS grammar", MERGED)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sdk-copy", required=True, type=Path)
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--verify-image", type=Path)
    mode.add_argument("--package", type=Path, help="optional verification of the original private kit")
    ap.add_argument("--same-byle-keyI-confirmed", action="store_true")
    args = ap.parse_args()
    if args.package and not args.same_byle_keyI_confirmed:
        ap.error("--package requires --same-byle-keyI-confirmed")
    if args.verify_image:
        verify_image(args.sdk_copy, args.verify_image)
    else:
        install(args.sdk_copy, args.package)
