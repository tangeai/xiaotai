"""Drive the offline desktop board through its public command pipe only."""
import os
from pathlib import Path
from queue import Queue
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Thread


def exercise(executable, profile):
    env = dict(os.environ, SDL_VIDEO_DRIVER="dummy", SDL_AUDIO_DRIVER="dummy",
               SDL_CAMERA_DRIVER="dummy", XIAOTAI_DESKTOP_TEST_PROFILE=str(profile))
    proc = subprocess.Popen([executable], cwd=profile, stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env)
    lines = Queue()

    def read():
        for line in proc.stdout:
            lines.put(line.decode("utf-8", errors="replace").strip())

    Thread(target=read, daemon=True).start()

    def send(command, *responses):
        proc.stdin.write((command + "\n").encode())
        proc.stdin.flush()
        for expected in responses:
            line = lines.get(timeout=10)
            assert expected in line, (command.split()[0], expected, line)

    try:
        send("ap_cmd version", "xiaotai-desktop", "TiRTC not loaded")
        app = Path(executable).resolve()
        parent = app.parents[3] if sys.platform == "darwin" else app.parent
        log = parent / "logs" / "xiaotai.log"
        send("log-path", str(log))
        assert log.is_file() and not (profile / "logs").exists()
        before = log.read_text(encoding="utf-8").splitlines()
        assert not any("[DEBUG]" in row for row in before[1 + max(
            i for i, row in enumerate(before) if "starter_product: log=" in row):])
        send("log-level app 9", "0..4")
        send("log-level app 4", "updated")
        send("log-level", "app=4")
        send("voice-config 49", "50..990")
        send("voice-config 990", "updated")
        send("voice-test self-test", "passed")
        send("face-animation off", "off")
        send("face-animation", "off")
        send("audio-control volume-up", "saved")
        send("audio-control mic-off", "saved")
        send("voice-diag 5", "muted")
        send("audio-trace arm", "armed=1", "frames=0")
        send("audio-trace stop", "armed=0", "frames=0")
        send("audio-trace clear", "cleared")
        send("media-diag reset", "packets", "audio=0/0", "video=0/0")
        send("call-wideband on", "negotiate")
        send("aquarium-open", "requested")
        send("aquarium-status", "foreground")
        send("aquarium-return", "requested")
        send("script-app status", "background")
        send("wechat-answer", "no matching offer")
        send("device-answer", "no matching offer")
        send("ntp-set 010.0.0.1", "invalid")
        send("ntp-set time.example.com", "restarting")
        send("ntp-show", "time.example.com", "host clock")
        send("ep-set https://bad.example/?x", "HTTPS")
        send("ep-set https://example.com/pre", "restarting")
        send("ep-show", "https://example.com/pre")
        send("restart", "restarting")
        send("call-wideband", "off")
        send("face-animation", "on")
        send("log-level", "app=3")
        send("ep-reset", "restarting")
        send("ep-show", "default")
        send("ntp-reset", "restarting")
        send("ntp-show", "default", "host clock")
        send("ota-check", "excluded")
        send("wifi-set guest 12345678", "disabled")
        send("wifi-clear", "disabled")
        send("wificlear", "disabled")
        events = log.read_text(encoding="utf-8").splitlines()
        assert any("[DEBUG] starter_product: DEBUG enabled" in row for row in events)
        version = next(row for row in reversed(events) if "starter_product: version=" in row)
        assert "commit=" in version
        if os.getenv("GITHUB_SHA"):
            assert "commit=" + os.environ["GITHUB_SHA"][:12] in version, version
        assert not any("12345678" in row or "bad.example" in row for row in events)
        config = (profile / "preferences.cfg").read_text()
        assert "mic_muted=1" in config and "volume=8" in config and "12345678" not in config
    finally:
        proc.terminate()
        proc.wait(timeout=10)


if __name__ == "__main__":
    with TemporaryDirectory(prefix="xiaotai-console-") as directory:
        exercise(sys.argv[1], Path(directory))
