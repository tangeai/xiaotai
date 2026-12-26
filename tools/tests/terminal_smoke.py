# SPDX-License-Identifier: MIT
"""Run the actual ELF through the offline startup, local socket and clean exit.
Pass the executable and optionally --runner 'qemu-arm -L ... -E LD_LIBRARY_PATH=...'.
No physical peripherals, broker credentials or Internet access are necessary.
"""
import argparse
import errno
import json
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import time


def exercise(binary, runner=()):
    binary = Path(binary).resolve(strict=True)
    # Hardware constructors read a real SoC device tree before main. Loading
    # these on the CLI or in offline mode can crash before option parsing.
    deps = subprocess.check_output(["readelf", "-d", binary], text=True)
    for lib in ("librockit.so", "librkaiq.so", "librga.so", "libxt-peripherals.so"):
        if f"[{lib}]" in deps:
            raise AssertionError(f"{lib} must be loaded only on the hardware path")
    with tempfile.TemporaryDirectory(prefix="xt-smoke-") as scratch:
        root = Path(scratch)
        receipt = binary.parent.parent / "provenance/features.json"
        wake = json.loads(receipt.read_bytes())["wakeword"] if receipt.is_file() else None
        cli = root / "tirtcctl"
        cli.symlink_to(binary)
        state = root / "state"
        run = root / "run"
        socket = run / "control.sock"
        args = [*runner, str(binary), "--state-dir", str(state), "--run-dir", str(run)]
        env = dict(os.environ, TZ="UTC")
        def invoke(options, code=0):
            result = subprocess.run([*runner, str(binary), *options], capture_output=True, text=True,
                                    timeout=120, env=env)
            if result.returncode != code:
                raise AssertionError((options, result.returncode, result.stdout, result.stderr))
            return result

        assert invoke(["--version"]).stdout.strip()
        help_text = invoke(["--help"]).stdout
        for entry in ("--offline", "bind-confirm TICKET", "wakeword high", "room refresh",
                      "recognition cooldown", "reconnect", "cancel"):
            assert entry in help_text, entry
        for invalid in (["--offline"], ["--offline", "--self-test"], ["--log-level", "unknown"],
                        ["--offline", "--state-dir", "relative", "--run-dir", str(run)],
                        ["--run-dir"], ["--unknown", "1"]):
            invoke(invalid, 2)
        for missing in (["--socket"], ["--socket", str(socket)]):
            result = subprocess.run([*runner, str(cli), *missing], env=env,
                                    capture_output=True, timeout=40)
            assert result.returncode == 2, missing
        quiet = invoke(["--log-level", "warn", "--self-test"])
        assert "I (identity)" not in quiet.stderr + quiet.stdout
        assert not socket.exists() and not state.exists()

        def cmd(*request, ok=True):
            result = subprocess.run([*runner, str(cli), "--socket", str(socket), *request],
                                    capture_output=True, text=True, timeout=40, env=env)
            if (result.returncode == 0) != ok:
                raise AssertionError((request, result.returncode, result.stdout, result.stderr))
            return json.loads(result.stdout)

        def start():
            p = subprocess.Popen([*args, "--offline"], env=env)
            until = time.monotonic() + 120
            while p.poll() is None and time.monotonic() < until:
                if socket.exists():
                    try:
                        reply = cmd("status")
                    except (AssertionError, json.JSONDecodeError):
                        time.sleep(0.2)
                        continue
                    if reply.get("ui_phase"):
                        return p, reply
                time.sleep(0.1)
            if p.poll() is None:
                p.terminate()
            raise RuntimeError(f"startup failed, exit {p.wait(timeout=40)}")

        for iteration in range(3):
            daemon, status = start()
            try:
                assert status["process_running"] and not status["online"] and not status["bound"]
                assert "device_key" not in status and "binding_code" not in status
                voice = cmd("wakeword", "status")
                assert voice["accepted"]
                if wake is not None:
                    saved = 2 if wake and iteration == 1 else 0
                    assert voice["wakeword"]["sensitivity"] == saved, voice
                    assert voice["wakeword"]["requested"] == bool(saved), voice
                    assert not voice["wakeword"]["subscribed"], voice
                    assert (voice["wakeword"]["error"] == 0) == wake, voice
                    if iteration < 2:
                        action = "medium" if not iteration else "off"
                        reply = cmd("wakeword", action, ok=wake)
                        assert reply["accepted"] is wake, reply
                        if not wake:
                            assert reply["error_code"] == -errno.ENOTSUP, reply
                            current = cmd("wakeword", "status")["wakeword"]
                            assert current["error"] == -errno.ENOTSUP, current
                            assert current["sensitivity"] == 0, current
                            assert not current["requested"] and not current["subscribed"], current
                    if wake and iteration < 2:
                        target = 2 if not iteration else 0
                        limit = time.monotonic() + 3
                        while cmd("wakeword", "status")["wakeword"]["sensitivity"] != target:
                            assert time.monotonic() < limit
                            time.sleep(0.02)
                assert cmd("recognition", "status")["accepted"]
                assert not cmd("ai", ok=False)["accepted"]
                assert not cmd("camera", "off", ok=False)["accepted"]
                if not iteration:
                    other = root / "unrelated"
                    for mode in ("--offline", "--recover-media", "--check-config"):
                        invoke([mode, "--state-dir", str(other), "--run-dir", str(run)], 75)
                    assert not other.exists() and cmd("status")["pid"] == status["pid"]
                    assert cmd("brightness", "79")["accepted"]
                    assert cmd("volume", "37")["accepted"]
                    assert not cmd("volume", "101", ok=False)["accepted"]
                    assert not cmd("wxcall", "0", "video", ok=False)["accepted"]
                else:
                    assert status["brightness"] == 79 and status["volume"] == 37, status
                if iteration == 1:
                    daemon.terminate()
                else:
                    assert cmd("exit")["accepted"]
                assert daemon.wait(timeout=90) == 0
                assert not socket.exists()
            finally:
                if daemon.poll() is None:
                    daemon.terminate()
                    daemon.wait(timeout=40)
        assert not (state / "identity.json").exists()
        assert not any(p.stat().st_mode & 0o077 for p in state.iterdir())
        # Only synthetic credentials in a private offline state directory.
        # An interrupted restore may replace identity.json independently
        # of the preferences. Device id alone does not identify a binding.
        def opt_in(expected):
            until = time.monotonic() + 5
            while True:
                sound = cmd("recognition", "status")["recognition"]
                voice = cmd("wakeword", "status")["wakeword"]
                if (sound["requested_enabled"] == expected and sound["speech_enabled"] == expected
                        and voice["requested"] == bool(wake and expected)):
                    assert not sound["enabled"] and not voice["subscribed"]
                    return
                assert time.monotonic() < until, "stale or missing microphone consent"
                time.sleep(.05)

        identity = state / "identity.json"
        def boot(device, key, expected=False, enable=False):
            if device:
                identity.write_text(json.dumps({"device_id": device, "device_key": key}))
                identity.chmod(0o600)
            else:
                identity.unlink(missing_ok=True)
            proc, current = start()
            try:
                assert current["bound"] == bool(device) and not current["online"]
                assert current["brightness"] == 79 and current["volume"] == 37
                opt_in(expected)
                if enable:
                    assert cmd("recognition", "on")["accepted"]
                    assert cmd("recognition", "speech", "on")["accepted"]
                    if wake:
                        assert cmd("wakeword", "medium")["accepted"]
                    opt_in(True)
                assert cmd("exit")["accepted"]
                assert proc.wait(timeout=90) == 0
                assert not socket.exists()
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    proc.wait(timeout=40)

        boot("example-a", "local-test-a", enable=True)
        prefs = state / ("kv-" + b"terminal".hex())
        saved = prefs.read_bytes()
        assert saved and b"example-a" not in saved and b"local-test-a" not in saved
        assert not (prefs.stat().st_mode & 0o077)
        boot("example-a", "local-test-a", expected=True)
        # Each negative case starts from the same authorized snapshot.
        for device, key in (("example-a", "local-test-b"), ("example-b", "local-test-a"), (None, None)):
            prefs.write_bytes(saved)
            boot(device, key)
        print("ELF: same binding restored, replaced key, replaced id and lost identity rejected")
        print("ELF: invalid options, exclusive startup, CLI, wake capability, persisted settings, SIGTERM and three cycles passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--runner", default="")
    options = parser.parse_args()
    exercise(options.binary, shlex.split(options.runner))
