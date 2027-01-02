# Circle A1 Monitor

![Circle A1 Monitor printing render](docs/images/hero-render.jpg)

Circle A1 Monitor is a small ESP32-C3 companion display for a Bambu Lab A1. It uses a round GC9A01 TFT display, connects directly to the printer over local MQTT (TLS, port 8883), and shows printer state, progress, finish time, temperatures, layers, and filament information.

The device includes a local web configuration portal, WiFi scanning, WPS setup, timezone selection, OTA support, and a factory reset option. Home Assistant is not required.

## Web Installer

No Circle A1 Monitor firmware release has been published yet. The browser installer page is a placeholder until the first build is produced:

[Open Circle A1 Monitor Web Installer](https://okichpoky.github.io/circle-a1-monitor/web-installer/)

See [Web Flasher Setup](docs/web-flasher.md) for the release workflow.

## Gallery

| Printing | Setup |
| --- | --- |
| ![Printing status screen](docs/images/printing-render.jpg) | ![Setup mode screen](docs/images/setup-render.jpg) |

## Hardware

- ESP32-C3 development board
- 1.28 inch round TFT display with GC9A01 driver
- USB data cable for flashing
- 3.3 V logic wiring

## Display Wiring

The default firmware pin mapping is:

![ESP32-C3 to GC9A01 wiring diagram](docs/images/wiring-diagram.svg)

| Display Pin | ESP32-C3 Pin |
| --- | --- |
| VCC | 3V3 |
| GND | GND |
| CS | GPIO 7 |
| DC | GPIO 2 |
| RST | GPIO 3 |
| SCL / SCLK | GPIO 4 |
| SDA / MOSI | GPIO 6 |
| BL / LED | GPIO 5 (PWM via transistor) |

Adjust the pin definitions near the top of `circle_a1_monitor.ino` if your board is wired differently. The display SPI clock is set by `TFT_SPI_FREQ` (default `40000000`); shorter wires may run stably at 60–80 MHz for faster redraws.

### Backlight brightness

`BL` is driven from GPIO 5 with 20 kHz LEDC PWM through an NPN/MOSFET transistor (module pin `BL` must not be fed directly from a GPIO). The backlight is gamma-corrected, so the configured percentage matches perceived brightness; transitions use the LEDC hardware fade (~0.8 s) so they stay smooth regardless of display/MQTT load.

- **Display Brightness** (default 80%) — used while printing, preparing, paused, failed, during the Finish screen, OTA, WPS and the setup portal. Also used for Ready/Offline and service screens (`MQTT Link`, `WiFi Lost`, ...) until the dim timeout expires.
- **Dim Brightness** (default 15%) — applied after the timeout on the Ready/clock screen, Offline and service screens. Printing and setup screens never dim.
- **Dim After** (default 60 s) — timeout after the last state change; `0` disables dimming entirely.
- **Night mode** (default on) — between 22:00 and 07:00 local time (requires NTP time) the Ready/clock screen uses Dim Brightness immediately instead of waiting for the timeout.

All four values are configurable in the web UI. For testing without reflashing, the serial console accepts `bl <0-100>` (temporary override until reboot), `bl auto` (back to automatic mode) and `bl status`. If the backlight is inverted on your board, uncomment `#define TFT_BL_INVERTED` in the sketch.

If your display exposes a `BL` or `LED` pin and you have no transistor wired, connect it to `3V3` for an always-on backlight; the firmware still boots fine with GPIO 5 unconnected.

## Arduino Libraries

Install these libraries in Arduino IDE:

- WiFi
- WebServer
- Preferences
- ArduinoOTA
- ArduinoJson
- SPI
- Adafruit GFX Library
- Adafruit GC9A01A
- LVGL

You also need the ESP32 board support package installed in Arduino IDE.

See [Building](docs/build.md) for the reproducible `arduino-cli` toolchain setup and `tools/build.sh`.

## First Setup

1. Flash the firmware to the ESP32-C3.
2. If no WiFi is configured, the device starts a setup access point:
   - SSID: `A1-MON`
   - Password: `circlea1mon`
   - IP address: `192.168.4.1`
3. Note the web interface credentials shown on the device display: user `admin` and the generated Web password (line `WEB: ...`). The same credentials are printed to the serial console on boot (`Web UI login: admin / ...`).
4. Open `http://192.168.4.1` in a browser and log in with those credentials.
5. Enter WiFi and printer settings: printer IP, serial number, and access code. Password fields are empty by default: leave them blank to keep the stored value, or enter a new value to replace it. Set an OTA password if you want OTA updates enabled.
6. Save and let the device restart. If you changed the Web UI password, log in again with the new one.
7. Reconnect to your normal WiFi network, find the device IP address in your router or network device list, then open the configuration page again. The display shows the printer state once the local MQTT connection is established.

### WPS setup (alternative)

If your router supports WPS Push Button Configuration (2.4 GHz), the WiFi credentials can be obtained without typing them.

**Automatic WPS on first start:** when no WiFi is configured (first boot or after factory reset), the device automatically starts a 2-minute WPS window and shows `WPS Setup` with a countdown (`WPS 120s`, `WPS Setup`, `Press router WPS button`) on the display. There is no input on the display, so nothing needs to be pressed on the device — just press the WPS button on your router within 2 minutes. On success the device saves the SSID and password, shows `WPS Connected` and restarts. If the window expires, the setup access point starts as usual.

**Manual WPS:** from the configuration page (setup portal or main page) click **Connect using WPS (PBC)**, double-press the **BOOT** button on the board, or send `wps` over the serial console (`115200` baud). Then press the WPS button on your router within 2 minutes. On failure or timeout the device restarts back into the setup portal (or reconnects to the previous network).

Note: the setup access point is shut down while WPS is running. Routers with WPS disabled are not supported by this method.

## BOOT Button (ESP32-C3 SuperMini, GPIO9)

The board has two buttons: `RST` (EN pin — hardware reset only, not readable by firmware) and `BOOT` (GPIO9, active-low; holding it while powering up enters the ROM download mode, which is normal for flashing).

| Action | Behaviour |
| --- | --- |
| Short press | Context action: start WPS in the setup portal / first boot; reconnect WiFi when WiFi is lost; reconnect MQTT immediately on printer service screens; otherwise wake the display to full brightness |
| Double press | Manual WPS pairing (2.4 GHz) |
| Long press (3 s) | Restart the device |
| Very long press (8 s) | Factory reset confirmation: the display asks `Factory Reset` / `Press button to confirm`; short press within 10 s confirms, another long press cancels |

## Serial Console

Connect at `115200` baud (`python3 -m serial.tools.miniterm /dev/ttyACM0 115200`). Commands:

| Command | Description |
| --- | --- |
| `help` | List commands |
| `wps` | Start WPS PBC pairing |
| `pass` | Show the Web UI credentials (`admin` / current password) |
| `pass <new password>` | Set a new Web UI password (min 8 characters, saved to NVS, applied immediately) |
| `tz` | Show the current time zone, POSIX string and local time |
| `tz list [filter]` | List matching time zones with indices (e.g. `tz list moscow`) |
| `tz <number>` | Set the time zone by list index (applied immediately, saved to NVS) |
| `tz <name\|IANA\|keyword>` | Set by exact label / IANA name or a unique keyword/city (e.g. `tz Europe/Moscow`, `tz moscow`) |
| `tz posix <string>` | Set a custom POSIX TZ string (`Custom`) |
| `heap` | Show free heap, minimum free heap since boot and largest allocatable block |
| `bl` / `bl status` | Show current backlight state (percent, target, override) |
| `bl <0-100>` | Temporary brightness override until reboot (for testing the backlight) |
| `bl auto` | Return backlight to automatic mode |
| `demo on` | Start demo mode: simulated printer data cycling through all screens (in-memory only, MQTT is disconnected while active) |
| `demo next` | Jump to the next demo screen |
| `demo off` | Stop demo mode and reconnect to the printer |

Demo mode sequence: Ready/clock → Preparing (bed preheat) → Preparing (bed leveling) → Printing 0→45% → Paused → Object detected → Failed (with error code) → Finish (30 s) → Offline → Ready. While active the display shows a `DEMO` suffix and Diagnostics reports the current stage.

## WiFi Recovery

The core's auto-reconnect is disabled; the firmware runs its own watchdog:

- When WiFi is lost, it reconnects with exponential backoff (2 s → 30 s) and logs every attempt (`WiFi lost, reconnecting...`, `WiFi retry`). MQTT reconnects as soon as the network returns.
- If WiFi stays down for 5 minutes, the setup portal (`A1-MON`) is reopened so the device can be reached and reconfigured; the portal stays active while station retries continue.
- As soon as the station reconnects, the portal AP is shut down automatically and normal operation (NTP, OTA, printer MQTT) starts without a reboot.
- The BOOT button short press forces an immediate reconnect attempt when WiFi is lost.

## Time Zone

The time zone list is generated from a single table in the firmware and covers all common offsets, with separate entries where DST rules differ (e.g. Egypt DST, South Africa no DST, Mexico no DST, Azores DST, Queensland no DST, Darwin no DST). Search matches country, city, region and POSIX string. Choosing `Custom` allows editing the POSIX TZ string manually.

## Printer Connection

The firmware connects directly to the printer's local MQTT broker:

- TCP port `8883` with TLS (the printer uses a self-signed certificate; verification is disabled in the firmware).
- MQTT user `bblp`, password: the printer access code.
- Topics: subscribe to `device/<serial>/report`, send a `pushall` request to `device/<serial>/request` after connecting.

The printer stays in cloud mode, so Bambu Handy keeps working; the display is just one more read-only MQTT client. LAN Only Mode is not required. The device must be able to reach the printer IP on TCP 8883 (routing/firewall between network segments must allow it).

Where to get the values:

- **Printer IP**: from your router or the printer network settings.
- **Serial number**: on the printer display (`Settings → Device`) or label.
- **Access code**: on the printer display (`Settings → Network → LAN Only Mode` shows the code; do not enable LAN-only mode) or from the Bambu cloud account (the `bind` API returns `dev_access_code`).

Displayed data: gcode state, stage (`stg_cur`), progress, remaining time → finish time, layers, nozzle/bed temperatures, filament type from the active AMS tray or external spool, and print error code. Filament weight is not available over local MQTT.

## Firmware Releases

This repository contains an ESP Web Tools installer scaffold in `web-installer/`. Release binaries are added to `web-installer/firmware/` together with `web-installer/manifest.json` when a firmware release is built. Build the merged image with `tools/build.sh` (see [Building](docs/build.md)).

Updating an existing device: use `tools/flash.sh` (application-only flash at `0x10000`, keeps WiFi/Web/printer/OTA settings) or OTA. Flashing the full merged image at `0x0` erases the NVS partition, so all settings are lost and the device shows the automatic WPS window on the next boot.

See [Web Flasher Setup](docs/web-flasher.md) for the release workflow.

## Security Notes

- The web configuration page requires HTTP Basic authentication: user `admin` and a Web UI password. The password is generated on first boot, shown on the device display during setup and printed to the serial console; it can be changed in the configuration page.
- All web traffic is plain HTTP. Basic auth credentials, the WiFi password, the printer access code and the OTA password are not encrypted over the network, so use the device only on a trusted LAN and never expose it to the public internet.
- Stored WiFi password, printer access code and OTA password are never sent back to the browser. Leaving a field blank keeps the current value.
- OTA updates are disabled until an OTA password is set; without it the OTA service is not started. Use "Disable OTA updates" to clear the password.
- The printer access code is stored on the device in NVS (plaintext).
- The local MQTT connection uses TLS without certificate verification because the printer certificate is self-signed.
- Use a private, trusted WiFi network.
- Factory reset clears WiFi, printer, OTA, Web UI password, and timezone settings; a new Web UI password is generated on the next boot.

## Credits

This repository is a fork of [Circle Bambu Monitor](https://github.com/MichalKMR7/circle-bambu-monitor) by MichalKMR7. The original copyright and the MIT License terms are preserved; see [LICENSE](LICENSE).

## License

This project is released under the MIT License. See [LICENSE](LICENSE).
