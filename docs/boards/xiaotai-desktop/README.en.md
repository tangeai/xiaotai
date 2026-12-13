# XiaoTai Desktop virtual board

[中文](README.md) · [English](README.en.md)

The desktop board runs on macOS ARM64 and Windows x64. Its C and LVGL interface with an SDL3 window uses a 320 × 240 canvas. The bottom-right menu opens settings, diagnostics, Play (the shared Lua aquarium) and the debug console.

Tap the top grip to show Back, AI and Contacts. The bar hides after five idle seconds. Click the water to feed the fish. Progress is saved locally.

Press R to rescan cameras. Check audio devices and microphone permission under diagnostics. For binding and network calls, enable Thing Connect and supply the matching TiRTC libraries as described below.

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

Install libcurl, cJSON, OpenSSL, Opus, and libmosquitto for the native network build. On macOS, install Meson and pkgconf and run `bash tools/build_desktop_webrtc.sh` for WebRTC AEC3.

Set `XIAOTAI_DESKTOP_THING_CONNECT=ON` when running the board build. Obtain the TiRTC-Nano standard v2.6.3 library and its companion for your host through an authorized channel.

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

## Audio, console and logs

For the connected Mac build, install Opus, Meson and pkgconf in addition to the
network libraries. Run `bash tools/build_desktop_webrtc.sh` before configuring.
The C adapter uses a static WebRTC AEC3 library with 10 ms audio blocks.

All desktop pages use LVGL with shared ESP touch widgets and layout coordinates. The aquarium uses the S3 sprite pack.
Open Runtime Status → Resources → Platform Settings to edit the endpoint or enable web viewing.

On macOS the first foreground launch requests microphone and camera access in sequence. Use the Audio tab for privacy settings and speaker playback.

CMake fetches LVGL 8.3.11 and checks its hash. For offline builds set `FETCHCONTENT_SOURCE_DIR_XIAOTAI_LVGL` to a local copy of the same release.

Pause freezes the view. Clear leaves log files intact. On ESP, tap the input field, type a supported command such as status, tap OK to hide the keyboard and tap Send. Credentials, exports and resets stay on the USB console.

Open the debug console from the menu or press Tab or F2. Click Help to list commands, Enter to send and Esc to close. Scroll or copy the last 64 status entries, or open the log directory for the full file.

On macOS the
executable also reads one command per line on standard input. Use `help`,
`help call` and `help room` for commands.

Bare `wechat-call` dials the first
WeChat contact in platform order. Follow `room-talk-start` with `room-talk-stop`.
The console masks secrets. Terminal history may retain input. A request still needs confirmation in
the status display.

Windows accepts piped input. Both systems accept the `ap_cmd` prefix.
See [serial commands](../../development/SERIAL_COMMANDS.en.md) for syntax.

- `help status` covers the SDK version, log levels, process CPU and media counters.
- `help call` includes type-specific answers. Enable `call-wideband on` while idle
  to negotiate 16 kHz on stream 12 for device calls. Stream 10 remains the fallback.
- `help audio` covers local level detection, wake text tests, volume and mute.
- `help video` covers BMP snapshots and Mac device video submission.
- `help capture` covers audio traces and packet captures. Get consent before capture.
  Arm audio while idle for one session. Failure or cancellation disarms it.
  Start video capture only during active video on Mac. Stop before dumping.

  A dump goes to the user preference directory. Clearing memory leaves files intact.
  Each packet starts with four little-endian 32-bit fields for milliseconds,
  direction, codec and byte count. Only traces omit the payload.
- `help network` covers temporary Wi-Fi association with confirmation.
  Windows uses the first adapter with open or WPA2 personal networks.
  Clearing disconnects only a network joined by the app. OS profiles are retained.
  Use trusted HTTPS endpoints. NTP only adjusts the board display clock.
- `help system` covers local identity and runtime restart. MCU OTA is disabled.
- `help app` covers the local aquarium. The built-in script supports open
  and status. The USB installation protocol is unavailable.

The console and log file share the same event stream. The default is INFO.
Use `log-level app N` with 0 for off, 1 for ERROR, 2 for WARN, 3 for INFO
and 4 for DEBUG. Each level includes more severe events. Use `status` for
a snapshot. The TiRTC SDK has its own setting.

The app writes events to `logs/xiaotai.log` beside
the application or under the user preference directory if that location is
unwritable. The next launch rotates files of at least 1 MiB. The file excludes
command text, contact details, credentials, captions and audio.

If macOS blocks a Keychain read, the Home action requests access for one
connection. Cancel leaves the stored identity intact. Background retries do
not prompt. Keychain failures log the operation and OSStatus, never the record.

Invalid legacy endpoints keep audio settings but stay offline.
Use `ep-set` in the debug console to set the HTTPS base or `ep-reset` to restore the default.

Restarts retain launch arguments. With `--platform`,
the service URL is read-only and `ep-set` and `ep-reset` are rejected.
Quit and reopen the app if the media SDK fails to stop.

### AI calling

AI can call a uniquely named contact from the loaded directory.
Duplicate names, offline devices and directory refreshes block dialing.
The AI session ends before dialing. Seven mouth columns follow playback samples and stop when muted.

In Play, open the aquarium and use Contacts to call another device by voice, or answer a device voice call while in the aquarium. Once connected, use the top bar to mute or hang up. Compatible aquariums exchange fish appearances. Your own progress survives hangup.

### WeChat video on Mac

In the connected build, select a WeChat contact and choose video.
After granting camera permission, tap again. Home calls the first WeChat contact.
With a camera, the Mac shortcut shows a video label and requests video.
Without a camera it uses voice. Console dialing remains audio only.

Toggle local capture without stopping incoming media. On device calls,
rotate the remote view clockwise in 90 degree steps. Each call starts at zero.

Swipe on Home to switch clocks. Back from contacts restores the game when opened there.
Run `--ui-test` to replay synthetic pages without a camera or call.
Enable the phone camera to test the return path.

Stream 1 carries H.264 (640×480) upstream and H.264 downstream.
Stream 0 retains voice and AEC3. AI, rooms and audio-only device calls do not open the camera.

The local `--video-probe` opens the camera and writes live Annex B data to stdout.
Pipe it directly into a decoder. It does not place a call.
Verify both screens, audio, hangup and camera release on actual calls.

### Mac web viewing and device video

In the connected build, open Network under Settings. Allow web camera and
microphone access for this session. Use the bound account to start live
viewing.

Up to four viewers share one encoder. The first active viewer controls talkback. Shared watch leases are disabled.
Tap the banner to stop. Restart, minimize or disconnect to revoke access.

Web viewing uses H.264 on stream 11 and A-law on streams 10 and 14.
WeChat reports camera_rotation=270. Web and device calls use native camera
orientation.

Select video on an online device contact to call a P4 using
MJPEG on stream 11 and voice on stream 10. Check both ends and hangup.

### Idle display and prompts

Home relaxes after 45 seconds and gets sleepy after three minutes.
Choose 1, 5, 10 or 30 minutes, or never. Only the simulator display sleeps.

The first click wakes it.

Open Runtime status → Resources for platform settings and sound wake.
Scroll with the mouse wheel to read longer entries. Optional local sound wake measures microphone
levels on Home. Muting or quitting stops listening. Changing the prompt
voice previews the device audio without changing the cloud AI voice.
