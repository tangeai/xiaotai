# BK7258 Serial Commands

[中文](BK7258_SERIAL_COMMANDS.md) · [English](BK7258_SERIAL_COMMANDS.en.md)

On LCKFB and MGKFB 3.0 builds with a console, connect to the communication processor (CP) at 115200 8N1. Send `ap_cmd xt AT+HELP` first. Look for `+HELP:` and `OK`. `ap_cmd` routes to the application processor (AP), where `xt` and `xiaotai` are equivalent bridges.

Alternatively send `ap_cmd xiaotai AT+HELP`. If listed, query `ap_cmd xt AT+VERSION` for board and version and `ap_cmd xt AT+NET` for connectivity. If only CP help appears, check both prefixes and the image. See the [serial guide](SERIAL_COMMANDS.en.md).

## OTA

3.0 has no `ota-check` or `ota-status` aliases. Only on 2.x builds listing them, use `ap_cmd ota-status` to query. `ap_cmd ota-check` may install an update and reboot. Confirm approval and check that the device is idle, online and bound first.

A legacy reboot clears the update result. Keep power connected and check the running version and build with the legacy `ap_cmd version` after restart.
