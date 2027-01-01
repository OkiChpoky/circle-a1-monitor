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

## P1 — Replace Home Assistant with direct Bambu MQTT (next)

**Decision:** Home Assistant support is removed entirely, not kept as a
fallback. No further HA testing is planned. HA-specific P1/P2 items from the
v0.11.16 review (REST/WS JSON filters, entity duplicate slots, entity search
scanner, WS stale-data indicator) become obsolete and are dropped with the HA
layer.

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

- [ ] **Remove the HA layer.** Delete config fields `haUrl`, `haToken` and the
  ten `entity*` fields; REST/WebSocket clients (`readInitialStates`,
  `readOneInitialState`, `connectWebSocket`, `onWsMessage`, `handleWsStateChanged`,
  URL helpers); `/ha-entities`, `/ha-entity-search` routes and handlers; the
  entity section/autocomplete in the portal JS; HA rows in diagnostics;
  `ArduinoWebsockets` and `HTTPClient` includes/dependencies. Update README,
  `docs/build.md` (drop ArduinoWebsockets) and remove the HA section.
- [ ] **Printer settings in the web UI/NVS.** Replace HA fields with printer
  IP, serial and access code (blank keeps stored value), validation; keep the
  Web UI password, WiFi, timezone and OTA settings. Factory reset also clears
  printer settings.
- [ ] **MQTT over TLS client on ESP32-C3.** `WiFiClientSecure` with
  `setInsecure()` (printer certificate is self-signed), port 8883, user
  `bblp` + access code, MQTT 3.1.1; connect, subscribe to
  `device/<serial>/report`, send `{"pushing":{"sequence_id":"1","command":"pushall"}}`
  to `device/<serial>/request`, PINGREQ keepalive, reconnect with backoff.
  Non-blocking in `loop()`, JSON parsed with an ArduinoJson filter.
- [ ] **Map Bambu status to `PrinterData` and the UI.** `gcode_state` and
  `stg_cur` (A1 stage table; `255` = idle) → status/preparing text,
  `mc_percent`, `mc_remaining_time` → finish time (local time + remaining
  minutes), `layer_num` / `total_layer_num`, `nozzle_temper` / `bed_temper`
  with targets, filament from AMS Lite trays / `vt_tray` (type + color),
  `print_error` / `hms` for error screens. Filament weight is not available
  and should be dropped. Adapt status/printing/finish logic to Bambu states
  (`IDLE`, `PREPARE`, `RUNNING`, `PAUSE`, `FINISH`, `FAILED`).
- [ ] **Measure memory on the C3 after enabling TLS.** Check free heap with
  LVGL running (reference build before MQTT: 187 KB free static RAM), tune
  LVGL config/buffers if needed, run a stability test.
- [ ] **Update docs and web installer** for direct Bambu setup; remove HA
  mentions; keep WPS setup instructions.

## P2 — Reliability and UX

- [x] **WPS (PBC) onboarding.** Trigger from the web portal/configuration page
  (button `Connect using WPS (PBC)`) or serial command `wps`; display shows
  `WPS Setup` / `WPS Connected` / `WPS Failed`; SSID/password are saved to NVS
  and the device restarts (`0.12.1`).
- [x] **WPS activation on screen (no input hardware).** On first setup / after
  factory reset the device starts a 2-minute WPS window by itself, showing
  `WPS Setup`, a countdown and `Press router WPS button`; it falls back to the
  AP portal on timeout. Done in `0.12.2`.
- [ ] **Interactive WPS trigger (needs input hardware).** Touch controller or a
  GPIO button (e.g. BOOT/GPIO9) to start WPS manually, e.g. to switch to
  another network. Not possible with the current 7-wire GC9A01 setup.
- [ ] **Exit portal mode when WiFi comes back.** If the station reconnects after
  `startPortal()`, `portalMode` stays `true`: the AP is never stopped and
  `setupTime()` / `setupOta()` / the printer connection never start. Add a
  transition in `loop()`.
- [ ] **Explicit WiFi reconnect logic** (own retry/backoff instead of relying
  only on the core's `autoReconnect` default), and decide whether a long WiFi
  loss should reopen the setup portal.
- [ ] **Signal stale data when MQTT is down.** If the printer connection is
  lost, the display should show a retry/service screen instead of a frozen
  "Printing 42%".
- [ ] **Handle the `finish` state after the 30 s Finish screen expires.**
  `statusText()` must not fall through to "Preparing" when the print is done.
- [ ] **Web UI password discoverability.** Add a physical-access way to see
  the generated Web password (e.g. serial command `pass`, or show it briefly
  at boot), since a device with an existing NVS config does not display it.
- [ ] **Validate configuration input:** printer IP format, serial, access code;
  reject `inf`/`nan` in numeric parsing; escape control characters in JSON.

## P3 — Performance, cleanup, build

- [ ] **Update only changed LVGL widgets.** `updateUi()` runs every 200 ms and
  rewrites every label/alignment/visibility flag even when nothing changed.
  Cache the last rendered state and skip unchanged updates to reduce CPU and
  `String` churn.
- [ ] **Replace the `preparingText()` chain** with a static lookup table and
  avoid rebuilding `serviceStatusTitle()` multiple times per frame.
- [ ] **Drop the redundant `setTempRowVisible(false)` → `true` flip** in the
  printing branch.
- [x] **Pin the build.** Core and library versions are pinned in
  `docs/build.md`, `tools/build.sh` builds with `arduino-cli`, `lv_conf.h` is
  part of the repository.
- [ ] **CI build and release automation** (compile on push, produce merged
  image, update `web-installer/manifest.json`).
- [ ] **Clean up dead code** (`%FW_VERSION%` placeholder has no matching token
  in the page markup).
- [ ] **Publish first fork release** (`0.12.x` merged binary + web installer
  page once HA removal and MQTT client are in place).

## Later / ideas

- [ ] SSDP/mDNS printer discovery to prefill IP/serial (optional; manual input
  works).
- [ ] Stage-table mapping for other Bambu models if support is ever extended.
- [ ] HTTPS/WSS or local TLS for the web UI (currently plain HTTP Basic auth).
