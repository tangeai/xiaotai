"""Recreate the BR28 UDP diagnostic archive locally, using only the pinned SDK."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

SOURCE = "apps/bylesdk/net_app/net/lwip_2_1_3/lwip_2_1_3_byle.a"
VENDOR_SHA = "2b6dbfba7801d8aab8bf9c1fbfcbf1a3d79a061488a19e32405878b1fb9b3ed7"
MEMBERS = ("api_msg.c.o", "api_lib.c.o", "netbuf.c.o")
CHECKSUMS = Path(__file__).resolve().parents[2] / "platforms/byle/third_party/diagnostics/SHA256SUMS"


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def instrument_function(text, name, edit):
    match = re.search(r"^define [^\n]*@" + name + r"\([^\n]*\{\n.*?^}", text, re.M | re.S)
    if not match:
        raise ValueError(f"missing lwIP function {name}")
    header, body = edit(match[0]).split("\n", 1)
    for attr in (" nocapture", " readonly", " readnone"):
        header = header.replace(attr, "")
    return text[:match.start()] + header + "\n" + body + text[match.end():]


def observe_post(body):
    sites = list(re.finditer(
        r"^  (?:%[\w.]+ = )?(?:tail )?call [^\n]*@sys_mbox_trypost\([^\n]*\n", body, re.M))
    if len(sites) != 1:
        raise ValueError("expected one UDP mailbox post")
    site = sites[0]
    return (body[:site.start()] + "  call void @br28_rx_offer(i8* %0, i8* %42)\n"
            + site[0].replace("tail call", "call")
            + "  %service.rc = sext i8 %62 to i32\n"
              "  call void @br28_rx_post(i8* %0, i8* %42, i32 %service.rc)\n"
            + body[site.end():])


def observe_receive(body):
    for value in ("34", "48"):
        pattern = rf"^  %{value} = call i32 @sys_arch_mbox_fetch\([^\n]*\n"
        hook = (f"  %service.conn{value} = bitcast %struct.netconn* %0 to i8*\n"
                f"  call void @br28_rx_dq(i8* %service.conn{value}, i8** %4, i32 %{value})\n")
        body, count = re.subn(pattern, lambda m: m[0] + hook, body, flags=re.M)
        if count != 1:
            raise ValueError(f"missing mailbox fetch %{value}")
    return body


def on_entry(hook):
    def edit(body):
        header, rest = body.split("\n", 1)
        return header + "\n" + hook + rest
    return edit


def locations(match):
    body = match[0]
    if "br28_rx_" not in body:
        return body
    loc = re.search(r"!dbg (!\d+)", body.split("\n", 1)[1])[1]
    return "\n".join(line + ", !dbg " + loc
                     if ("%service." in line or "call void @br28_rx_" in line)
                     and "!dbg" not in line else line for line in body.splitlines())


def transform(name, text):
    # Register numbers are specific to VENDOR_SHA and the pi32v2 toolchain.
    if name == "api_msg.c.o":
        text = instrument_function(text, "recv_udp", observe_post)
        text = instrument_function(text, "netconn_free", on_entry(
            "  %service.conn = bitcast %struct.netconn* %0 to i8*\n"
            "  call void @br28_rx_conn_free(i8* %service.conn)\n"))
        text += ("\ndeclare void @br28_rx_offer(i8*,i8*)\ndeclare void @br28_rx_post(i8*,i8*,i32)\n"
                 "declare void @br28_rx_conn_free(i8*)\n")
    elif name == "api_lib.c.o":
        text = instrument_function(text, "netconn_recv_data", observe_receive)
        text += "\ndeclare void @br28_rx_dq(i8*,i8**,i32)\n"
    elif name == "netbuf.c.o":
        text = instrument_function(text, "netbuf_delete", on_entry(
            "  %service.nb = bitcast %struct.netbuf* %0 to i8*\n"
            "  call void @br28_rx_release(i8* %service.nb)\n"))
        text += "\ndeclare void @br28_rx_release(i8*)\n"
    else:
        raise ValueError(name)
    return re.sub(r"^define [^\n]*\{\n.*?^}", locations, text, flags=re.M | re.S)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--tool-dir", type=Path, required=True)
    parser.add_argument("--build", type=Path, required=True)
    args = parser.parse_args()
    src = args.sdk / SOURCE
    if sha(src) != VENDOR_SHA:
        raise SystemExit("wrong vendor lwIP archive")
    ar = args.tool_dir / ("llvm-ar.exe" if os.name == "nt" else "lto-ar")
    clang = [str(args.tool_dir / ("clang.exe" if os.name == "nt" else "clang")),
             "-target", "pi32v2", "-mcpu=r3", "-x", "ir"]
    expected, name = CHECKSUMS.read_text(encoding="ascii").split()
    if name != "lwip_service138.a":
        raise SystemExit("bad lwIP checksum entry")
    args.build.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.build) as temp:
        dest = Path(temp) / name
        shutil.copyfile(src, dest)
        for member in MEMBERS:
            obj = Path(temp) / member
            obj.write_bytes(subprocess.check_output([ar, "p", src, member]))
            ir = subprocess.check_output([*clang, "-S", "-emit-llvm", obj, "-o", "-"])
            after = obj.with_suffix(".ll")
            after.write_bytes(transform(member, ir.decode().replace("\r\n", "\n")).encode())
            subprocess.run([*clang, after, "-c", "-emit-llvm", "-o", obj], check=True)
            subprocess.run([ar, "r", dest, obj], check=True)
        actual = sha(dest)
        if actual != expected:
            raise SystemExit(f"unexpected derived lwIP SHA-256 {actual}")
        os.replace(dest, args.build / name)
        print(f"{name} verified {actual}")


if __name__ == "__main__":
    main()
