# Building

The firmware is a single Arduino sketch (`circle_a1_monitor/circle_a1_monitor.ino`)
with its LVGL configuration (`circle_a1_monitor/lv_conf.h`) next to it.

## Requirements

- `arduino-cli` 1.6.1 or newer
- ESP32 Arduino core `esp32:esp32` **3.3.13**
- Arduino ctags `5.8-arduino12`
- Arduino libraries listed below

### arduino-cli and the ESP32 core

```sh
arduino-cli config init
arduino-cli config add board_manager.additional_urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
arduino-cli core update-index
arduino-cli core install esp32:esp32@3.3.13
```

### Arduino ctags

`arduino-cli` generates function prototypes from `ctags` tags and expects the
Arduino fork of ctags. System `ctags` (Universal/Exuberant Ctags) outputs
incompatible data and produces prototypes without return types, which breaks
the build.

Download `ctags-5.8-arduino12-linux_amd64.tar.gz` from
<https://github.com/arduino/ctags/releases> and unpack the `ctags` binary, for
example to `~/.local/bin/ctags-arduino/ctags`. `tools/build.sh` uses that
location automatically, or set `CTAGS_DIR` to the directory containing the
binary.

### Libraries

Install into the Arduino user libraries directory (`~/Arduino/libraries`):

| Library | Version | Source | Commit |
| --- | --- | --- | --- |
| ArduinoJson | 6.21.5 | <https://github.com/bblanchon/ArduinoJson> (tag `v6.21.5`) | `40ee05c` |
| Adafruit GFX Library | 2.0.1 | <https://github.com/adafruit/Adafruit-GFX-Library> | `b64896f` |
| Adafruit BusIO | 1.17.4 | <https://github.com/adafruit/Adafruit_BusIO> | `3b83642` |
| Adafruit GC9A01A | 1.2.0 | <https://github.com/adafruit/Adafruit_GC9A01A> | `e742c29` |
| lvgl | 9.4.0 | <https://github.com/lvgl/lvgl> (tag `v9.4.0`) | `c016f72` |

LVGL is configured by `circle_a1_monitor/lv_conf.h` (Montserrat 16/20/28/48
fonts enabled), so no `lv_conf.h` is needed next to the lvgl library. The MQTT
client uses `WiFiClientSecure`, which ships with the ESP32 core.

## Build

```sh
tools/build.sh
```

The script runs:

```sh
arduino-cli compile \
  --fqbn "esp32:esp32:esp32c3:CDCOnBoot=cdc,CPUFreq=160,FlashFreq=80,FlashMode=qio,FlashSize=4M,PartitionScheme=huge_app" \
  --build-property "runtime.tools.ctags.path=$HOME/.local/bin/ctags-arduino" \
  --output-dir build \
  circle_a1_monitor
```

Artifacts are written to `build/` (ignored by git). `arduino-cli` also produces
`circle_a1_monitor.ino.merged.bin`; the script copies it to
`build/circle-a1-monitor-<version>-merged.bin`. That merged image can be
flashed at offset `0` or published under `web-installer/firmware/` (see
[Web Flasher Setup](web-flasher.md)).

## Flashing

`tools/flash.sh` wraps `esptool` and picks the right image:

```sh
tools/flash.sh /dev/ttyACM0          # application update, keeps settings
tools/flash.sh --full /dev/ttyACM0   # clean install, erases settings
```

- **Application update (default):** writes `build/circle_a1_monitor.ino.bin` to
  the `app0` partition at `0x10000`. Bootloader, partition table and the NVS
  partition (`0x9000–0xE000`: WiFi, Web UI password, printer settings, OTA
  settings) are untouched. OTA upload also preserves settings.
- **Full flash (`--full`):** writes the 4 MB merged image at `0x0`. `esptool`
  erases the whole written range, including the NVS partition, so all settings
  are lost and the device starts with the automatic WPS window on next boot.
  Use it for a first install or when the partition layout changed (for example
  via ESP Web Tools, which also erases on install).

Partition layout (`huge_app`): `nvs` at `0x9000` (20 KB), `otadata` at `0xE000`
(8 KB), `app0` at `0x10000` (3 MB), `spiffs` at `0x310000`, `coredump` at
`0x3F0000`.

## Notes

- Board options match the upstream `0.11.16` binary: `CDCOnBoot=cdc`,
  `CPUFreq=160`, `FlashFreq=80`, `FlashMode=qio`, `FlashSize=4M`,
  `PartitionScheme=huge_app`.
- In networks where `downloads.arduino.cc` is blocked (HTTP 403),
  `arduino-cli` cannot download `package_index.json` / `library_index.json`.
  The ESP32 core can still be installed by removing the `arduino:dfu-util`
  entry from the `3.3.13` `toolsDependencies` in the cached
  `~/.arduino15/package_esp32_index.json`, and the libraries can be cloned
  from the repositories above. Building does not need those Arduino indexes.
- Reference build (`0.14.1`, ESP32 core 3.3.13, direct Bambu MQTT/TLS, PWM
  backlight): 1,769,421 bytes flash (56% of the `huge_app` partition), 149,412
  bytes static RAM (45%), 178,268 bytes left for local variables (~178 KB heap
  after LVGL/TLS).
