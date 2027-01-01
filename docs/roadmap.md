# Roadmap

Priorities are based on a review of firmware `v0.11.16`
(`circle_a1_monitor/circle_a1_monitor.ino`). Line references point to
that revision and may drift as the sketch evolves.

## P0 — Security

All P0 items below were implemented in `0.12.0`.

- [x] **Require authentication for the web UI.** Right now every route (including
  `/save`, `/restart`, `/factory-reset-confirm`, `/ha-entities`,
  `/ha-entity-search`) is reachable by any client on the network
  (`setupWebServer()`, line 1325). *Done: HTTP Basic auth for all routes, user
  `admin`, generated Web UI password stored in NVS and shown during setup.*
- [x] **Stop returning secrets in the configuration page.** `/` writes
  `wifi_pass`, `ha_token` and `ota_pass` back into input values in plain text
  (lines 816–822). Show a masked placeholder instead and treat an empty field
  as "keep the current value". *Done: password fields are empty by default;
  blank keeps the stored value.*
- [x] **Do not start OTA without a password.** `setupOta()` only calls
  `ArduinoOTA.setPassword()` when `ota_pass` is non-empty, but always calls
  `ArduinoOTA.begin()` (lines 2578–2619). Either refuse to enable OTA until a
  password is set, or generate one. *Done: OTA is disabled unless a password is
  set.*
- [x] **Remove `ha_url` / `ha_token` query parameters from HA proxy endpoints.**
  `/ha-entities` and `/ha-entity-search` fall back to the *stored* token when
  `ha_token` is omitted and send it to the caller-supplied `ha_url`
  (lines 990–1012, 1076–1106). This leaks the HA token and turns the device
  into an SSRF proxy for the local network. *Done: endpoints use stored config
  only.*
- [x] **Protect state-changing routes from cross-site requests.** `/restart`
  is a GET with a side effect; `/save` and `/factory-reset-confirm` accept any
  POST without a CSRF token (lines 1237–1320). Once auth exists, also require
  POST for destructive actions and validate `ha_url` (scheme/host). *Done:
  per-boot CSRF token for all state-changing routes, `/restart` is POST,
  `ha_url` must use http:// or https://.*
- [x] **Document TLS expectations.** The firmware talks to HA over plain
  `http://`/`ws://`; `WebsocketsClient` has no TLS client configured, so
  `https://`/`wss://` HA setups likely do not work as-is. Decide on HTTPS with
  certificate validation (and note the memory cost), or state clearly that
  only plain HTTP is supported. *Done: README states that only plain HTTP/WS is
  supported for now.*

## P1 — Reliability and resource usage

- [ ] **Add JSON filters to REST and WebSocket parsing.** `readOneInitialState()`
  parses a full `/api/states/<entity>` response into a 2 KB document with no
  filter (line 1559), and `handleWsStateChanged()` parses full
  `state_changed` events into 8 KB (line 1659). Large attributes make parsing
  fail silently and drop state updates.
- [ ] **Exit portal mode when WiFi comes back.** If the station reconnects after
  `startPortal()` (line 1346), `portalMode` stays `true` forever: the AP is
  never stopped and `setupTime()` / `setupOta()` / HA connection never start.
  Add a transition in `loop()` (line 2701).
- [ ] **Signal stale data when the WebSocket stays down.** `serviceStatusTitle()`
  shows "WS Reconnect" only when `!hasPrinterData() && wsConnectFailed`
  (line 2106). If REST loaded once and WS never reconnects, the display keeps
  showing an old "Printing 42%" with no warning.
- [ ] **Handle the `finish` status after the 30 s Finish screen expires.**
  `statusText()` (line 2127) does not know `data.status == "finish"`, so when
  the phase is not `idle` the UI falls through to "Preparing".
- [ ] **Review blocking network I/O on the main loop.** `handleHaEntities()`
  and `handleHaEntitySearch()` block for up to 12 s, `readInitialStates()`
  blocks up to 7 s at boot and on every WS reconnect, and `WiFi.scanNetworks()`
  blocks for seconds. Display, WebSocket and OTA stall during that time.
  Consider moving HA calls to a worker task or making the search incremental.
- [ ] **Add explicit WiFi reconnect logic** (own retry/backoff instead of
  relying only on the core's `autoReconnect` default), and decide whether a
  long WiFi loss should reopen the setup portal.

## P2 — Performance, cleanup, build reproducibility

- [ ] **Update only changed LVGL widgets.** `updateUi()` runs every 200 ms and
  rewrites every label, alignment and visibility flag even when nothing
  changed (line 2416). Cache the last rendered state and skip unchanged
  updates; this also reduces `String` churn and heap fragmentation.
- [ ] **Replace the `preparingText()` chain** with a static lookup table
  (line 1999) and avoid rebuilding `serviceStatusTitle()` multiple times per
  frame.
- [ ] **Drop the redundant `setTempRowVisible(false)` → `true` flip** in the
  printing branch (lines 2477, 2520).
- [ ] **Validate user input:** reject `inf`/`nan` in `stateToFloat()`
  (line 1451), rework the hand-rolled JSON scanner in `handleHaEntitySearch()`
  (line 1074) so long strings cannot desynchronize it, and escape control
  characters in `jsonEscape()`.
- [ ] **Handle an entity configured in two slots.** `updatePrinterData()`
  (line 1495) is an `if / else if` chain, so only the first matching field is
  updated.
- [ ] **Clean up dead code:** `/ha-entities` is not used by the web UI, and the
  `%FW_VERSION%` placeholder in `htmlPage()` has no matching token in the
  markup (line 813).
- [x] **Pin the build.** Document exact library versions (LVGL 9 API, ArduinoJson
  6.21.5, Adafruit GC9A01A, ArduinoWebsockets) and the known-good board options
  (`esp32:esp32:esp32c3`, `CDCOnBoot=cdc`, `FlashMode=qio`, `FlashFreq=80`,
  `FlashSize=4M`, `PartitionScheme=huge_app`). Consider `platformio.ini` or an
  `arduino-cli` script plus a CI build. *Done: `docs/build.md` pins core and
  library versions, `tools/build.sh` builds the sketch with `arduino-cli` and
  `lv_conf.h` is part of the repository; a CI build is still open.*

## P3 — Exploration

- [ ] **Decouple from Home Assistant: talk to the printer directly.** Home
  Assistant currently supplies everything through REST + WebSocket entities.
  The HA-specific layer is roughly 900–1000 lines (config fields, entity
  discovery/search UI, REST/WebSocket clients), while the display state machine,
  LVGL UI, portal basics and OTA are source-agnostic.

  **Target and constraints:** the printer is a Bambu Lab A1 that must stay in
  cloud mode so Bambu Handy keeps working; LAN Only Mode is not an option.
  Reading the printer directly does not affect Handy: the cloud connection
  stays up and the firmware is just one more read-only MQTT client.

  **Verified 2027-01-01 on an A1 in cloud mode:** the local MQTT broker
  (port 8883, user `bblp`, printer access code, self-signed TLS) accepts an
  additional subscriber and returns the full report after `pushall`
  (`gcode_state`, `stg_cur`, `mc_percent`, `mc_remaining_time`,
  `layer_num` / `total_layer_num`, `nozzle_temper` / `bed_temper` with targets,
  `subtask_name`, `print_error`, `hms`, `ams.ams[]` for AMS Lite, `vt_tray` for
  the external spool). No cloud token and no LAN Only Mode are required, so the
  cloud-MQTT and HA fallbacks are not needed.

  Proposed direction:
  1. **Spike:** subscribe from a PC to `device/<serial>/report` on the A1 in
     cloud mode and request `pushall` (done); next, port the same flow to
     ESP32-C3 and measure free heap with LVGL running, since TLS is the main
     memory risk on the C3.
  2. **Map Bambu status JSON** to the existing `PrinterData` fields:
     `gcode_state` / `stg_cur` for status and phase text, `mc_percent`,
     `mc_remaining_time` → finish time, `layer_num` / `total_layer_num`,
     `nozzle_temper`, `bed_temper`, AMS Lite tray info for filament. Note that
     `stg_cur` stage ids differ between models and need an A1-specific table;
     some data (e.g. filament weight) may need to be dropped or derived.
  3. **Replace the HA configuration page** with printer IP / serial / access
     code (optionally SSDP discovery), removing entity autocomplete.
  4. **Decide between replacement and dual source:** keep HA as an optional
     backend behind a small data-source interface, or remove it entirely.

  Rough effort (with a printer available for testing): 3–5 working days for an
  MVP replacing HA, 1.5–2.5 weeks for a dual-source release with edge cases,
  docs and testing. Main risks: local MQTT availability in cloud mode on the
  A1, TLS memory headroom on ESP32-C3, and future Bambu firmware restrictions on
  local access.
