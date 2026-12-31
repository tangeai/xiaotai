# ESP32 and BK7258 serial commands

[中文](SERIAL_COMMANDS.md) · [English](SERIAL_COMMANDS.en.md)

Check the board and installed version in the [board guides](../boards/README.en.md). This page covers 3.0 shared builds with a console. Legacy commands are marked for 2.x.

## Connect and enter commands

Close the flasher and connect a data cable to the board’s console port. Use 115200 baud, eight data bits, no parity and one stop bit (8N1). After startup, send one line at a time with Enter. Query help before checking the version.

| 3.0 console | Discover commands | Check image |
|---|---|---|
| ESP32 application | `AT+HELP` | `AT+VERSION` |
| BK7258 communication processor (CP) | `ap_cmd xt AT+HELP` | `ap_cmd xt AT+VERSION` |
| BK7258 alias | `ap_cmd xiaotai AT+HELP` | `ap_cmd xiaotai AT+VERSION` |

On BK, `ap_cmd` sends a line to the application processor (AP). The `xt` or `xiaotai` bridge passes it to XiaoTai. Bare `help` lists CP commands. Prefix each 3.0 application command below with `ap_cmd xt ` at the BK CP console.

Look for `+HELP:` entries followed by `OK`. Check `board` and `version` in the version reply. Only use subcommands listed by the running firmware. Early startup, console restrictions and build options can shorten the list. There is no need to wait for the old `starter>` prompt.

**Legacy 2.x**. Use `help` and `version` on ESP firmware with the old console. Older BK builds with direct forwarding use `ap_cmd help` and `ap_cmd version`. The 3.0 bridge requires the extra word.

## Status and logging

| Question | 3.0 query | What to inspect |
|---|---|---|
| Connected to Wi-Fi? | `AT+NET` | `connected=1` means connected. Check binding separately. |
| Application ready? | `AT+STATE`, `AT+STATUS` | Foreground app, uptime and tasks |
| Enough memory? | `AT+MEM` | Free and minimum memory before and after sessions |
| Current activity? | `AT+BIND`, `AT+AI`, `AT+CALL`, `AT+ROOM`, `AT+VIEW` | Binding, AI, calls, rooms and viewing respectively |
| Log level? | `AT+LOGLEVEL` | Record the original application level |

On either LCKFB or MGKFB BK7258, the full network query is `ap_cmd xt AT+NET`. For a short debug session record the level and use `AT+LOGLEVEL APP 4`. Restore the original level afterwards, e.g. `AT+LOGLEVEL APP 3` if it was 3.

Verbose logging adds overhead. Remove network names, device identifiers, codes and contacts before sharing logs.

## Wi-Fi, binding, and reboot

End calls, room audio and viewing first. Prefer phone setup from the board guide. Serial Wi-Fi setup requires `XIAOTAI_NET_PROVISION_SERIAL` and a listed `AT+NET WIFI` verb. Use `AT+NET WIFI <ssid-hex> <password-hex|->`. Substitute the values and use `-` for open Wi-Fi. Hex is reversible. Keep it private.

`+NET-WIFI: accepted=1` acknowledges submission only. On `provision=rejected`, check network and signal. After `provision=done`, check the connection again. Query `AT+BIND` and follow the device prompts. Keep all six binding digits including leading zeros. WeChat contact authorization is separate.

Use `AT+RESTART` only if listed and interruption is acceptable. If refused, check session state first. Legacy 2.x commands `wifi-clear` and `tirtc-clear` delete local network or binding information. Avoid them during connection checks.

## AI and calls

Actions may capture media or place real calls. Obtain permission from participants and people nearby. Send one command, then query state. `OK` alone cannot establish that a call connected or audio was audible.

- Query `AT+AI`. When idle, use `AT+AI START` and end with `AT+AI STOP`. Voice tests were skipped on the standalone C6 and Xmini C3 for rc.4.
- Query `AT+CALL`. Use `AT+CALL ANSWER` to answer, `AT+CALL REJECT` to decline or `AT+CALL HANGUP` to end an active call. Check the intended call is still current.
- Use `AT+CALL WECHAT AUDIO` only for an agreed test. If a contact is missing, permissions are insufficient or state has changed, check the device contact list first.

<a id="group-intercom-esp32-and-lckfb-bk"></a>

## Group intercom

The build must include rooms. Check `AT+ROOM` and request an assignment refresh with `AT+ROOM REFRESH`. After joining the intended room on the device, use `AT+ROOM TALK` to speak and `AT+ROOM LISTEN` immediately afterwards. `AT+ROOM LEAVE` exits the room.

## Change the service-discovery address

Only for 2.x builds listing these commands. Query with `ep-show`, change with `ep-set <address>` or restore defaults with `ep-reset`. Changes can redirect connections and restart the device. Record the original first and use only authorized endpoints. A 3.0 alias also needs a registered handler.

## Time synchronization server

On 2.x, `ntp-show` reports settings only. When idle and supported, use `ntp-set <server>` or `ntp-reset`. Check the clock after a successful save and restart. If 3.0 help omits these commands, use the board’s network and time settings.

## Platform diagnostics

When UI diagnostics are available, query `AT+UI` and `AT+UI PERF` for pages, refreshes and errors. On supported P4 builds compare cached `AT+COMPANION` and live `AT+COMPANION LIVE` using the [4.3C guide](../boards/waveshare-esp32p4-touch-lcd-43c-v10/AT.md). `AT+HAL` belongs to a desktop diagnostic example.

## Implementation and validation entry points

Check the [BK bridge](../../port/beken/console.c), [help](../../common/at/src/at_console.c), [aliases](../../common/at/src/at_plain.c), [network](../../net/src/serial.c), [UI](../../app/ui_core/src/ui_commands.c) and [actions](../../app/desk_console/src/live_commands.c).

See [`core/live`](../../core/live/) for sessions and [`core/cloud`](../../core/cloud/) for assembly and binding. Registration and host tests cannot establish on-board results. Record version, port, redacted input, return code and final state on the device.

## Serial recovery during startup failures

For no output, check port, baud rate, data cable, other terminals and download mode. If only local commands appear or you see `STARTING` on 3.0, wait for initialization and query help again. `AT+CLI` reports console state. If unavailable, save the first error and avoid reboot loops or erasing partitions.

## ESP and BK7258 OTA

The 3.0 console has no `ota-check` or `ota-status` aliases. Over-the-air (OTA) updates depend on the board and build and default to off. Adding `xt` to an old command does not enable updates.

On 2.x firmware listing them, `ota-status` queries state and `ota-check` may start installation and a reboot. Confirm the device is idle, online, bound and approved for updates. Keep power connected. Check version and build after restart. See [BK7258 OTA](BK7258_SERIAL_COMMANDS.en.md#ota).

## ESP 2.x command index

The [legacy ESP registry](../../platforms/esp-idf/components/starter_console/src/starter_console.c) includes optional commands. Use only entries shown by the running firmware’s `help`. Check arguments before use. Keep secrets out of logs and obtain consent before calling or recording.

Each row groups related names. Do not run it as a sequence or assume these names work on BK7258 or 3.0.

| Task | Legacy ESP names | Before use |
|---|---|---|
| Inspect the device | `help`, `version`, `status`, `task-diag`, `log-level` | Check the version first. Task sampling takes five seconds. Record the log level before changing it. |
| Change networks | `wifi-change`, `wifi-set`, `wifi-clear`, `wificlear` | Open setup with saved settings, set the network or clear it. The last two names both clear settings. |
| Manage binding | `tirtc-set`, `tirtc-clear`, `restart` | Changing local credentials affects the next connection. Restarting interrupts active sessions. |
| Check services and time | `ep-show`, `ep-set`, `ep-reset`, `ntp-show`, `ntp-set`, `ntp-reset` | Read, change or reset the service discovery and time servers. |
| Check updates | `ota-status`, `ota-check` | Check status first. An update check may start installation. |
| Talk and dial | `ai-start`, `ai-stop`, `call-status`, `device-call`, `wechat-call` | Device calls require a name. A WeChat call without a name can dial immediately. |
| Answer and hang up | `call-answer`, `device-answer`, `wechat-answer`, `call-hangup` | Check the caller first. The middle two commands only answer device and WeChat calls respectively. |
| Manage a room | `room-status`, `room-sync`, `room-join`, `room-leave` | Follow help for the room code and optional password. |
| Push to talk | `room-talk-start`, `room-talk-stop` | Stop as soon as you finish speaking. Confirm listening resumes. |
| Inspect media | `video-submit`, `media-diag`, `audio-trace`, `audio-capture` | These can pause video, reset counters or record private audio. Use only in authorized tests. |
| Tune local audio | `audio-control`, `voice-config`, `voice-diag`, `voice-test` | Check settings, recognition threshold and microphone levels. The diagnostic window is 5 to 30 seconds. |
| Optional trials | `face-animation`, `call-wideband` | Animation and wideband call switches apply for this session only. |
| Optional apps | `aquarium-open`, `aquarium-status`, `aquarium-return`, `script-app` | Inspect the aquarium or manage script apps. Check the source before installing anything. |
