# Roadmap

Priorities are based on a review of firmware `v0.11.16`
(`circle_a1_monitor/circle_a1_monitor.ino`) and the fork's own direction:
**Circle A1 Monitor talks to a Bambu Lab A1 directly over local MQTT and does
not use Home Assistant.**

## P0 — Security (done in 0.12.0)

- [x] **Require authentication for the web UI.** HTTP Basic auth for all routes,
  user `admin`, generated Web UI password stored in NVS and shown during setup.
- [x] **Stop returning secrets in the configuration page.** Password fields are
  empty by default; blank keeps the stored value.
- [x] **Do not start OTA without a password.** OTA is disabled unless a password
  is set.
- [x] **Remove `ha_url` / `ha_token` query parameters from HA proxy endpoints.**
  Endpoints use stored config only. *(The HA endpoints themselves are removed
  in P1.)*
- [x] **Protect state-changing routes from cross-site requests.** Per-boot CSRF
  token for all state-changing routes, `/restart` is POST, `ha_url` is
  validated as http:// or https://.
- [x] **Document TLS expectations.** README states that the web UI and HA use
  plain HTTP/WS for now.

## P1 — Replace Home Assistant with direct Bambu MQTT (done in 0.13.0)

**Decision:** Home Assistant support is removed entirely, not kept as a
fallback. No further HA testing is planned. HA-specific P1/P2 items from the
v0.11.16 review (REST/WS JSON filters, entity duplicate slots, entity search
scanner, WS stale-data indicator) were dropped with the HA layer.

**Target and constraints:** the printer is a Bambu Lab A1 that stays in cloud
mode so Bambu Handy keeps working; LAN Only Mode is not an option. Reading the
printer directly does not affect Handy: the cloud connection stays up and the
firmware is just one more read-only MQTT client.

**Verified 2027-01-01 on an A1 in cloud mode:** the local MQTT broker
(port 8883, user `bblp`, printer access code, self-signed TLS) accepts an
additional subscriber and returns the full report after `pushall`
(`gcode_state`, `stg_cur`, `mc_percent`, `mc_remaining_time`,
`layer_num` / `total_layer_num`, `nozzle_temper` / `bed_temper` with targets,
`subtask_name`, `print_error`, `hms`, `ams.ams[]` for AMS Lite, `vt_tray` for
the external spool).

- [x] **Remove the HA layer.** Deleted config fields `haUrl`, `haToken` and all
  `entity*` fields; REST/WebSocket clients, `/ha-entities`,
  `/ha-entity-search`, entity section/autocomplete JS and HA diagnostic rows;
  `ArduinoWebsockets` and `HTTPClient` includes/dependencies. README and
  `docs/build.md` updated.
- [x] **Printer settings in the web UI/NVS.** Printer IP, serial and access
  code replace the HA fields (blank keeps the stored value), with validation;
  Web UI password, WiFi, timezone and OTA settings are unchanged. Factory reset
  also clears printer settings.
- [x] **MQTT over TLS client on ESP32-C3.** `WiFiClientSecure` with
  `setInsecure()`, port 8883, user `bblp` + access code, MQTT 3.1.1; connect,
  subscribe to `device/<serial>/report`, send
  `{"pushing":{"sequence_id":"1","command":"pushall"}}` to
  `device/<serial>/request`, PINGREQ keepalive, reconnect with backoff.
  Non-blocking in `loop()`, JSON parsed with an ArduinoJson filter, 8 KB RX
  buffer (full reports with AMS fit).
- [x] **Map Bambu status to `PrinterData` and the UI.** `gcode_state` and
  `stg_cur` (A1 stage table; `255` = idle) → status/preparing text,
  `mc_percent`, `mc_remaining_time` → finish time (local time + remaining
  minutes), `layer_num` / `total_layer_num`, `nozzle_temper` / `bed_temper`,
  filament from active AMS tray / `vt_tray`, `print_error`. Filament weight
  dropped. Finish state now maps to idle, so the Finish screen expires into the
  clock instead of "Preparing".
- [x] **Measure memory on the C3 after enabling TLS.** Diagnostics shows
  `Free heap`, `Min free heap` and `Max alloc heap`; serial `heap` prints free /
  min / max-alloc (`0.19.1`). Measured on hardware 2027-01-02, firmware
  `0.19.1`, MQTT connected (last report 1 s ago), LVGL running: serial `heap`
  free 41,104 B / min since boot 31,684 B / max alloc block 29,684 B;
  Diagnostics while serving the page: free 37,696 B / min 31,684 B / max alloc
  27,636 B. Main config page is ~10.4 KB (time zone JSON is streamed from
  `/tz-options`, 51 entries, chunked), so page building stays well within the
  largest block. Conclusion: ~31 KB minimum free heap and a ~27–30 KB largest
  block are sufficient; no LVGL/buffer tuning needed.
- [x] **Update docs and web installer** for direct Bambu setup; HA mentions
  removed; WPS setup instructions kept.

## P2 — Reliability and UX

- [x] **WPS (PBC) onboarding.** Trigger from the web portal/configuration page
  (button `Connect using WPS (PBC)`) or serial command `wps`; display shows
  `WPS Setup` / `WPS Connected` / `WPS Failed`; SSID/password are saved to NVS
  and the device restarts (`0.12.1`).
- [x] **WPS activation on screen (no input hardware).** On first setup / after
  factory reset the device starts a 2-minute WPS window by itself, showing
  `WPS Setup`, a countdown and `Press router WPS button`; it falls back to the
  AP portal on timeout. Done in `0.12.2`.
- [x] **Backlight brightness control (PWM on GPIO 5).** LEDC 20 kHz PWM through
  an external transistor, gamma-corrected duty and smooth fades. Web UI fields
  for full brightness, dim brightness, dim timeout and night mode (Ready/clock
  screen dimmed 22:00–07:00, requires NTP time); settings stored in NVS under
  `bright_pct`, `dim_pct`, `dim_sec`, `night_mode`. Printing/preparing/paused/
  failed/Finish/OTA/WPS/portal stay at full brightness; Ready/Offline and
  service screens (`MQTT Link`, `WiFi Lost`, ...) dim after the timeout.
  Serial commands `bl <0-100>`, `bl auto`, `bl status` for hardware tuning, and
  `#define TFT_BL_INVERTED` for active-low backlight drivers. Fades use the LEDC
  hardware fade (LAC) so steps stay smooth while `loop()` is busy with LVGL/SPI
  (`0.14.1`). Done in `0.14.0`;
  wiring/hardware verification still pending (BL → GPIO 5 via transistor).
- [x] **Interactive WPS trigger / BOOT button actions (GPIO9).** Board is an
  ESP32-C3 SuperMini: `RST` is the EN pin (hardware reset, not readable), only
  `BOOT` (GPIO9, active-low strapping pin; held at reset it enters download
  mode) can be used. Debounced polling in `loop()`.
  - Short press: context action — start WPS in setup portal/first boot, wake
    the display to full brightness, cycle screen/pages or reconnect in service
    screens.
  - Double press: manual WPS.
  - Long press (3 s): restart; very long (8–10 s): factory reset with on-screen
    confirmation.
  - Done in `0.16.0` (short press, double press, 3 s restart, 8 s factory
    reset confirmation with 10 s timeout; display wakes/resets the dim timer).
- [x] **Time zone list: single source of truth and corrections.** The list was
  duplicated in JS `tzOptions` and firmware `posixTzForName()`; a name missing
  from the C++ map reset to the default UTC+1. Replaced with one `tzOptions`
  table in firmware (label, region, keywords, POSIX) and the web UI list is
  generated from it (`%TZ_OPTIONS_JSON%`); legacy labels and IANA names are
  resolved through `tzAliases`.
  - Split wrong merged DST/no-DST entries: UTC+2 Finland/Ukraine/Greece vs Egypt
    (DST back since 2023) vs South Africa; UTC-6 USA/Canada vs Mexico (no DST
    since 2022); UTC-1 Cape Verde vs Azores DST; UTC-4 Atlantic Canada vs
    Caribbean; UTC+4 Chile; UTC+12 New Zealand vs Fiji (no DST); UTC+10 Eastern
    Australia vs Queensland; UTC-5 Eastern vs Caribbean no DST; UTC+9:30
    Adelaide vs Darwin.
  - Added missing zones: UTC-11, UTC-2, UTC-9:30, UTC+3:30 Iran, UTC+10:30 Lord
    Howe, UTC+12:45 Chatham, UTC+1 West Africa, UTC+2 Kaliningrad, UTC+5
    Pakistan/Kazakhstan, plus city/country keywords for search.
  - Fixed existing POSIX bugs: UK/Ireland/Portugal string was 1 h off at the
    end of October (`GMT0BST,M3.5.0/1,M10.5.0/2`). All strings validated
    against IANA tz data on 3-hour samples across 2027–2028.
  - Fixed the web UI picker: focusing the field that holds the current label
    filtered suggestions down to that single entry (only UTC+1 was
    selectable); now focus selects the text and shows the full scrollable list,
    filtering only while typing.
  - `0.18.1` fix: inlining the 8.6 KB JSON into the HTML page made
    `String::replace` fail under heap pressure with WiFi+TLS active (the page
    kept the `%TZ_OPTIONS_JSON%` literal, breaking the whole script and hiding
    the picker). The list is now streamed from `/tz-options` (chunked, small
    allocations) and fetched by the page on load.
  - Done in `0.15.0`; serial command `tz` (show / `tz list [filter]` /
    `tz <index|name|IANA|keyword>` / `tz posix <string>`) added in `0.19.0`:
    applies immediately via NTP and persists to NVS.
- [x] **Exit portal mode when WiFi comes back.** `serviceWifi()` in `loop()`
  watches the station: when it reconnects while `portalMode` is set, the AP is
  shut down, mode returns to `WIFI_STA`, NTP and OTA setup run and the MQTT
  connection restarts — no reboot needed. `setupWebServer()` is now guarded
  against double registration and `setupOta()` against double init. Done in
  `0.18.0`.
- [x] **Explicit WiFi reconnect logic.** Core auto-reconnect disabled
  (`WiFi.setAutoReconnect(false)`); own retry loop with exponential backoff
  (2 s → 30 s, logged to serial), immediate MQTT retry when WiFi returns, and
  the setup portal is reopened after 5 minutes without WiFi (closes again on
  reconnect). BOOT short press forces an immediate reconnect. Done in
  `0.18.0`.
- [x] **Signal stale data when MQTT is down.** Lost printer connection shows a
  retry/service screen (`MQTT Link`) instead of frozen "Printing 42%". Done in
  `0.13.0`.
- [x] **Handle the `finish` state after the 30 s Finish screen expires.**
  `FINISH` maps to the idle phase, so the clock screen shows. Done in `0.13.0`.
- [x] **Web UI password discoverability.** Serial command `pass` prints the
  Web UI credentials (`admin` / current password) and `pass <new password>`
  sets a new password (min 8 characters, persisted to NVS, applied
  immediately). Serial command parsing now preserves case for the password
  argument. Done in `0.18.0`.
- [ ] **Validate configuration input:** printer IP format, serial, access code
  (implemented in 0.13.0); still open: escaping control characters in JSON
  output.

## P3 — Performance, cleanup, build

- [x] **Update only changed LVGL widgets.** `updateUi()` runs every 200 ms
  and used to rewrite every label/alignment/visibility flag and the arc value /
  color unconditionally; `lv_label_set_text()` always reallocated and
  invalidated labels, so the whole screen redrew 5×/s and blinking arcs
  rendered in visible chunks with micro-freezes. Added a render cache
  (`uiCache`) that pushes only changed texts, arc value/color, layout and
  visibility to LVGL, and the flush now sends a whole chunk in one SPI
  transfer with a configurable `TFT_SPI_FREQ` (default 40 MHz). Done in
  `0.17.1`.
- [ ] **Replace the `preparingText()` chain** with a static lookup table and
  avoid rebuilding `serviceStatusTitle()` multiple times per frame.
- [x] **Drop the redundant `setTempRowVisible(false)` → `true` flip** in the
  printing branch. Removed with the render cache in `0.17.1`.
- [x] **Pin the build.** Core and library versions are pinned in
  `docs/build.md`, `tools/build.sh` builds with `arduino-cli`, `lv_conf.h` is
  part of the repository.
- [ ] **CI build and release automation** (compile on push, produce merged
  image, update `web-installer/manifest.json`).
- [x] **Serial-only demo mode.** `demo on|off|next` serial commands toggle an
  in-memory demo flag (not persisted in NVS, no web UI). A simulated
  `PrinterData` timeline cycles through Ready/clock, Preparing phases (bed
  preheat, bed leveling), Printing 0→45% (smooth arc, detail slides, finish
  time), Paused, object detection, Failed with an error code, Finish (30 s),
  Offline and back to Ready. While active the MQTT connection is not started
  and the service-screen override is bypassed so simulated states render; the
  display shows a `DEMO` suffix and Diagnostics reports the current stage.
  Done in `0.17.0`.
- [ ] **Clean up dead code** (`%FW_VERSION%` placeholder has no matching token
  in the page markup).
- [ ] **Publish first fork release** (`0.12.x` merged binary + web installer
  page once HA removal and MQTT client are in place).

## Later / ideas

- [ ] SSDP/mDNS printer discovery to prefill IP/serial (optional; manual input
  works).
- [ ] Stage-table mapping for other Bambu models if support is ever extended.
- [ ] HTTPS/WSS or local TLS for the web UI (currently plain HTTP Basic auth).
- [ ] Further blink/animation smoothness (deferred). `0.17.1` removed the 5 Hz
  full redraws, but toggling the arc colour still invalidates the whole 210×210
  arc area (~20–30 ms of LVGL render + 40 MHz SPI once per second). Options:
  raise `TFT_SPI_FREQ` to 60–80 MHz (short wires in the enclosure), use a
  larger draw buffer, or draw the blink with a smaller/layered element.
- [ ] Configurable night-mode window (currently fixed 22:00–07:00) and optional
  per-state brightness if the fixed levels are not enough.
