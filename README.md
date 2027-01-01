# Circle A1 Monitor

![Circle A1 Monitor printing render](docs/images/hero-render.jpg)

Circle A1 Monitor is a small ESP32-C3 companion display for Bambu Lab printers exposed through Home Assistant entities. It uses a round GC9A01 TFT display, connects to Home Assistant over REST and WebSocket, and shows printer state, progress, finish time, temperatures, layers, and filament information.

The device includes a local web configuration portal, WiFi scanning, Home Assistant entity search, timezone selection, OTA support, and a factory reset option.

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

Adjust the pin definitions near the top of `circle_a1_monitor.ino` if your board is wired differently.

If your display exposes a `BL` or `LED` pin, connect it to `3V3` for an always-on backlight, or wire it to a GPIO and adjust the firmware.

## Arduino Libraries

Install these libraries in Arduino IDE:

- WiFi
- WebServer
- Preferences
- HTTPClient
- ArduinoOTA
- ArduinoJson
- ArduinoWebsockets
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
5. Enter WiFi, Home Assistant URL, and a long-lived access token. Password fields are empty by default: leave them blank to keep the stored value, or enter a new value to replace it. Set an OTA password if you want OTA updates enabled.
6. Save and let the device restart. If you changed the Web UI password, log in again with the new one.
7. Reconnect to your normal WiFi network, find the device IP address in your router or network device list, then open the configuration page again.
8. Select Home Assistant printer entities using the autocomplete fields.

### WPS setup (alternative)

If your router supports WPS Push Button Configuration (2.4 GHz), the WiFi credentials can be obtained without typing them.

**Automatic WPS on first start:** when no WiFi is configured (first boot or after factory reset), the device automatically starts a 2-minute WPS window and shows `WPS Setup` with a countdown (`WPS 120s`, `WPS Setup`, `Press router WPS button`) on the display. There is no input on the display, so nothing needs to be pressed on the device — just press the WPS button on your router within 2 minutes. On success the device saves the SSID and password, shows `WPS Connected` and restarts. If the window expires, the setup access point starts as usual.

**Manual WPS:** from the configuration page (setup portal or main page) click **Connect using WPS (PBC)**, or send `wps` over the serial console (`115200` baud). Then press the WPS button on your router within 2 minutes. On failure or timeout the device restarts back into the setup portal (or reconnects to the previous network).

Note: the setup access point is shut down while WPS is running. Routers with WPS disabled are not supported by this method.

## Home Assistant

The firmware expects printer data to be available as Home Assistant entities. The exact entity names depend on your Bambu Lab integration and language settings.

Common entity types include:

- current phase
- print status
- print progress
- active filament slot
- finish time
- nozzle temperature
- bed temperature
- current layer
- total layers
- filament weight

## Firmware Releases

This repository contains an ESP Web Tools installer scaffold in `web-installer/`. Release binaries are added to `web-installer/firmware/` together with `web-installer/manifest.json` when a firmware release is built. Build the merged image with `tools/build.sh` (see [Building](docs/build.md)).

See [Web Flasher Setup](docs/web-flasher.md) for the release workflow.

## Security Notes

- The web configuration page requires HTTP Basic authentication: user `admin` and a Web UI password. The password is generated on first boot, shown on the device display during setup and printed to the serial console; it can be changed in the configuration page.
- All web traffic is plain HTTP. Basic auth credentials, the HA token and the WiFi password are not encrypted over the network, so use the device only on a trusted LAN and never expose it to the public internet.
- Stored WiFi password, HA token and OTA password are never sent back to the browser. Leaving a field blank keeps the current value.
- OTA updates are disabled until an OTA password is set; without it the OTA service is not started. Use "Disable OTA updates" to clear the password.
- The Home Assistant long-lived token is stored on the device in NVS (plaintext).
- Use a private, trusted WiFi network.
- Home Assistant communication uses plain `http://` / `ws://` in this version; `https://` / `wss://` are not supported yet.
- Factory reset clears WiFi, Home Assistant, OTA, Web UI password, timezone, and entity settings; a new Web UI password is generated on the next boot.

## Credits

This repository is a fork of [Circle Bambu Monitor](https://github.com/MichalKMR7/circle-bambu-monitor) by MichalKMR7. The original copyright and the MIT License terms are preserved; see [LICENSE](LICENSE).

## License

This project is released under the MIT License. See [LICENSE](LICENSE).
