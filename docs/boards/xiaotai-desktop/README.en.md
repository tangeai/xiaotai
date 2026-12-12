# XiaoTai Desktop virtual board

[中文](README.md) · [English](README.en.md)

XiaoTai Desktop runs the shared C script host and aquarium checkpoint package on macOS ARM64 and Windows x64. Click the water to feed the fish. Click the top-left corner of the aquarium to change its colors. The app saves progress in the current user's application data directory.

The device rows show the detected microphone, speaker, and optional camera separately. Click a row to start or stop its local check. The speaker check plays a short tone. The app uses the operating system's default input and output devices and probes the first enumerated camera.

Press R after plugging or unplugging a camera to scan again. Refresh stops any open camera check, which you can restart by clicking Camera. The camera row shows Open once it receives the first frame.

On macOS ARM64, install Xcode Command Line Tools and run `brew install cmake ninja sdl3`.

```sh
python3 tools/build.py --board xiaotai-desktop --host macos-arm64
open firmware/desktop/xiaotai-desktop/build/macos-arm64-debug/xiaotai-desktop.app
```

On Windows x64, open the MSYS2 UCRT64 terminal and install the build dependencies.

```sh
pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,sdl3,python}
python tools/build.py --board xiaotai-desktop --host windows-x64
./firmware/desktop/xiaotai-desktop/build/windows-x64-debug/xiaotai-desktop.exe
```

The native app uses C, Lua, and SDL. Python runs the build dispatcher.

Run `ctest --test-dir firmware/desktop/xiaotai-desktop/build/<host>-debug --output-on-failure` to check pointer input, recovery from frame timeouts, and preservation of saved progress after a failed write and a process restart.

Pass `--inspect-devices` to print the real device inventory, `--startup-test` to present one frame in the native window, or `--probe-input` to open the default microphone and print the number of PCM bytes received within five seconds.

Build with `--release`, then run `cpack --config firmware/desktop/xiaotai-desktop/build/<host>-release/CPackConfig.cmake -B output/validation/desktop-0.1.0-candidate/xiaotai-desktop` for the local desktop ZIP with the bundled SDL runtime and licenses.

### Local Thing Connect validation

Install libcurl, cJSON, OpenSSL, and libmosquitto for the native network build. Set `XIAOTAI_DESKTOP_THING_CONNECT=ON` when running the board build. Obtain the TiRTC-Nano standard v2.6.3 library and its companion for your host through an authorized channel.

Set `APP` to the executable, `ENDPOINT` to the HTTPS discovery endpoint, and `SDK_LIBRARY` to the absolute path of the SDK entry library. Run the read-only preflight first.

```sh
"$APP" --platform-preflight "$ENDPOINT" "$SDK_LIBRARY"
"$APP" --platform "$ENDPOINT" "$SDK_LIBRARY"
```

The second command starts the binding flow and displays the verification code. A paired platform account and device are needed to verify incoming calls. The window enables voice after the media subscriptions complete. Local logs record the first SDK send and first PCM submission.

Use the system sound settings to change the input and output defaults. For permission failures, check macOS Privacy & Security or the Windows privacy setting for desktop microphone access. End-to-end binding, two consecutive calls, Windows hardware permissions, and USB hotplug remain pending.

Binding failures retry in the open window. If Keychain or DPAPI data cannot be read,
the app preserves the record and displays a storage error.

The app resends a pending ACK within the original time limit if it has no broker PUBACK.
After the temporary credentials expire, it requests a formal token using the saved identity.

The desktop can receive calls while it displays “Online. Pairing result unconfirmed.”
Check the binding result in the pairing app. If it failed or timed out, wait for any call
to end and press `B` to request a signed pairing code. Submit that code in the pairing app.

When the pairing app displays success, press `C` to confirm and dismiss the desktop prompt.
