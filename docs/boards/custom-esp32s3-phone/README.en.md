# Custom ESP32-S3 Phone

[中文](README.md) · [English](README.en.md)

`custom-esp32s3-phone` is an audio-only DIY board based on the contributor's wiring. Build the
default `ssd1306` variant from source after checking the module, power, and connections. There is
no public firmware for this board at this stage.

## Flashing

Verify 16 MB flash, 8 MB octal PSRAM, and the wiring below. Follow the module or carrier
instructions for connecting a download interface. Flash from the activated ESP-IDF environment
and open the UART0 serial monitor. Replace `PORT` with the detected port.

```bash
idf.py -C firmware/esp-idf/esp32s3/phone-xiaotai -p PORT flash monitor
```

## First use

With no saved Wi-Fi credentials, connect a phone or computer to the hotspot shown on the OLED
or in the serial log and enter Wi-Fi credentials in the setup page. Once online, read the six-digit code on the
OLED and sign in at `xiaotai.chat` to bind the device. Check that it appears online.

If the OLED is
unavailable, the shared headless path remains active and uses voice prompts. Use the serial
monitor to check setup, binding status, and boot errors. If setup fails, reconnect to the hotspot
shown in the log or run `wifi-change` to reopen setup.

## Specifications

The wiring comes from the contributor's PR #74 record. The
[Hardware IR](../../../boards/custom/esp32s3-phone/hardware-ir.json) lists sources and evidence
grades. The board revision, module part number, power, grounding, power sequencing, and GPIO48
WS2812 connection need confirmation.

| Device | Expected interface and pins |
|---|---|
| INMP441 | I2S0 RX, BCLK GPIO5, WS GPIO4, microphone data to GPIO6. Firmware reads the left slot. |
| MAX98357A | I2S1 TX, BCLK GPIO15, WS GPIO16, GPIO7 to amplifier DIN |
| SSD1306 | I2C0, SDA GPIO41, SCL GPIO42, 7-bit address `0x3C`, 128×32 |
| BOOT main key | GPIO0, active low |
| Console | UART0, TX GPIO43, RX GPIO44 |

## Audio and video parameters

Capture and playback run at 16 kHz. Capture uses 32-bit standard I2S and a DC blocker, with
interleaved microphone and playback reference for acoustic echo cancellation (AEC). Playback
duplicates mono into two 16-bit slots.

The original digital gain settings are ×1, ×2, ×4, ×8, and
×10, with ×8 as the default. Clipping and wake sensitivity need hardware checks. Playback prefill
is 80 ms and software AEC reference delay is 24 ms. End-to-end performance needs verification.

The OLED displays four lines of ASCII status text and binding codes. A display initialization or
transfer failure falls back to headless operation. Use BOOT, the wake word, and the web interface
to control the device. WeChat and H5 use audio. The configuration omits camera, touch, and color UI.

## Environment and dependencies

Activate ESP-IDF 6.1.1 and make Bash available. The TiRTC library and wake model use shared
repository assets.

## Schematics and hardware references

Physical photos and schematics are pending. Start with the [Hardware IR](../../../boards/custom/esp32s3-phone/hardware-ir.json).

## Development

The native project is under `firmware/esp-idf/esp32s3/phone-xiaotai/` and the
board adapters are under `boards/custom/esp32s3-phone/`.

## Build

```bash
python3 tools/build.py --validate
python3 tools/build.py --board custom-esp32s3-phone --variant ssd1306
bash tools/check.sh
```

## Testing

Confirm the module part number, power and grounding, microphone L/R, amplifier SD/MODE and
GAIN wiring, speaker load, OLED model and I2C pull-ups, and whether GPIO48 has an LED.

With firmware built from the corresponding commit, test Wi-Fi setup and the OLED binding code, then
verify audio startup with the OLED disconnected.

Test BOOT single press, double press, long press, wake and gain settings, H5 and WeChat
bidirectional audio and double-talk echo, and redial after hang-up. Record the commit, firmware
version, app BIN SHA-256, and relevant serial logs.

## Troubleshooting

For boot failures, check flash/PSRAM and power. For a blank OLED, check the address, wiring,
and pull-ups. If capture works but wake sensitivity is poor, check the left-slot strap and clipping.

## Validation status and known limitations

Native Windows build and hardware validation of this branch are pending.
