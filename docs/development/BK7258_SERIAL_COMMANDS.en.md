# BK7258 Serial Commands

See the [shared ESP32 and BK7258 command reference](SERIAL_COMMANDS.en.md).

## OTA

On a bound and connected device, run `ap_cmd ota-check` on the CP serial console to check for an update immediately. Run `ap_cmd ota-status` to see the running version, build number, partition, and OTA status for the current boot.

A reboot clears the previous result. After the automatic reboot, run `ap_cmd version` and verify that the firmware version and build number match the update offered by the platform.
