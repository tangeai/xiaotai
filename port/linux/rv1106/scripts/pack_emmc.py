#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build a local Pico Ultra W eMMC kit from pristine SDK output, without mounting or flashing."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import ssl
import stat
import subprocess
import sys
import tarfile
import tempfile

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
CFG = "project/cfg/BoardConfig_IPC/BoardConfig-EMMC-Buildroot-RV1106_Luckfox_Pico_Ultra-IPC.mk"
PARTS = {"env": 32, "idblock": 512, "uboot": 256, "boot": 32768,
         "oem": 524288, "userdata": 262144, "rootfs": 6291456}  # KiB
LAYOUT = b"32K(env),512K@32K(idblock),256K(uboot),32M(boot),512M(oem),256M(userdata),6G(rootfs)"
INIT = "/etc/init.d/S95luckfox-tirtc"
HOOK = "/usr/share/udhcpc/default.script.d/50-luckfox-network"
LUNCH = "/usr/bin/RkLunch.sh"
INI = "/usr/share/rkipc-mis5001-500w.ini"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def check_layout(env, userdata):
    require(re.findall(rb"blkdevparts=mmcblk0:([^\0]+)", env) == [LAYOUT],
            "expected the Ultra IPC eMMC partition table")
    require(not set(userdata) - {"/lost+found"}, "only empty factory userdata is allowed")


def check_boot(path):
    def get(file, node, key, kind="s"):
        return subprocess.check_output(["fdtget", "-t", kind, file, node, key]).strip()

    fit = path.read_bytes()
    start = int(get(path, "/images/fdt", "data-position", "u"))
    size = int(get(path, "/images/fdt", "data-size", "u"))
    dt = fit[start:start + size]
    digest = bytes(int(n, 16) for n in get(path, "/images/fdt/hash", "value", "bx").split())
    require(size and len(dt) == size and hashlib.sha256(dt).digest() == digest, "bad boot DTB")
    file = path.parent.parent / "panel.dtb"
    file.write_bytes(dt)
    bus = "/i2c@ff460000"
    touch = bus + "/touchscreen"
    camera = "/i2c@ff470000/mis5001@31"
    timing = "/panel/display-timings/timing0"
    for node in (bus, touch, "/panel", camera):
        status = subprocess.check_output(["fdtget", "-d", "okay", file, node, "status"])
        require(status.strip() == b"okay", "disabled hardware: " + node)
    require(get(file, "/", "model") in (b"Luckfox Pico Ultra", b"Luckfox Pico Ultra W")
            and get(file, touch, "compatible") == b"goodix,gt911"
            and get(file, touch, "reg", "x") == b"14"
            and get(file, camera, "compatible") == b"imagedesign,mis5001"
            and all(get(file, timing, key, "u") == b"720" for key in ("hactive", "vactive")),
            "expected the 720 x 720 Ultra W with GT911 at 0x14 and MIS5001")


def debug(image, commands, write=False):
    # debugfs can exit successfully after failed commands. Reject every diagnostic
    # except its version banner. Only inode numbers and validated names reach it.
    args = ["debugfs"] + (["-w"] if write else [])
    if isinstance(commands, str):
        args.extend(["-R", commands])
        data = None
    else:
        args.extend(["-f", "-"])
        data = ("\n".join(commands) + "\n").encode()
    result = subprocess.run([*args, image], input=data, capture_output=True, check=True,
                            cwd=image.parent.parent, env={**os.environ, "LC_ALL": "C"})
    errors = [s for s in result.stderr.splitlines() if not s.startswith(b"debugfs ")]
    require(not errors, f"{image.name}: {errors[:2]}")
    return result.stdout


def catalog(image):
    names, todo = {}, {2: ""}
    while todo:
        children = {}
        for line in debug(image, [f"ls -p <{ino}>" for ino in todo]).decode().splitlines():
            if line.startswith("debugfs:"):
                folder = todo[int(line.split("<")[1][:-1])]
            elif line:
                _, ino, mode, uid, gid, name, *_ = line.split("/")
                if name in (".", "..") or not int(ino):
                    continue
                path = folder + "/" + name
                names[path] = (int(ino), int(mode, 8), int(uid), int(gid))
                if stat.S_ISDIR(int(mode, 8)):
                    children[int(ino)] = path
        todo = children
    return names


def metadata(image, archive=None):
    # Some SDK builds emit the host UID. Use the matching Buildroot metadata,
    # preserving vendor replacements. Never grant set-id to a changed payload.
    files = catalog(image)
    entries = {} if archive is None else {"/" + x.name.removeprefix("./"): x for x in archive}
    edits = []
    for path, (ino, mode, uid, gid) in files.items():
        entry = entries.get(path)
        owner, group, desired = 0, 0, mode
        if entry:
            owner, group = entry.uid, entry.gid
            if stat.S_ISREG(mode) and entry.isreg() and entry.mode & 0o6000:
                require(debug(image, f"cat <{ino}>") == archive.extractfile(entry).read(),
                        "changed privileged file: " + path)
                desired = stat.S_IFREG | entry.mode
            if path == "/tmp":
                desired = stat.S_IFDIR | entry.mode
        if path in ("/etc/shadow", "/etc/gshadow", "/etc/samba/smbpasswd", "/etc/wpa_supplicant.conf"):
            require(stat.S_ISREG(mode), "unexpected account or network file")
            desired = stat.S_IFREG | 0o600
        for key, old, new in (("uid", uid, owner), ("gid", gid, group), ("mode", mode, desired)):
            if old != new:
                edits.append(f"sif <{ino}> {key} {new}")
    if edits:
        debug(image, edits, True)
    return files


def dhcp(data):
    lines = data.splitlines()
    keys = [i for i, line in enumerate(lines) if line.split()[:1] == [b"denyinterfaces"]]
    require(len(keys) <= 1, "ambiguous dhcpcd exclusions")
    if not keys:
        return data.rstrip(b"\n") + b"\ndenyinterfaces wlan0 usb0\n"
    i = keys[0]
    body, marker, comment = lines[i].partition(b"#")
    tokens = body.split()
    lines[i] = b" ".join(tokens + [x for x in (b"wlan0", b"usb0") if x not in tokens])
    if marker:
        lines[i] += b" #" + comment
    return b"\n".join(lines) + b"\n"


def system_clock(data):
    data, count = re.subn(rb"(?m)^(\[network\.ntp\]\s*\nenable\s*=\s*)[01]$", rb"\g<1>0", data)
    require(count == 1, "unknown RKIPC NTP settings")
    return data


def quiet_boot(data):
    command = (b"rk_mpi_ao_test -i /oem/usr/share/speaker_test.wav --sound_card_name=hw:0,0 "
               b"--device_ch=2 --device_rate=8000 --input_rate=8000 --input_ch=2 --set_volume 50")
    require(data.count(command) == 1, "unknown factory sound command")
    return data.replace(command, b": # xiaotai-disabled: " + command)


def install_files(image, files, commands=()):
    """Copy regular payloads from memory. Never follow links on the host."""
    before = catalog(image)
    edits = list(commands)
    for n, (name, (content, mode)) in enumerate(files.items()):
        require(re.fullmatch(r"/[a-zA-Z0-9_+./-]+", name)
                and ".." not in Path(name).parts, "invalid package path")
        if name in before:
            require(stat.S_ISREG(before[name][1]), "expected regular file: " + name)
            edits.append(f"rm {name}")
        src = image.parent.parent / f"payload{n}"
        src.write_bytes(content)
        edits.extend([f"write {src.name} {name}", f"sif {name} mode {stat.S_IFREG | mode}",
                      f"sif {name} uid 0", f"sif {name} gid 0"])
    debug(image, edits, True)
    after = catalog(image)
    for name, (content, mode) in files.items():
        require(after[name][1:] == (stat.S_IFREG | mode, 0, 0)
                and debug(image, "cat " + name) == content, "readback failed: " + name)


def validate_system_ca(data):
    """Only inspect the system trust store, never import a build host's roots."""
    if not data or len(data) > 2_000_000:
        raise ValueError("Invalid system CA size")
    # SSL parsers accept unrelated text, including a private key after a
    # certificate. Only allow complete certificate blocks and whitespace.
    certificates = re.compile(rb"-----BEGIN CERTIFICATE-----\r?\n"
                              rb"[A-Za-z0-9+/=\n\r]+-----END CERTIFICATE-----")
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    pos = 0
    for block in certificates.finditer(data):
        if data[pos:block.start()].strip():
            raise ValueError("Unexpected data in CA bundle")
        try:
            ctx.load_verify_locations(cadata=block.group().decode("ascii"))
        except ssl.SSLError as err:
            raise ValueError("Invalid system CA certificate") from err
        pos = block.end()
    count = ctx.cert_store_stats()
    if data[pos:].strip() or not count["x509_ca"] or count["x509_ca"] != count["x509"]:
        raise ValueError("Expected only CA certificates")


def check_system_ca(image):
    files = catalog(image)
    for name in ("/etc/ssl", "/etc/ssl/certs", "/etc/ssl/certs/ca-certificates.crt"):
        require(name in files, f"Provision {name} in the base system before packing")
        ino, mode, uid, _ = files[name]
        correct_type = stat.S_ISREG if name.endswith(".crt") else stat.S_ISDIR
        require(correct_type(mode) and not uid and not (mode & 0o022),
                f"Unsafe system trust path: {name}")
    validate_system_ca(debug(image, f"cat <{ino}>"))


def stage_system(folder, br_tar, app):
    root, oem = folder / "rootfs.img", folder / "oem.img"
    with tarfile.open(br_tar, "r:") as archive:
        files = metadata(root, archive)
    require(INIT not in files and HOOK not in files, "use a fresh SDK build")
    require(not any(p.startswith(("/etc/ssh/ssh_host_", "/root/.ssh/", "/userdata/"))
                    for p in files), "use a clean factory rootfs")
    # Keep the vendor tools for maintenance without launching network logins.
    edits = []
    for service in ("S50telnet", "S50sshd", "S91smb"):
        path = "/etc/init.d/" + service
        if path in files:
            edits.extend([f"ln {path} /etc/init.d/disabled-{service}", f"unlink {path}"])
    check_system_ca(root)
    install_files(root, {
        INIT: (app["scripts/S95luckfox-tirtc"][0], 0o755),
        HOOK: (app["config/udhcpc/50-luckfox-network"][0], 0o755),
        "/etc/dhcpcd.conf": (dhcp(debug(root, "cat /etc/dhcpcd.conf")), 0o644),
        "/etc/TZ": (b"CST-8\n", 0o644),
        "/etc/wpa_supplicant.conf": (b"ctrl_interface=/var/run/wpa_supplicant\nap_scan=1\nupdate_config=1\n", 0o600),
    }, edits)
    vendor = metadata(oem)
    require("/usr/share/iqfiles/mis5001_CMK-OT2115-PC1_30IRC-F16.json" in vendor
            and "/usr/ko/mis5001.ko" in vendor and "/usr/ko/aic8800_fdrv.ko" in vendor,
            "missing MIS5001 or Ultra W modules")
    settings = system_clock(debug(oem, "cat " + INI))
    settings, count = re.subn(rb"(?m)^enable_rtsp = [01]$", b"enable_rtsp = 0", settings)
    require(count == 1, "unknown factory preview setting")
    install_files(oem, {
        INI: (settings, 0o644),
        LUNCH: (quiet_boot(debug(oem, "cat " + LUNCH)), 0o755),
    })


def stage_app(image, label, app):
    base = "/luckfox-tirtc"
    dest = f"{base}/releases/{label}"
    # Preserve the SDK's ext4 features. The init script grows the filesystem to
    # the original 256 MiB partition on boot.
    with image.open("r+b") as stream:
        stream.truncate(64 * 1024 * 1024)
    subprocess.run(["resize2fs", image], check=True)
    files = {f"{dest}/{name}": spec for name, spec in app.items()}
    dirs = {str(parent) for name in files for parent in Path(name).parents if str(parent) != "/"}
    cmds = []
    for d in sorted(dirs):
        require(re.fullmatch(r"/[a-zA-Z0-9_+./-]+", d) and ".." not in Path(d).parts, "bad directory")
        cmds.extend([f"mkdir {d}", f"sif {d} mode 040755", f"sif {d} uid 0", f"sif {d} gid 0"])
    cmds += [f"symlink {base}/current releases/{label}", f"symlink {dest}/bin/tirtcctl luckfox-tirtc"]
    install_files(image, files, cmds)
    for name, target in ((base + "/current", "releases/" + label), (dest + "/bin/tirtcctl", "luckfox-tirtc")):
        require(f'"{target}"'.encode() in debug(image, "stat " + name), "bad link: " + name)


def wrap(tool, work):
    # The SDK wrapper writes transient files in the image folder, never the SDK.
    subprocess.run([tool / "mk-update_pack.sh", "-id", "rv1106", "-i", "image"],
                   cwd=work, stdin=subprocess.DEVNULL, check=True)
    image = work / "image"
    check = work / "check"
    check.mkdir()
    subprocess.run([tool / "rkImageMaker", "-unpack", "image/update.img", "check"],
                   cwd=work, check=True)
    subprocess.run([tool / "afptool", "-unpack", "check/firmware.img", "check"],
                   cwd=work, check=True)
    for part in PARTS:
        name = part + ".img"
        require(sha(check / "Image" / name) == sha(image / name), "bad partition: " + name)
    for name in ("boot.bin", "download.bin"):
        require(sha(check / name) == sha(image / "download.bin"), "bad loader")


def build(sdk, package, output):
    require(not os.path.lexists(output), "output already exists, choose a new directory")
    require((sdk / ".BoardConfig.mk").read_bytes() == (sdk / CFG).read_bytes(),
            "select the Ultra eMMC IPC Buildroot configuration")
    br = sdk / "sysdrv/source/buildroot/buildroot-2023.02.6/output"
    tool = sdk / "tools/linux/Linux_Pack_Firmware"
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        work = Path(tmp)
        image = work / "image"
        image.mkdir()
        archive = work / "application.tar"
        shutil.copyfile(package, archive)
        info = json.loads(subprocess.check_output(
            [sys.executable, HERE.parent / "tools/verify_package.py", archive]))
        label = info["release"]
        require(len(label) <= 50, "choose a shorter package label for ext4 fast links")
        with tarfile.open(archive) as bundle:
            app = {item.name[len(label)+1:]: (bundle.extractfile(item).read(), item.mode)
                   for item in bundle if item.isfile()}
        for name in ["download.bin", *(key + ".img" for key in PARTS)]:
            shutil.copyfile(sdk / "output/image" / name, image / name)
        check_layout((image / "env.img").read_bytes(), catalog(image / "userdata.img"))
        check_boot(image / "boot.img")
        stage_system(image, br / "images/rootfs.tar", app)
        stage_app(image / "userdata.img", label, app)
        for part, capacity in PARTS.items():
            path = image / (part + ".img")
            require(0 < path.stat().st_size <= capacity * 1024, "bad partition size: " + part)
            if part in ("rootfs", "userdata", "oem"):
                subprocess.run(["e2fsck", "-fn", path], check=True)
        wrap(tool, work)
        kit = work / "kit"
        kit.mkdir()
        (image / "update.img").rename(kit / "update.img")
        for guide in ("flash.md", "flash.en.md"):
            shutil.copyfile(REPO / "boards/luckfox/pico-ultra-w" / guide, kit / guide)
        info.update(board="luckfox-pico-ultra-w", status="BUILD_VERIFIED_HIL_PENDING",
                    application_sha256=sha(archive), boot_sha256=sha(image / "boot.img"))
        (kit / "build-info.json").write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
        sums = "".join(f"{sha(p)}  {p.name}\n" for p in sorted(kit.iterdir()))
        (kit / "SHA256SUMS.txt").write_text(sums, encoding="ascii")
        kit.rename(output)
        print(sums)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--package", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    try:
        build(args.sdk.resolve(), args.package, args.output.absolute())
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError, tarfile.TarError) as exc:
        parser.error(str(exc))
