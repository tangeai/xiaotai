# BK7258 串口命令

请查阅 [ESP32 与 BK7258 共用串口命令手册](SERIAL_COMMANDS.md)。

## OTA

设备绑定并联网后，在 CP 串口运行 `ap_cmd ota-check` 立即检查升级。用 `ap_cmd ota-status` 查看运行版本、构建号、分区和本次开机以来的升级状态。

重启会清空上次结果。设备自动重启后，运行 `ap_cmd version`，核对固件版本和构建号是否与平台下发的升级包一致。
