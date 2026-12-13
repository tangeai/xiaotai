"""Run the native entry point across restarts with an isolated profile."""
from contextlib import contextmanager
import ctypes
from ctypes import wintypes
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory


@contextmanager
def protect_existing_save(path: Path):
    if os.name == "nt":
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        open_file = kernel.CreateFileW
        open_file.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                              wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
        open_file.restype = wintypes.HANDLE
        kernel.CloseHandle.argtypes = [wintypes.HANDLE]
        # Share reads. Omit delete sharing so the existing file cannot be replaced.
        handle = open_file(str(path), 0x80000000, 1, None, 3, 0x80, None)
        if handle in (None, ctypes.c_void_p(-1).value):
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            yield
        finally:
            kernel.CloseHandle(handle)
    else:
        permissions = path.parent.stat().st_mode & 0o777
        path.parent.chmod(0o500)
        try:
            yield
        finally:
            path.parent.chmod(permissions)


def exercise(executable: str, profile: Path):
    environment = dict(os.environ, SDL_VIDEO_DRIVER="dummy", XIAOTAI_DESKTOP_TEST_PROFILE=str(profile))

    def run(option: str) -> str:
        result = subprocess.run([executable, option], env=environment, capture_output=True,
                                text=True, errors="replace", timeout=15)
        output = result.stdout + result.stderr
        print(output, end="")
        if result.returncode:
            raise RuntimeError(f"{option} exited with status {result.returncode}")
        return output

    save = profile / "aquarium-save"
    original = b"7 120 2 0\n"
    save.write_bytes(original)
    assert "Aquarium growth=7 palette=2" in run("--startup-test")
    with protect_existing_save(save):
        assert "Save aquarium:" in run("--smoke-test")
    assert save.read_bytes() == original, "A failed replacement altered the old save"
    run("--smoke-test")
    assert "Aquarium growth=8 palette=3" in run("--startup-test")
    save.write_bytes(b"garbled save")
    assert "Aquarium growth=0 palette=0" in run("--startup-test")


if __name__ == "__main__":
    with TemporaryDirectory(prefix="xiaotai-desktop-profile-") as directory:
        exercise(sys.argv[1], Path(directory))
