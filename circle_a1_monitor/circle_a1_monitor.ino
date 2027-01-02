#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <ArduinoOTA.h>
#include <ArduinoJson.h>
#include <WiFiClientSecure.h>

#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_GC9A01A.h>
#include <lvgl.h>
#include <time.h>
#include <stdlib.h>
#include <math.h>
#include <esp_system.h>
#include "esp_wps.h"
#include "esp_wifi.h"
#include "esp_idf_version.h"


/**********************************************************
 * FIRMWARE VERSION
 **********************************************************/
#define FW_VERSION "0.19.1"
#define FW_DISPLAY_VERSION "0.19.1"

/**********************************************************
 * DISPLAY PIN CONFIGURATION
 **********************************************************/
#define TFT_CS   7
#define TFT_DC   2
#define TFT_RST  3
#define TFT_SCLK 4
#define TFT_MOSI 6
#define TFT_BL   5

// SPI clock for the display. 40 MHz is stable on most modules; 60-80 MHz
// shortens redraw time but may be unreliable on long wires.
#define TFT_SPI_FREQ 40000000

SPIClass spi(FSPI);
Adafruit_GC9A01A tft(&spi, TFT_DC, TFT_CS, TFT_RST);

static lv_display_t *disp;
static lv_color_t draw_buf[240 * 40];

/**********************************************************
 * WEB SERVER / STORAGE / MQTT OBJECTS
 **********************************************************/
WebServer server(80);
Preferences prefs;
WiFiClientSecure mqttClient;

/**********************************************************
 * CONFIGURATION STRUCTURE
 *
 * Ukládá:
 * - WiFi údaje
 * - tiskárna (IP, sériové číslo, access code)
 * - OTA a Web UI hesla
 * - časová zóna
 **********************************************************/
struct Config {
  String wifiSsid;
  String wifiPass;
  String printerIp;
  String printerSerial;
  String printerAccessCode;
  String otaPass;
  String webPass;
  String tzName;
  String tzPosix;

  uint8_t brightness = 80;
  uint8_t dimBrightness = 15;
  uint16_t dimTimeoutSec = 60;
  bool nightMode = true;
};

/**********************************************************
 * PRINTER DATA STRUCTURE
 *
 * Aktuální hodnoty z Bambu Lab tiskárny (lokální MQTT).
 **********************************************************/
struct PrinterData {
  String phase = "";
  String status = "";
  String filament = "";
  String finishTime = "";

  float progress = NAN;
  float nozzleTemp = NAN;
  float bedTemp = NAN;
  float currentLayer = NAN;
  float totalLayers = NAN;

  int printError = 0;
};

Config cfg;
PrinterData data;

/**********************************************************
 * ACCESS POINT CONFIGURATION
 *
 * AP se spustí pouze pokud se zařízení nepřipojí
 * k uložené domácí WiFi.
 **********************************************************/
const char* apSsid = "A1-MON";
const char* apPass = "circlea1mon";

/**********************************************************
 * TIMERS AND STATE FLAGS
 **********************************************************/
unsigned long lastTick = 0;
unsigned long lastUiUpdate = 0;

const unsigned long uiUpdateInterval = 200;

const char* defaultTzName = "UTC+1 - Czech Republic, Germany, France, Italy";
const char* defaultTzPosix = "CET-1CEST,M3.5.0,M10.5.0/3";

bool portalMode = false;
bool printerDataSeen = false;
bool uiDirty = true;
bool otaReady = false;
bool otaActive = false;

int otaProgress = 0;
String csrfToken = "";

bool mqttConnected = false;
bool mqttAuthFailed = false;
bool mqttSubscribed = false;
unsigned long mqttLastAttemptMs = 0;
unsigned long mqttRetryDelayMs = 0;
unsigned long mqttAttemptCount = 0;
unsigned long mqttLastMessageMs = 0;
unsigned long mqttLastPingMs = 0;
String mqttClientId = "";

bool wpsActive = false;
volatile bool wpsSucceeded = false;
volatile bool wpsFailed = false;
unsigned long wpsStartedMs = 0;
const unsigned long wpsTimeoutMs = 120000UL;

/**********************************************************
 * WIFI CONNECTION WATCHDOG
 *
 * Own reconnect loop with backoff (the core auto-reconnect
 * is disabled). After a long outage the setup portal is
 * reopened; it closes again automatically once the station
 * reconnects.
 **********************************************************/
const unsigned long wifiRetryMinMs = 2000;
const unsigned long wifiRetryMaxMs = 30000;
const unsigned long wifiPortalReopenMs = 300000UL;

bool wifiWasConnected = false;
unsigned long wifiDisconnectedSinceMs = 0;
unsigned long wifiLastAttemptMs = 0;
unsigned long wifiRetryDelayMs = wifiRetryMinMs;
bool webServerStarted = false;

/**********************************************************
 * BACKLIGHT STATE
 *
 * Backlight is driven from TFT_BL through an external
 * transistor using LEDC PWM. Duty is gamma-corrected so
 * the perceived brightness changes linearly.
 **********************************************************/
#define BL_PWM_FREQ 20000
#define BL_PWM_RES  10
#define BL_PWM_MAX  1023
// Uncomment if the backlight transistor is active-low (inverted).
// #define TFT_BL_INVERTED

bool blReady = false;
uint16_t blGammaTable[101];
uint8_t blTargetPct = 80;
unsigned long blLastActivityMs = 0;
unsigned long blLastKeyMs = 0;
String blLastStateKey = "";
int blOverridePct = -1;

/**********************************************************
 * BOOT BUTTON (ESP32-C3 SuperMini: GPIO9, active low)
 *
 * Short press: context action (WPS in the setup portal,
 * WiFi/MQTT reconnect on service screens, otherwise wake
 * the display). Double press: manual WPS. Long press (3 s):
 * restart. Very long press (8 s): factory reset with an
 * on-screen confirmation (short press within 10 s).
 **********************************************************/
#define BTN_BOOT_PIN 9
const unsigned long btnDebounceMs = 40;
const unsigned long btnDoubleClickMs = 450;
const unsigned long btnLongPressMs = 3000;
const unsigned long btnVeryLongPressMs = 8000;
const unsigned long btnConfirmTimeoutMs = 10000;

bool btnRawPressed = false;
bool btnPressed = false;
unsigned long btnRawChangedMs = 0;
unsigned long btnPressStartMs = 0;
unsigned long btnLastReleaseMs = 0;
uint8_t btnClickCount = 0;

bool factoryConfirmPending = false;
unsigned long factoryConfirmDeadlineMs = 0;

/**********************************************************
 * SERIAL DEMO MODE
 *
 * In-memory only (not stored in NVS): simulates printer
 * data and cycles through every screen. Controlled from
 * the serial console: demo on | demo off | demo next.
 **********************************************************/
bool demoMode = false;
uint8_t demoStage = 0;
unsigned long demoStageStartMs = 0;

const uint8_t demoStageCount = 9;
const char* const demoStageNames[] = {
  "Ready", "Preparing: bed preheat", "Preparing: bed leveling", "Printing",
  "Paused", "Object detection", "Failed", "Finish", "Offline"
};
const unsigned long demoStageDurations[] = {
  8000, 6000, 6000, 30000, 8000, 8000, 8000, 30000, 6000
};

/**********************************************************
 * WEB UI AUTH / CSRF HELPERS
 **********************************************************/
const char* webAuthUser = "admin";

String randomHex(size_t bytes) {
  static const char hex[] = "0123456789abcdef";
  String out;
  out.reserve(bytes * 2);

  for (size_t i = 0; i < bytes; i++) {
    uint8_t value = (uint8_t)(esp_random() & 0xFF);
    out += hex[value >> 4];
    out += hex[value & 0x0F];
  }

  return out;
}

bool csrfValid() {
  return !csrfToken.isEmpty() && server.hasArg("csrf") && server.arg("csrf") == csrfToken;
}

bool requireWebAccess(bool requireCsrf) {
  if (!server.authenticate(webAuthUser, cfg.webPass.c_str())) {
    server.requestAuthentication();
    return false;
  }

  if (requireCsrf && !csrfValid()) {
    server.send(403, "text/plain", "Invalid CSRF token. Reload the page and try again.");
    return false;
  }

  return true;
}

/**********************************************************
 * FINISH / PROGRESS STATE
 **********************************************************/
unsigned long finishDisplayUntilMs = 0;
bool finishSeen = false;
bool printWasActive = false;

float displayedArcValue = 0;
bool arcSmoothWasActive = false;

static lv_point_precise_t nozzleIconPoints[] = {
  {2, 1}, {12, 1}, {10, 6}, {8, 9}, {7, 13}, {6, 9}, {4, 6}, {2, 1}
};

static lv_point_precise_t bedIconPoints[] = {
  {1, 3}, {15, 3}, {15, 8}, {1, 8}, {1, 3}, {4, 8}, {4, 11}, {12, 11}, {12, 8}
};

/**********************************************************
 * LVGL OBJECTS
 **********************************************************/
lv_obj_t *progress_arc;
lv_obj_t *status_label;
lv_obj_t *center_label;
lv_obj_t *preparing_label;
lv_obj_t *bottom_label;
lv_obj_t *temps_label;
lv_obj_t *temp_row;
lv_obj_t *nozzle_icon;
lv_obj_t *bed_icon;
lv_obj_t *nozzle_temp_label;
lv_obj_t *bed_temp_label;
lv_obj_t *detail_label;

void serviceDisplayDuringSetup(uint16_t waitMs = 2);
void showBootMessage(String title, String detail = "");
void normalizeTimeZoneConfig();
bool printerConfigured();
bool isValidIpv4(String value);

void backlightInit();
void backlightSetImmediate(uint8_t pct);
uint32_t backlightDutyForPercent(uint8_t pct);
uint8_t backlightPercentFromDuty(uint32_t duty);
void serviceBacklight();
uint8_t backlightTargetPercent(unsigned long now);
bool nightModeActive();
String backlightStatusText();
void printBacklightStatus();
void serviceButton();
void clearStoredConfig();
void mqttDisconnect();
void serviceDemo();
void serviceWifi();
void exitPortalMode();
void printTzStatus();
void printTzList(String query);
void setTimezoneFromSerial(String arg);
void setCustomPosix(String posix);
void printHeapStatus();
void setupTime();
void startDemo();
void stopDemo();
void demoAdvance();
void printDemoStatus();

/**********************************************************
 * TIME HELPER
 *
 * Vrací aktuální čas v sekundách.
 * Pokud ještě není synchronizovaný NTP čas,
 * použije millis().
 **********************************************************/
uint32_t currentSeconds() {
  time_t realNow = time(nullptr);
  return realNow > 100000 ? (uint32_t)realNow : millis() / 1000;
}

bool finishDisplayActive() {
  return finishDisplayUntilMs > 0 && (long)(finishDisplayUntilMs - millis()) >= 0;
}

/**********************************************************
 * LVGL DISPLAY FLUSH CALLBACK
 *
 * Přenáší vykreslený LVGL buffer na GC9A01A displej.
 **********************************************************/
void flush_cb(lv_display_t *display, const lv_area_t *area, uint8_t *px_map) {
  int32_t w = area->x2 - area->x1 + 1;
  int32_t h = area->y2 - area->y1 + 1;

  // Push the whole chunk in one SPI transfer (fewer per-row overheads than drawRGBBitmap).
  tft.startWrite();
  tft.setAddrWindow(area->x1, area->y1, (uint16_t)w, (uint16_t)h);
  tft.writePixels((uint16_t *)px_map, (uint32_t)w * (uint32_t)h);
  tft.endWrite();

  lv_display_flush_ready(display);
}

/**********************************************************
 * CONFIG LOAD
 *
 * Načte konfiguraci z NVS flash paměti ESP32.
 * Data přežijí restart i nahrání nového firmware,
 * pokud se nesmaže celá flash.
 **********************************************************/
void loadConfig() {
  prefs.begin("cbm", true);

  cfg.wifiSsid = prefs.getString("wifi_ssid", "");
  cfg.wifiPass = prefs.getString("wifi_pass", "");
  cfg.printerIp = prefs.getString("prn_ip", "");
  cfg.printerSerial = prefs.getString("prn_serial", "");
  cfg.printerAccessCode = prefs.getString("prn_code", "");
  cfg.otaPass = prefs.getString("ota_pass", "");
  cfg.webPass = prefs.getString("web_pass", "");
  cfg.tzName = prefs.getString("tz_name", defaultTzName);
  cfg.tzPosix = prefs.getString("tz_posix", defaultTzPosix);
  cfg.brightness = prefs.getUChar("bright_pct", 80);
  cfg.dimBrightness = prefs.getUChar("dim_pct", 15);
  cfg.dimTimeoutSec = prefs.getUShort("dim_sec", 60);
  cfg.nightMode = prefs.getBool("night_mode", true);
  prefs.end();

  normalizeTimeZoneConfig();

  if (cfg.brightness < 5 || cfg.brightness > 100) cfg.brightness = 80;
  if (cfg.dimBrightness > 100) cfg.dimBrightness = 100;
  if (cfg.dimBrightness > cfg.brightness) cfg.dimBrightness = cfg.brightness;
  if (cfg.dimTimeoutSec > 3600) cfg.dimTimeoutSec = 3600;

  if (cfg.webPass.length() < 8) {
    cfg.webPass = randomHex(6);
    prefs.begin("cbm", false);
    prefs.putString("web_pass", cfg.webPass);
    prefs.end();
  }
}

/**********************************************************
 * CONFIG SAVE
 *
 * Uloží konfiguraci do NVS flash paměti ESP32.
 **********************************************************/
void saveConfig() {
  prefs.begin("cbm", false);

  prefs.putString("wifi_ssid", cfg.wifiSsid);
  prefs.putString("wifi_pass", cfg.wifiPass);
  prefs.putString("prn_ip", cfg.printerIp);
  prefs.putString("prn_serial", cfg.printerSerial);
  prefs.putString("prn_code", cfg.printerAccessCode);
  prefs.putString("ota_pass", cfg.otaPass);
  prefs.putString("web_pass", cfg.webPass);
  prefs.putString("tz_name", cfg.tzName);
  prefs.putString("tz_posix", cfg.tzPosix);
  prefs.putUChar("bright_pct", cfg.brightness);
  prefs.putUChar("dim_pct", cfg.dimBrightness);
  prefs.putUShort("dim_sec", cfg.dimTimeoutSec);
  prefs.putBool("night_mode", cfg.nightMode);
  prefs.end();
}

/**********************************************************
 * WPS PAIRING (PBC)
 **********************************************************/
void onWifiWpsEvent(WiFiEvent_t event, arduino_event_info_t info) {
  (void)info;

  switch (event) {
    case ARDUINO_EVENT_WPS_ER_SUCCESS:
      wpsSucceeded = true;
      break;
    case ARDUINO_EVENT_WPS_ER_FAILED:
    case ARDUINO_EVENT_WPS_ER_TIMEOUT:
    case ARDUINO_EVENT_WPS_ER_PBC_OVERLAP:
      wpsFailed = true;
      break;
    default:
      break;
  }
}

bool startWps() {
  if (wpsActive) return true;

  Serial.println("Starting WPS PBC...");

  if (portalMode) {
    WiFi.softAPdisconnect(true);
    portalMode = false;
  } else {
    WiFi.disconnect(false, false);
  }

  WiFi.mode(WIFI_STA);

  wpsSucceeded = false;
  wpsFailed = false;
  wpsStartedMs = millis();

  esp_wps_config_t config;
  memset(&config, 0, sizeof(config));
  config.wps_type = WPS_TYPE_PBC;
  snprintf(config.factory_info.manufacturer, sizeof(config.factory_info.manufacturer), "ESPRESSIF");
  snprintf(config.factory_info.model_number, sizeof(config.factory_info.model_number), "%s", "ESP32-C3");
  snprintf(config.factory_info.model_name, sizeof(config.factory_info.model_name), "ESPRESSIF IOT");
  snprintf(config.factory_info.device_name, sizeof(config.factory_info.device_name), "ESP DEVICE");
  snprintf(config.pin, sizeof(config.pin), "00000000");

  esp_err_t err = esp_wifi_wps_enable(&config);
  if (err != ESP_OK) {
    Serial.printf("WPS enable failed: 0x%x (%s)\n", err, esp_err_to_name(err));
    return false;
  }

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
  err = esp_wifi_wps_start();
#else
  err = esp_wifi_wps_start(0);
#endif
  if (err != ESP_OK) {
    Serial.printf("WPS start failed: 0x%x (%s)\n", err, esp_err_to_name(err));
    esp_wifi_wps_disable();
    return false;
  }

  wpsActive = true;
  uiDirty = true;
  return true;
}

void serviceWps(bool restartOnFailure = true) {
  if (!wpsActive) return;

  if (wpsSucceeded) {
    esp_wifi_wps_disable();

    wifi_config_t conf;
    memset(&conf, 0, sizeof(conf));
    if (esp_wifi_get_config(WIFI_IF_STA, &conf) == ESP_OK && conf.sta.ssid[0] != 0) {
      cfg.wifiSsid = String((char *)conf.sta.ssid);
      cfg.wifiPass = String((char *)conf.sta.password);
      saveConfig();

      wpsActive = false;
      uiDirty = true;

      Serial.print("WPS success, SSID: ");
      Serial.println(cfg.wifiSsid);

      showBootMessage("WPS", "Connected");
      delay(800);
      ESP.restart();
      return;
    }

    wpsFailed = true;
  }

  if (wpsFailed || millis() - wpsStartedMs > wpsTimeoutMs) {
    esp_wifi_wps_disable();
    wpsActive = false;
    wpsSucceeded = false;
    wpsFailed = false;
    uiDirty = true;

    Serial.println("WPS failed or timed out");

    if (restartOnFailure) {
      showBootMessage("WPS", "Failed");
      delay(800);
      ESP.restart();
    }
  }
}

void handleSerialCommands() {
  static String command;

  while (Serial.available() > 0) {
    char c = (char)Serial.read();
    if (c == '\r') continue;

    if (c == '\n') {
      command.trim();
      String cmd = command;
      cmd.toLowerCase();

      if (cmd == "wps") {
        if (!startWps()) {
          Serial.println("WPS could not be started");
        }
      } else if (cmd == "pass") {
        Serial.print("Web UI login: ");
        Serial.print(webAuthUser);
        Serial.print(" / ");
        Serial.println(cfg.webPass);
      } else if (cmd.startsWith("pass ")) {
        String newPass = command.substring(5);
        newPass.trim();

        if (newPass.length() < 8) {
          Serial.println("Web UI password must be at least 8 characters");
        } else if (newPass.length() > 64) {
          Serial.println("Web UI password is too long (max 64)");
        } else {
          cfg.webPass = newPass;
          saveConfig();
          Serial.print("Web UI password updated: ");
          Serial.print(webAuthUser);
          Serial.print(" / ");
          Serial.println(cfg.webPass);
        }
      } else if (cmd == "bl" || cmd == "bl status" || cmd == "brightness") {
        printBacklightStatus();
      } else if (cmd.startsWith("bl ")) {
        String arg = cmd.substring(3);
        arg.trim();

        if (arg == "auto") {
          blOverridePct = -1;
          Serial.println("Backlight override cleared (automatic mode)");
        } else {
          bool digitsOnly = arg.length() > 0;
          for (size_t i = 0; i < arg.length(); i++) {
            if (arg[i] < '0' || arg[i] > '9') digitsOnly = false;
          }

          int pct = digitsOnly ? arg.toInt() : -1;
          if (pct >= 0 && pct <= 100) {
            blOverridePct = pct;
            Serial.print("Backlight override: ");
            Serial.print(pct);
            Serial.println("% (send 'bl auto' to restore automatic mode)");
          } else {
            Serial.println("Usage: bl [0-100|status|auto]");
          }
        }
      } else if (cmd == "demo") {
        printDemoStatus();
      } else if (cmd == "demo on") {
        startDemo();
      } else if (cmd == "demo off") {
        stopDemo();
      } else if (cmd == "demo next") {
        demoAdvance();
      } else if (cmd == "tz") {
        printTzStatus();
      } else if (cmd == "heap") {
        printHeapStatus();
      } else if (cmd == "tz list" || cmd.startsWith("tz list ")) {
        String filter = command.length() > 7 ? command.substring(7) : String("");
        filter.trim();
        printTzList(filter);
      } else if (cmd.startsWith("tz posix ")) {
        String posix = command.substring(9);
        posix.trim();
        setCustomPosix(posix);
      } else if (cmd.startsWith("tz ")) {
        String arg = command.substring(3);
        arg.trim();
        setTimezoneFromSerial(arg);
      } else if (cmd == "help") {
        Serial.println("Serial commands: wps, pass [new], tz [list|index|name|posix], bl [0-100|status|auto], demo [on|off|next], heap, help");
      } else if (cmd.length() > 0) {
        Serial.println("Unknown command. Try: help");
      }

      command = "";
    } else if (command.length() < 80) {
      command += c;
    }
  }
}

/**********************************************************
 * SERIAL DEMO MODE
 **********************************************************/
void resetPrinterDataForDemo() {
  data.phase = "";
  data.status = "";
  data.filament = "";
  data.finishTime = "";
  data.progress = NAN;
  data.nozzleTemp = NAN;
  data.bedTemp = NAN;
  data.currentLayer = NAN;
  data.totalLayers = NAN;
  data.printError = 0;
}

String demoFinishTime(unsigned long minutesAhead) {
  time_t now = time(nullptr);
  if (now < 100000) return "";

  now += (time_t)minutesAhead * 60;
  struct tm* t = localtime(&now);

  char buffer[8];
  snprintf(buffer, sizeof(buffer), "%02d:%02d", t->tm_hour, t->tm_min);
  return String(buffer);
}

void demoApplyStage() {
  unsigned long elapsed = millis() - demoStageStartMs;

  switch (demoStage) {
    case 0:  // Ready / clock
      resetPrinterDataForDemo();
      data.status = "idle";
      data.phase = "idle";
      data.filament = "PLA Basic";
      break;

    case 1:  // Preparing: bed preheating
      resetPrinterDataForDemo();
      data.status = "prepare";
      data.phase = "heatbed_preheating";
      data.filament = "PLA Basic";
      data.nozzleTemp = 160.0f;
      data.bedTemp = 25.0f + 35.0f * (float)elapsed / (float)demoStageDurations[1];
      break;

    case 2:  // Preparing: bed leveling
      resetPrinterDataForDemo();
      data.status = "prepare";
      data.phase = "auto_bed_leveling";
      data.filament = "PLA Basic";
      data.nozzleTemp = 210.0f;
      data.bedTemp = 60.0f;
      break;

    case 3: {  // Printing 0 -> 45%
      resetPrinterDataForDemo();
      data.status = "running";
      data.phase = "printing";
      data.filament = "PLA Basic";
      data.progress = 45.0f * (float)elapsed / (float)demoStageDurations[3];
      if (data.progress > 45.0f) data.progress = 45.0f;
      data.nozzleTemp = 245.0f;
      data.bedTemp = 60.0f;
      data.totalLayers = 120.0f;
      data.currentLayer = 1.0f + 53.0f * data.progress / 45.0f;
      unsigned long minutesAhead = 30UL - 29UL * elapsed / demoStageDurations[3];
      data.finishTime = demoFinishTime(minutesAhead);
      break;
    }

    case 4:  // Paused
      resetPrinterDataForDemo();
      data.status = "pause";
      data.phase = "printing";
      data.filament = "PLA Basic";
      data.progress = 45.0f;
      data.nozzleTemp = 245.0f;
      data.bedTemp = 60.0f;
      data.totalLayers = 120.0f;
      data.currentLayer = 54.0f;
      data.finishTime = demoFinishTime(20);
      break;

    case 5:  // Object detection
      resetPrinterDataForDemo();
      data.status = "pause";
      data.phase = "heatbed_surface_foreign_object_detection";
      data.filament = "PLA Basic";
      data.progress = 48.0f;
      data.nozzleTemp = 245.0f;
      data.bedTemp = 60.0f;
      data.totalLayers = 120.0f;
      data.currentLayer = 58.0f;
      data.finishTime = demoFinishTime(18);
      break;

    case 6:  // Failed
      resetPrinterDataForDemo();
      data.status = "failed";
      data.phase = "printing";
      data.filament = "PLA Basic";
      data.progress = 52.0f;
      data.nozzleTemp = 245.0f;
      data.bedTemp = 60.0f;
      data.totalLayers = 120.0f;
      data.currentLayer = 62.0f;
      data.printError = 50348044;
      break;

    case 7:  // Finish
      resetPrinterDataForDemo();
      data.status = "finish";
      data.phase = "idle";
      data.filament = "PLA Basic";
      data.progress = 100.0f;
      data.nozzleTemp = 190.0f;
      data.bedTemp = 45.0f;
      data.totalLayers = 120.0f;
      data.currentLayer = 120.0f;
      break;

    case 8:  // Offline
      resetPrinterDataForDemo();
      data.status = "offline";
      data.phase = "offline";
      break;
  }

  printerDataSeen = true;
  uiDirty = true;
}

void demoSetStage(uint8_t stage) {
  demoStage = (uint8_t)(stage % demoStageCount);
  demoStageStartMs = millis();
  demoApplyStage();

  Serial.print("Demo stage ");
  Serial.print((int)demoStage + 1);
  Serial.print("/");
  Serial.print(demoStageCount);
  Serial.print(": ");
  Serial.println(demoStageNames[demoStage]);
}

void demoAdvance() {
  if (!demoMode) {
    Serial.println("Demo mode is off. Send 'demo on' first.");
    return;
  }

  demoSetStage((uint8_t)(demoStage + 1));
}

void startDemo() {
  if (demoMode) {
    printDemoStatus();
    return;
  }

  demoMode = true;
  mqttDisconnect();
  finishDisplayUntilMs = 0;
  finishSeen = false;
  printWasActive = false;

  Serial.println("Demo mode ON (serial: demo next / demo off)");
  demoSetStage(0);
}

void stopDemo() {
  if (!demoMode) {
    Serial.println("Demo mode is already off");
    return;
  }

  demoMode = false;
  resetPrinterDataForDemo();
  printerDataSeen = false;
  finishDisplayUntilMs = 0;
  finishSeen = false;
  printWasActive = false;
  mqttAttemptCount = 0;
  mqttRetryDelayMs = 0;
  mqttLastAttemptMs = 0;
  uiDirty = true;

  Serial.println("Demo mode OFF");
}

void printDemoStatus() {
  if (!demoMode) {
    Serial.println("Demo mode is off. Usage: demo on | demo off | demo next");
    return;
  }

  Serial.print("Demo mode ON, stage ");
  Serial.print((int)demoStage + 1);
  Serial.print("/");
  Serial.print(demoStageCount);
  Serial.print(": ");
  Serial.println(demoStageNames[demoStage]);
}

void serviceDemo() {
  if (!demoMode) return;

  unsigned long elapsed = millis() - demoStageStartMs;
  if (elapsed >= demoStageDurations[demoStage]) {
    demoSetStage((uint8_t)(demoStage + 1));
    return;
  }

  // Stages with live values: preheat ramp and printing progress.
  if (demoStage == 1 || demoStage == 3) {
    demoApplyStage();
  }
}

/**********************************************************
 * BOOT BUTTON ACTIONS
 **********************************************************/
void clearStoredConfig() {
  prefs.begin("cbm", false);
  prefs.clear();
  prefs.end();
}

void resetDeviceWithFactoryDefaults() {
  clearStoredConfig();
  Serial.println("Factory reset done, restarting...");
  delay(150);
  ESP.restart();
}

void startFactoryResetConfirm() {
  factoryConfirmPending = true;
  factoryConfirmDeadlineMs = millis() + btnConfirmTimeoutMs;
  uiDirty = true;

  Serial.println("Factory reset requested: short press to confirm, long press to cancel");
}

void requestMqttReconnectNow() {
  mqttAttemptCount = 0;
  mqttRetryDelayMs = 0;
  mqttLastAttemptMs = 0;
  mqttDisconnect();
  uiDirty = true;
}

void handleBootSingleClick() {
  if (wpsActive) {
    Serial.println("Button: WPS already running");
    return;
  }

  if (portalMode || cfg.wifiSsid.isEmpty()) {
    Serial.println("Button: starting WPS");
    startWps();
    uiDirty = true;
    return;
  }

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Button: WiFi reconnect");
    wifiLastAttemptMs = 0;
    wifiRetryDelayMs = wifiRetryMinMs;
    uiDirty = true;
    return;
  }

  if (!demoMode && printerConfigured() && !mqttConnected) {
    Serial.println("Button: MQTT reconnect now");
    requestMqttReconnectNow();
    return;
  }

  Serial.println("Button: wake display");
  blLastActivityMs = millis();
}

void handleBootDoubleClick() {
  if (wpsActive) {
    Serial.println("Button: WPS already running");
    return;
  }

  Serial.println("Button: starting WPS");
  startWps();
  uiDirty = true;
}

void handleBootRelease(unsigned long now, unsigned long heldMs) {
  if (factoryConfirmPending) {
    if (heldMs >= btnLongPressMs) {
      factoryConfirmPending = false;
      uiDirty = true;
      Serial.println("Factory reset cancelled");
    } else {
      resetDeviceWithFactoryDefaults();
    }
    return;
  }

  if (heldMs >= btnVeryLongPressMs) {
    startFactoryResetConfirm();
    return;
  }

  if (heldMs >= btnLongPressMs) {
    Serial.println("Button: restart");
    delay(100);
    ESP.restart();
    return;
  }

  if (btnClickCount == 0) {
    btnClickCount = 1;
    btnLastReleaseMs = now;
  } else {
    btnClickCount = 0;
    handleBootDoubleClick();
  }
}

void serviceButton() {
  unsigned long now = millis();

  if (factoryConfirmPending && (long)(factoryConfirmDeadlineMs - now) < 0) {
    factoryConfirmPending = false;
    uiDirty = true;
    Serial.println("Factory reset confirmation timed out");
  }

  bool raw = (digitalRead(BTN_BOOT_PIN) == LOW);
  if (raw != btnRawPressed) {
    btnRawPressed = raw;
    btnRawChangedMs = now;
  }

  if (raw != btnPressed && now - btnRawChangedMs >= btnDebounceMs) {
    btnPressed = raw;

    if (btnPressed) {
      btnPressStartMs = now;
    } else {
      handleBootRelease(now, now - btnPressStartMs);
    }
  }

  if (btnClickCount == 1 && !btnPressed && now - btnLastReleaseMs >= btnDoubleClickMs) {
    btnClickCount = 0;
    handleBootSingleClick();
  }
}

/**********************************************************
 * WEB CONFIGURATION PAGE
 *
 * Hlavní konfigurační stránka zařízení.
 **********************************************************/
String htmlEscape(String value) {
  value.replace("&", "&amp;");
  value.replace("\"", "&quot;");
  value.replace("'", "&#39;");
  value.replace("<", "&lt;");
  value.replace(">", "&gt;");
  return value;
}

String jsonEscape(String value) {
  value.replace("\\", "\\\\");
  value.replace("\"", "\\\"");
  value.replace("\n", "\\n");
  value.replace("\r", "\\r");
  value.replace("\t", "\\t");
  return value;
}

/**********************************************************
 * TIME ZONE TABLE
 *
 * Single source of truth: the firmware resolves names from
 * this table and the web UI list is generated from it.
 * POSIX TZ strings verified against IANA tz database.
 **********************************************************/
struct TzOption {
  const char* label;
  const char* region;
  const char* keywords;
  const char* posix;
};

const TzOption tzOptions[] = {
  {"UTC-11 - American Samoa, Niue", "Pacific", "american samoa niue midway no daylight saving", "SST11"},
  {"UTC-10 - Hawaii", "Americas / Pacific", "hawaii honolulu tahiti cook islands french polynesia no daylight saving", "HST10"},
  {"UTC-9:30 - Marquesas Islands", "Pacific", "marquesas islands french polynesia", "<-0930>9:30"},
  {"UTC-9 - Alaska", "Americas", "alaska anchorage juneau gambier", "AKST9AKDT,M3.2.0,M11.1.0"},
  {"UTC-8 - USA/Canada Pacific", "Americas", "usa canada pacific california washington oregon british columbia vancouver los angeles seattle san francisco", "PST8PDT,M3.2.0,M11.1.0"},
  {"UTC-7 - USA/Canada Mountain", "Americas", "usa canada mountain colorado alberta denver calgary salt lake city edmonton", "MST7MDT,M3.2.0,M11.1.0"},
  {"UTC-7 - Arizona no DST", "Americas", "arizona phoenix sonora no daylight saving", "MST7"},
  {"UTC-6 - USA/Canada Central", "Americas", "usa canada central texas illinois manitoba chicago dallas houston minneapolis winnipeg", "CST6CDT,M3.2.0,M11.1.0"},
  {"UTC-6 - Mexico, Saskatchewan (no DST)", "Americas", "mexico mexico city monterrey guadalajara saskatchewan regina no daylight saving", "CST6"},
  {"UTC-5 - USA/Canada Eastern", "Americas", "usa canada eastern florida new york ontario quebec toronto ottawa montreal miami atlanta boston", "EST5EDT,M3.2.0,M11.1.0"},
  {"UTC-5 - Peru, Colombia, Ecuador, Caribbean (no DST)", "Americas", "peru lima colombia bogota ecuador quito jamaica panama cancun no daylight saving", "EST5"},
  {"UTC-4 - Canada Atlantic", "Americas", "atlantic canada nova scotia new brunswick prince edward island halifax", "AST4ADT,M3.2.0,M11.1.0"},
  {"UTC-4 - Caribbean, Bolivia, Venezuela (no DST)", "Americas", "puerto rico dominican republic haiti bolivia venezuela guyana barbados aruba no daylight saving", "AST4"},
  {"UTC-4 - Chile (DST)", "Americas", "chile santiago", "<-04>4<-03>,M9.1.6/24,M4.1.6/24"},
  {"UTC-3:30 - Newfoundland", "Americas", "newfoundland canada st johns", "NST3:30NDT,M3.2.0,M11.1.0"},
  {"UTC-3 - Brazil, Argentina", "Americas", "brazil argentina uruguay buenos aires sao paulo rio de janeiro montevideo no daylight saving", "<-03>3"},
  {"UTC-2 - Fernando de Noronha, South Georgia", "Atlantic", "fernando de noronha south georgia", "<-02>2"},
  {"UTC-1 - Cape Verde (no DST)", "Atlantic", "cape verde cabo verde no daylight saving", "<-01>1"},
  {"UTC-1 - Azores (DST)", "Atlantic", "azores portugal", "<-01>1<+00>,M3.5.0/0,M10.5.0/1"},
  {"UTC - United Kingdom, Ireland, Portugal", "Europe / Atlantic", "uk united kingdom britain ireland portugal london dublin lisbon canary islands madeira faroe", "GMT0BST,M3.5.0/1,M10.5.0/2"},
  {"UTC - Iceland, Ghana, Senegal", "Europe / Africa", "iceland reykjavik ghana accra senegal dakar sierra leone monrovia no daylight saving", "UTC0"},
  {"UTC+1 - Czech Republic, Germany, France, Italy", "Europe", "czech republic prague germany berlin france paris italy rome spain madrid netherlands amsterdam belgium brussels austria vienna poland warsaw switzerland zurich sweden stockholm norway oslo denmark copenhagen hungary budapest slovakia croatia slovenia serbia", "CET-1CEST,M3.5.0,M10.5.0/3"},
  {"UTC+1 - West Africa, Algeria (no DST)", "Africa", "west africa lagos nigeria algeria algiers tunisia tunis angola luanda cameroon chad niger no daylight saving", "WAT-1"},
  {"UTC+2 - Finland, Ukraine, Greece (DST)", "Europe", "finland helsinki ukraine kyiv greece athens romania bucharest bulgaria sofia baltics estonia latvia lithuania", "EET-2EEST,M3.5.0/3,M10.5.0/4"},
  {"UTC+2 - Egypt (DST)", "Africa / Middle East", "egypt cairo", "EET-2EEST,M4.5.5/0,M10.5.4/24"},
  {"UTC+2 - South Africa, Kaliningrad (no DST)", "Africa / Europe", "south africa johannesburg cape town pretoria kaliningrad harare zimbabwe maputo lusaka no daylight saving", "SAST-2"},
  {"UTC+3 - Turkey, Saudi Arabia, Moscow", "Europe / Middle East", "turkey istanbul saudi arabia riyadh qatar kuwait iraq moscow russia belarus minsk east africa nairobi kenya ethiopia tanzania madagascar no daylight saving", "<+03>-3"},
  {"UTC+3:30 - Iran", "Middle East", "iran tehran no daylight saving", "<-0330>-3:30"},
  {"UTC+4 - UAE, Oman, Georgia", "Middle East / Asia", "uae united arab emirates dubai abu dhabi oman muscat georgia tbilisi armenia yerevan azerbaijan baku samara no daylight saving", "<+04>-4"},
  {"UTC+4:30 - Afghanistan", "Asia", "afghanistan kabul", "<+0430>-4:30"},
  {"UTC+5 - Pakistan, Kazakhstan", "Asia", "pakistan karachi kazakhstan almaty uzbekistan tashkent tajikistan dushanbe yekaterinburg no daylight saving", "PKT-5"},
  {"UTC+5:30 - India, Sri Lanka", "Asia", "india delhi mumbai kolkata chennai colombo sri lanka", "IST-5:30"},
  {"UTC+5:45 - Nepal", "Asia", "nepal kathmandu", "<+0545>-5:45"},
  {"UTC+6 - Bangladesh, Kazakhstan", "Asia", "bangladesh dhaka kazakhstan astana bishkek kyrgyzstan omsk no daylight saving", "<+06>-6"},
  {"UTC+6:30 - Myanmar", "Asia", "myanmar yangon burma cocos islands", "<+0630>-6:30"},
  {"UTC+7 - Thailand, Vietnam, Western Indonesia", "Asia", "thailand bangkok vietnam hanoi ho chi minh cambodia laos western indonesia jakarta krasnoyarsk novokuznetsk", "<+07>-7"},
  {"UTC+8 - China, Singapore, Western Australia", "Asia / Australia", "china singapore malaysia philippines taiwan hong kong western australia perth beijing shanghai ulaanbaatar bali irkutsk no daylight saving", "CST-8"},
  {"UTC+9 - Japan, South Korea", "Asia", "japan tokyo korea seoul yakutsk amur eastern indonesia no daylight saving", "JST-9"},
  {"UTC+9:30 - Central Australia", "Australia", "central australia adelaide south australia broken hill", "ACST-9:30ACDT,M10.1.0,M4.1.0/3"},
  {"UTC+9:30 - Darwin, Northern Territory (no DST)", "Australia", "darwin northern territory alice springs no daylight saving", "ACST-9:30"},
  {"UTC+10 - Eastern Australia", "Australia / Pacific", "eastern australia sydney melbourne canberra hobart tasmania victoria new south wales", "AEST-10AEDT,M10.1.0,M4.1.0/3"},
  {"UTC+10 - Queensland, Vladivostok (no DST)", "Australia / Asia", "queensland brisbane gold coast vladivostok khabarovsk no daylight saving", "AEST-10"},
  {"UTC+10:30 - Lord Howe Island", "Australia", "lord howe island", "LHST-10:30LHDT-11,M10.1.0/2,M4.1.0/2"},
  {"UTC+11 - Solomon Islands, New Caledonia", "Pacific", "solomon islands new caledonia vanuatu port vila no daylight saving", "<+11>-11"},
  {"UTC+12 - New Zealand", "Pacific", "new zealand auckland wellington christchurch", "NZST-12NZDT,M9.5.0,M4.1.0/3"},
  {"UTC+12 - Fiji, Kamchatka (no DST)", "Pacific / Asia", "fiji suva kamchatka marshall islands majuro tuvalu no daylight saving", "<+12>-12"},
  {"UTC+12:45 - Chatham Islands", "Pacific", "chatham islands new zealand", "CHAST-12:45CHADT-13:45,M9.5.0/2:45,M4.1.0/3:45"},
  {"UTC+13 - Samoa, Tonga", "Pacific", "samoa tonga apia nuku alofa no daylight saving", "<+13>-13"},
  {"UTC+14 - Kiribati Line Islands", "Pacific", "kiribati kiritimati line islands", "<+14>-14"},
  {"UTC", "Universal", "utc gmt zulu universal", "UTC0"},
  {"Custom", "Advanced", "manual custom posix", ""},
};

const size_t tzOptionCount = sizeof(tzOptions) / sizeof(tzOptions[0]);

struct TzAlias {
  const char* from;
  const char* to;
};

const TzAlias tzAliases[] = {
  // Legacy labels from earlier firmware versions.
  {"UTC-6 - USA/Canada Central, Mexico", "UTC-6 - USA/Canada Central"},
  {"UTC-5 - USA/Canada Eastern, Caribbean", "UTC-5 - USA/Canada Eastern"},
  {"UTC-4 - Canada Atlantic, Caribbean", "UTC-4 - Canada Atlantic"},
  {"UTC-1 - Cape Verde, Azores", "UTC-1 - Cape Verde (no DST)"},
  {"UTC+2 - Finland, Ukraine, Greece, Egypt, South Africa", "UTC+2 - Finland, Ukraine, Greece (DST)"},
  {"UTC+12 - New Zealand, Fiji", "UTC+12 - New Zealand"},

  // IANA time zone names.
  {"Europe/Prague", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Berlin", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Paris", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Rome", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Madrid", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Amsterdam", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Brussels", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Vienna", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Warsaw", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Zurich", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Stockholm", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Oslo", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Copenhagen", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Budapest", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Bratislava", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Ljubljana", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Zagreb", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/Belgrade", "UTC+1 - Czech Republic, Germany, France, Italy"},
  {"Europe/London", "UTC - United Kingdom, Ireland, Portugal"},
  {"Europe/Dublin", "UTC - United Kingdom, Ireland, Portugal"},
  {"Europe/Lisbon", "UTC - United Kingdom, Ireland, Portugal"},
  {"Atlantic/Reykjavik", "UTC - Iceland, Ghana, Senegal"},
  {"Europe/Helsinki", "UTC+2 - Finland, Ukraine, Greece (DST)"},
  {"Europe/Kyiv", "UTC+2 - Finland, Ukraine, Greece (DST)"},
  {"Europe/Kiev", "UTC+2 - Finland, Ukraine, Greece (DST)"},
  {"Europe/Athens", "UTC+2 - Finland, Ukraine, Greece (DST)"},
  {"Europe/Bucharest", "UTC+2 - Finland, Ukraine, Greece (DST)"},
  {"Europe/Sofia", "UTC+2 - Finland, Ukraine, Greece (DST)"},
  {"Europe/Riga", "UTC+2 - Finland, Ukraine, Greece (DST)"},
  {"Europe/Tallinn", "UTC+2 - Finland, Ukraine, Greece (DST)"},
  {"Europe/Vilnius", "UTC+2 - Finland, Ukraine, Greece (DST)"},
  {"Europe/Moscow", "UTC+3 - Turkey, Saudi Arabia, Moscow"},
  {"Europe/Istanbul", "UTC+3 - Turkey, Saudi Arabia, Moscow"},
  {"America/New_York", "UTC-5 - USA/Canada Eastern"},
  {"America/Toronto", "UTC-5 - USA/Canada Eastern"},
  {"America/Detroit", "UTC-5 - USA/Canada Eastern"},
  {"America/Chicago", "UTC-6 - USA/Canada Central"},
  {"America/Winnipeg", "UTC-6 - USA/Canada Central"},
  {"America/Denver", "UTC-7 - USA/Canada Mountain"},
  {"America/Edmonton", "UTC-7 - USA/Canada Mountain"},
  {"America/Los_Angeles", "UTC-8 - USA/Canada Pacific"},
  {"America/Vancouver", "UTC-8 - USA/Canada Pacific"},
  {"America/Phoenix", "UTC-7 - Arizona no DST"},
  {"America/Mexico_City", "UTC-6 - Mexico, Saskatchewan (no DST)"},
  {"America/Monterrey", "UTC-6 - Mexico, Saskatchewan (no DST)"},
  {"America/Lima", "UTC-5 - Peru, Colombia, Ecuador, Caribbean (no DST)"},
  {"America/Bogota", "UTC-5 - Peru, Colombia, Ecuador, Caribbean (no DST)"},
  {"America/Halifax", "UTC-4 - Canada Atlantic"},
  {"America/Puerto_Rico", "UTC-4 - Caribbean, Bolivia, Venezuela (no DST)"},
  {"America/Santiago", "UTC-4 - Chile (DST)"},
  {"America/Sao_Paulo", "UTC-3 - Brazil, Argentina"},
  {"Africa/Lagos", "UTC+1 - West Africa, Algeria (no DST)"},
  {"Africa/Cairo", "UTC+2 - Egypt (DST)"},
  {"Africa/Johannesburg", "UTC+2 - South Africa, Kaliningrad (no DST)"},
  {"Asia/Tehran", "UTC+3:30 - Iran"},
  {"Asia/Dubai", "UTC+4 - UAE, Oman, Georgia"},
  {"Asia/Kolkata", "UTC+5:30 - India, Sri Lanka"},
  {"Asia/Kathmandu", "UTC+5:45 - Nepal"},
  {"Asia/Dhaka", "UTC+6 - Bangladesh, Kazakhstan"},
  {"Asia/Yangon", "UTC+6:30 - Myanmar"},
  {"Asia/Bangkok", "UTC+7 - Thailand, Vietnam, Western Indonesia"},
  {"Asia/Shanghai", "UTC+8 - China, Singapore, Western Australia"},
  {"Asia/Singapore", "UTC+8 - China, Singapore, Western Australia"},
  {"Asia/Hong_Kong", "UTC+8 - China, Singapore, Western Australia"},
  {"Asia/Tokyo", "UTC+9 - Japan, South Korea"},
  {"Australia/Adelaide", "UTC+9:30 - Central Australia"},
  {"Australia/Darwin", "UTC+9:30 - Darwin, Northern Territory (no DST)"},
  {"Australia/Sydney", "UTC+10 - Eastern Australia"},
  {"Australia/Melbourne", "UTC+10 - Eastern Australia"},
  {"Australia/Brisbane", "UTC+10 - Queensland, Vladivostok (no DST)"},
  {"Australia/Lord_Howe", "UTC+10:30 - Lord Howe Island"},
  {"Pacific/Auckland", "UTC+12 - New Zealand"},
  {"Pacific/Chatham", "UTC+12:45 - Chatham Islands"},
  {"Pacific/Fiji", "UTC+12 - Fiji, Kamchatka (no DST)"},
  {"Pacific/Apia", "UTC+13 - Samoa, Tonga"},
};

const size_t tzAliasCount = sizeof(tzAliases) / sizeof(tzAliases[0]);

String resolveTzLabel(String name) {
  for (size_t i = 0; i < tzOptionCount; i++) {
    if (name == tzOptions[i].label) return name;
  }

  for (size_t i = 0; i < tzAliasCount; i++) {
    if (name == tzAliases[i].from) return String(tzAliases[i].to);
  }

  return "";
}

String posixTzForName(String name) {
  if (name == "Custom") return "";

  for (size_t i = 0; i < tzOptionCount; i++) {
    if (name == tzOptions[i].label) return String(tzOptions[i].posix);
  }

  return "";
}

void handleTzOptions() {
  if (!requireWebAccess(true)) return;

  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "application/json", "");

  String chunk;
  chunk.reserve(1024);
  chunk += '[';

  for (size_t i = 0; i < tzOptionCount; i++) {
    if (i > 0) chunk += ',';
    chunk += "{\"label\":\"";
    chunk += jsonEscape(String(tzOptions[i].label));
    chunk += "\",\"region\":\"";
    chunk += jsonEscape(String(tzOptions[i].region));
    chunk += "\",\"keywords\":\"";
    chunk += jsonEscape(String(tzOptions[i].keywords));
    chunk += "\",\"posix\":\"";
    chunk += jsonEscape(String(tzOptions[i].posix));
    chunk += "\"}";

    if (chunk.length() >= 768) {
      server.sendContent(chunk);
      chunk = "";
    }
  }

  chunk += ']';
  server.sendContent(chunk);
  server.sendContent("");
}

void normalizeTimeZoneConfig() {
  cfg.tzName.trim();
  cfg.tzPosix.trim();

  if (cfg.tzName.isEmpty()) {
    cfg.tzName = defaultTzName;
  }

  if (cfg.tzName != "Custom") {
    String resolved = resolveTzLabel(cfg.tzName);
    if (resolved.isEmpty()) {
      cfg.tzName = defaultTzName;
    } else {
      cfg.tzName = resolved;
    }

    String mapped = posixTzForName(cfg.tzName);
    if (!mapped.isEmpty()) {
      cfg.tzPosix = mapped;
    } else {
      cfg.tzName = defaultTzName;
      cfg.tzPosix = defaultTzPosix;
    }
  }

  if (cfg.tzPosix.isEmpty()) {
    cfg.tzName = defaultTzName;
    cfg.tzPosix = defaultTzPosix;
  }
}

/**********************************************************
 * TIME ZONE SERIAL COMMANDS
 *
 * tz                              show current zone
 * tz list [filter]                numbered list of zones
 * tz <index>                      set by list index
 * tz <name|IANA|keyword>          set by exact match or unique search
 * tz posix <POSIX string>         set Custom POSIX TZ
 **********************************************************/
bool tzMatchesQuery(size_t index, const String &queryLower) {
  String text = String(tzOptions[index].label) + " " + tzOptions[index].region + " " + tzOptions[index].keywords + " " + tzOptions[index].posix;
  text.toLowerCase();
  return text.indexOf(queryLower) >= 0;
}

void printTzOption(size_t index) {
  Serial.print(index + 1);
  Serial.print(". ");
  Serial.print(tzOptions[index].label);
  Serial.print(" [");
  Serial.print(tzOptions[index].posix);
  Serial.println("]");
}

void printTzStatus() {
  Serial.print("Time zone: ");
  Serial.print(cfg.tzName);
  Serial.print(" [");
  Serial.print(cfg.tzPosix);
  Serial.print("]");

  time_t now = time(nullptr);
  if (now > 100000) {
    struct tm* t = localtime(&now);
    char buffer[24];
    snprintf(buffer, sizeof(buffer), ", local time %02d:%02d", t->tm_hour, t->tm_min);
    Serial.print(buffer);
  }

  Serial.println();
  Serial.println("Usage: tz list [filter] | tz <index|name|IANA|keyword> | tz posix <POSIX>");
}

void printHeapStatus() {
  Serial.print("Heap: free=");
  Serial.print(ESP.getFreeHeap());
  Serial.print(" bytes, min free since boot=");
  Serial.print(ESP.getMinFreeHeap());
  Serial.print(" bytes, max alloc block=");
  Serial.print(ESP.getMaxAllocHeap());
  Serial.println(" bytes");
}

void printTzList(String query) {
  String q = query;
  q.trim();
  q.toLowerCase();

  size_t shown = 0;
  for (size_t i = 0; i < tzOptionCount; i++) {
    if (q.length() > 0 && !tzMatchesQuery(i, q)) continue;
    printTzOption(i);
    shown++;
  }

  if (shown == 0) {
    Serial.println("No matching time zones");
  } else {
    Serial.print(shown);
    Serial.println(" time zones (apply with: tz <number>)");
  }
}

void applyTzLabel(String label) {
  cfg.tzName = label;
  normalizeTimeZoneConfig();
  saveConfig();
  setupTime();
  uiDirty = true;

  Serial.print("Time zone set: ");
  Serial.print(cfg.tzName);
  Serial.print(" [");
  Serial.print(cfg.tzPosix);
  Serial.println("]");
}

void setCustomPosix(String posix) {
  if (posix.length() == 0 || posix.length() > 64) {
    Serial.println("POSIX TZ must be 1-64 characters");
    return;
  }

  for (size_t i = 0; i < posix.length(); i++) {
    char c = posix[i];
    bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '+' || c == '-' || c == ':' || c == ',' || c == '.' || c == '<' ||
              c == '>' || c == '/';
    if (!ok) {
      Serial.println("Invalid character in POSIX TZ");
      return;
    }
  }

  cfg.tzName = "Custom";
  cfg.tzPosix = posix;
  saveConfig();
  setupTime();
  uiDirty = true;

  Serial.print("Time zone set: Custom [");
  Serial.print(cfg.tzPosix);
  Serial.println("]");
}

void setTimezoneFromSerial(String arg) {
  arg.trim();
  if (arg.length() == 0) {
    printTzStatus();
    return;
  }

  String lowerArg = arg;
  lowerArg.toLowerCase();

  bool digitsOnly = true;
  for (size_t i = 0; i < arg.length(); i++) {
    if (arg[i] < '0' || arg[i] > '9') digitsOnly = false;
  }

  if (digitsOnly) {
    int idx = arg.toInt();
    if (idx < 1 || idx > (int)tzOptionCount) {
      Serial.print("Index out of range 1-");
      Serial.println(tzOptionCount);
      return;
    }

    size_t i = (size_t)idx - 1;
    if (strcmp(tzOptions[i].label, "Custom") == 0) {
      Serial.println("Custom: use 'tz posix <POSIX>'");
      return;
    }

    applyTzLabel(String(tzOptions[i].label));
    return;
  }

  // Exact label or alias (IANA name, legacy label), case-insensitive.
  for (size_t i = 0; i < tzOptionCount; i++) {
    String lowerLabel = String(tzOptions[i].label);
    lowerLabel.toLowerCase();
    if (lowerLabel == lowerArg) {
      if (strcmp(tzOptions[i].label, "Custom") == 0) {
        Serial.println("Custom: use 'tz posix <POSIX>'");
        return;
      }
      applyTzLabel(String(tzOptions[i].label));
      return;
    }
  }

  for (size_t i = 0; i < tzAliasCount; i++) {
    String aliasFrom = String(tzAliases[i].from);
    aliasFrom.toLowerCase();
    if (aliasFrom == lowerArg) {
      applyTzLabel(String(tzAliases[i].to));
      return;
    }
  }

  // Unique keyword/city search.
  size_t matches = 0;
  size_t lastMatch = 0;
  for (size_t i = 0; i < tzOptionCount; i++) {
    if (strcmp(tzOptions[i].label, "Custom") == 0) continue;
    if (tzMatchesQuery(i, lowerArg)) {
      matches++;
      lastMatch = i;
    }
  }

  if (matches == 1) {
    applyTzLabel(String(tzOptions[lastMatch].label));
    return;
  }

  if (matches == 0) {
    Serial.println("Time zone not found. Use: tz list [filter]");
    return;
  }

  Serial.print(matches);
  Serial.println(" matches, refine or use index:");

  size_t shown = 0;
  for (size_t i = 0; i < tzOptionCount && shown < 10; i++) {
    if (strcmp(tzOptions[i].label, "Custom") == 0) continue;
    if (tzMatchesQuery(i, lowerArg)) {
      printTzOption(i);
      shown++;
    }
  }

  if (matches > shown) {
    Serial.print("... ");
    Serial.print(matches - shown);
    Serial.println(" more (use: tz list <filter>)");
  }
}

bool isValidIpv4(String value) {
  int parts = 0;
  int current = 0;
  bool hasDigit = false;

  for (size_t i = 0; i < value.length(); i++) {
    char c = value[i];
    if (c == '.') {
      if (!hasDigit) return false;
      parts++;
      current = 0;
      hasDigit = false;
      if (parts > 3) return false;
    } else if (c >= '0' && c <= '9') {
      current = current * 10 + (c - '0');
      if (current > 255) return false;
      hasDigit = true;
    } else {
      return false;
    }
  }

  return parts == 3 && hasDigit;
}

String htmlPage() {
  String page = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Circle A1 Monitor</title>
<style>
body{background:#111;color:white;font-family:-apple-system,BlinkMacSystemFont,sans-serif;padding:20px;}
.card{max-width:550px;margin:auto;background:#1c1c1e;padding:20px;border-radius:18px;}
input,select{width:100%;padding:12px;margin-top:5px;margin-bottom:10px;border-radius:10px;border:none;background:#2c2c2e;color:white;box-sizing:border-box;}
button{width:100%;padding:14px;border:none;border-radius:12px;background:#00AE42;color:white;font-size:18px;font-weight:bold;margin-top:10px;}
button.secondary{background:#3a3a3c;font-size:15px;padding:11px;}
a{color:#00AE42;text-decoration:none;}
a.danger{color:#ff453a;}
label{display:block;margin-top:10px;}
.small{color:#aaa;font-size:14px;line-height:1.4;}
.status{color:#aaa;font-size:13px;min-height:18px;margin-top:6px;}
.suggestions{display:none;background:#2c2c2e;border:1px solid #444;border-radius:10px;margin-top:-4px;margin-bottom:10px;max-height:320px;overflow-y:auto;}
.suggestion{padding:10px 12px;border-bottom:1px solid #3a3a3c;cursor:pointer;word-break:break-word;}
.suggestion:last-child{border-bottom:none;}
.suggestion:hover{background:#3a3a3c;}
.suggestion small{display:block;color:#aaa;margin-top:3px;}
.links{margin-top:18px;display:flex;gap:14px;flex-wrap:wrap;}
.linklike{width:auto;padding:0;margin:0;background:none;border:none;color:#00AE42;font:inherit;font-weight:400;cursor:pointer;}
</style>
</head>
<body>
<div class="card">
<h2>Circle A1 Monitor</h2>
<p class="small">Firmware: %FW_DISPLAY_VERSION%</p>

<form action="/save" method="POST">
<input type="hidden" name="csrf" value="%CSRF%">

<label>WiFi SSID</label>
<input id="wifi_ssid" name="wifi_ssid" value="%WIFI_SSID%">
<div id="wifi_suggestions" class="suggestions"></div>
<button class="secondary" type="button" onclick="scanWifi()">Scan WiFi</button>
<div id="wifi_status" class="status"></div>
<button class="secondary" type="button" onclick="startWps()">Connect using WPS (PBC)</button>
<p class="small">Click, then press the WPS button on your router within 2 minutes (2.4 GHz). The access point will shut down and progress is shown on the device display.</p>

<label>WiFi Password</label>
<input id="wifi_pass" name="wifi_pass" type="password" value="" placeholder="Leave blank to keep current">
<button class="secondary" type="button" onclick="togglePassword('wifi_pass',this)">Show password</button>

<label>Printer IP</label>
<input name="prn_ip" value="%PRN_IP%" placeholder="192.168.1.50">

<label>Printer Serial</label>
<input name="prn_serial" value="%PRN_SERIAL%" placeholder="0123456789ABCDE">

<label>Printer Access Code</label>
<input id="prn_code" name="prn_code" type="password" value="" placeholder="Leave blank to keep current">
<button class="secondary" type="button" onclick="togglePassword('prn_code',this)">Show code</button>
<p class="small">Local MQTT (port 8883) must be reachable from the device. The printer stays in cloud mode and Bambu Handy keeps working.</p>

<label>OTA Password</label>
<input id="ota_pass" name="ota_pass" type="password" value="" placeholder="Leave blank to keep current">
<button class="secondary" type="button" onclick="togglePassword('ota_pass',this)">Show password</button>
<p class="small">OTA status: %OTA_STATUS%</p>
<label style="display:flex;align-items:center;gap:8px;margin-top:6px;"><input type="checkbox" name="ota_disable" value="1" style="width:auto;margin:0"> Disable OTA updates</label>

<label>Web UI Password</label>
<input id="web_pass" name="web_pass" type="password" value="" placeholder="New password (leave blank to keep current)">
<button class="secondary" type="button" onclick="togglePassword('web_pass',this)">Show password</button>
<p class="small">User name: <b>admin</b>. Minimum 8 characters. Shown on the device display during setup.</p>

<label>Display Brightness (%)</label>
<input name="bright_pct" type="number" min="5" max="100" value="%BRIGHT_PCT%">

<label>Dim Brightness (%)</label>
<input name="dim_pct" type="number" min="0" max="100" value="%DIM_PCT%">

<label>Dim After (seconds)</label>
<input name="dim_sec" type="number" min="0" max="3600" value="%DIM_SEC%">
<p class="small">Backlight PWM on GPIO 5. Dimming applies to the Ready/clock screen and to service screens (MQTT Link, WiFi Lost, etc.) after the timeout; printing and setup screens stay at full brightness. 0 = never dim.</p>
<label style="display:flex;align-items:center;gap:8px;margin-top:6px;"><input type="checkbox" name="night_mode" value="1" style="width:auto;margin:0" %NIGHT_CHECKED%> Night mode (Ready screen dimmed 22:00-07:00)</label>

<label>Time Zone</label>
<input id="tz_name" name="tz_name" value="%TZ_NAME%" autocomplete="off">
<div id="tz_suggestions" class="suggestions"></div>

<label>POSIX Time Zone</label>
<input id="tz_posix" name="tz_posix" value="%TZ_POSIX%">
<p class="small">Used for clock and finish time conversion. Choose Custom to edit manually.</p>


<button type="submit">Save and Restart</button>
</form>

<div class="links">
<a href="/diagnostics">Diagnostics</a>
<form action="/restart" method="POST" style="display:inline">
<input type="hidden" name="csrf" value="%CSRF%">
<button type="submit" class="linklike">Restart device</button>
</form>
<a class="danger" href="/factory-reset">Factory reset</a>
</div>

</div>

<script>
const CSRF='%CSRF%';
function togglePassword(id,button){
  const input=document.getElementById(id);
  if(input.type==='password'){
    input.type='text';
    button.textContent='Hide';
  }else{
    input.type='password';
    button.textContent=id==='prn_code'?'Show code':'Show password';
  }
}


let tzOptions=[];
let tzLoaded=false;

async function loadTimeZones(){
  try{
    const res=await fetch('/tz-options?csrf='+encodeURIComponent(CSRF));
    if(!res.ok) return;
    tzOptions=await res.json();
    tzLoaded=true;
  }catch(e){}
}

function setTimeZone(option){
  const name=document.getElementById('tz_name');
  const posix=document.getElementById('tz_posix');
  name.value=option.label;
  posix.readOnly=option.label!=='Custom';
  if(option.label!=='Custom'){
    posix.value=option.posix;
  }
  document.getElementById('tz_suggestions').style.display='none';
}

function renderTimeZoneSuggestions(query){
  const input=document.getElementById('tz_name');
  const box=document.getElementById('tz_suggestions');
  const q=(query===undefined?input.value:query).trim().toLowerCase();
  const matches=tzOptions.filter(o=>{
    const text=(o.label+' '+o.region+' '+o.keywords+' '+o.posix).toLowerCase();
    return !q||text.includes(q);
  });
  box.innerHTML='';

  matches.forEach(option=>{
    const row=document.createElement('div');
    row.className='suggestion';
    row.textContent=option.label;

    const small=document.createElement('small');
    small.textContent=option.label==='Custom'?'Manual POSIX time zone':option.region+' | '+option.posix;
    row.appendChild(small);

    row.addEventListener('mousedown',ev=>{
      ev.preventDefault();
      setTimeZone(option);
    });

    box.appendChild(row);
  });

  box.style.display=matches.length?'block':'none';
}

function setupTimeZoneAutocomplete(){
  const input=document.getElementById('tz_name');
  const posix=document.getElementById('tz_posix');

  const applySelected=()=>{
    const selected=tzOptions.find(o=>o.label===input.value);
    if(selected){
      posix.readOnly=selected.label!=='Custom';
      if(selected.label!=='Custom'){
        posix.value=selected.posix;
      }
    }else{
      posix.readOnly=false;
    }
  };

  loadTimeZones().then(applySelected);

  input.addEventListener('focus',async ()=>{
    input.select();
    if(!tzLoaded) await loadTimeZones();
    renderTimeZoneSuggestions('');
  });
  input.addEventListener('input',()=>renderTimeZoneSuggestions());
}

async function startWps(){
  if(!confirm('Start WPS pairing? Press the WPS button on your router right after.')) return;
  const status=document.getElementById('wifi_status');
  status.textContent='Starting WPS...';
  try{
    const res=await fetch('/wps',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'csrf='+encodeURIComponent(CSRF)});
    if(!res.ok){
      status.textContent='WPS failed: '+await res.text();
      return;
    }
    status.textContent='WPS started. Press the WPS button on your router within 2 minutes.';
  }catch(e){
    status.textContent='WPS started (connection closed). Press the WPS button on your router.';
  }
}

async function scanWifi(){
  const status=document.getElementById('wifi_status');
  status.textContent='Scanning...';
  renderWifiSuggestions([]);
  try{
    const res=await fetch('/wifi-scan?csrf='+encodeURIComponent(CSRF));
    const networks=await res.json();
    renderWifiSuggestions(networks);
    status.textContent=networks.length+' networks found';
  }catch(e){
    status.textContent='WiFi scan failed';
  }
}

function renderWifiSuggestions(networks){
  const box=document.getElementById('wifi_suggestions');
  const input=document.getElementById('wifi_ssid');
  box.innerHTML='';

  if(networks.length===0){
    box.style.display='none';
    return;
  }

  networks.forEach(n=>{
    const row=document.createElement('div');
    row.className='suggestion';
    row.textContent=n.ssid;

    const small=document.createElement('small');
    small.textContent=n.rssi+' dBm'+(n.secure?' - secured':' - open');
    row.appendChild(small);

    row.addEventListener('mousedown',ev=>{
      ev.preventDefault();
      input.value=n.ssid;
      box.style.display='none';
      document.getElementById('wifi_status').textContent='Selected '+n.ssid;
    });

    box.appendChild(row);
  });

  box.style.display='block';
}

document.addEventListener('click',ev=>{
  const wifiBox=document.getElementById('wifi_suggestions');
  const wifiInput=document.getElementById('wifi_ssid');
  if(ev.target!==wifiInput&&!wifiBox.contains(ev.target)){
    wifiBox.style.display='none';
  }

  const tzBox=document.getElementById('tz_suggestions');
  const tzInput=document.getElementById('tz_name');
  if(ev.target!==tzInput&&!tzBox.contains(ev.target)){
    tzBox.style.display='none';
  }
});

window.addEventListener('load',setupTimeZoneAutocomplete);
</script>
</body>
</html>
)rawliteral";

  page.replace("%CSRF%", csrfToken);
  page.replace("%OTA_STATUS%", cfg.otaPass.isEmpty() ? "disabled (no password set)" : "enabled (password set)");

  page.replace("%FW_VERSION%", FW_VERSION);
  page.replace("%FW_DISPLAY_VERSION%", FW_DISPLAY_VERSION);

  page.replace("%WIFI_SSID%", htmlEscape(cfg.wifiSsid));
  page.replace("%PRN_IP%", htmlEscape(cfg.printerIp));
  page.replace("%PRN_SERIAL%", htmlEscape(cfg.printerSerial));
  page.replace("%TZ_NAME%", htmlEscape(cfg.tzName));
  page.replace("%TZ_POSIX%", htmlEscape(cfg.tzPosix));
  page.replace("%BRIGHT_PCT%", String(cfg.brightness));
  page.replace("%DIM_PCT%", String(cfg.dimBrightness));
  page.replace("%DIM_SEC%", String(cfg.dimTimeoutSec));
  page.replace("%NIGHT_CHECKED%", cfg.nightMode ? "checked" : "");
  return page;
}

/**********************************************************
 * DIAGNOSTICS PAGE
 *
 * Jednoduchá diagnostická stránka:
 * - IP adresa
 * - WiFi RSSI
 * - stav MQTT
 * - aktuální data tiskárny
 **********************************************************/
String diagnosticsPage() {
  String page = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Diagnostics</title>
<style>
body{background:#111;color:white;font-family:-apple-system,BlinkMacSystemFont,sans-serif;padding:20px;}
.card{max-width:550px;margin:auto;background:#1c1c1e;padding:20px;border-radius:18px;}
.row{display:flex;justify-content:space-between;border-bottom:1px solid #333;padding:9px 0;gap:16px;}
.key{color:#aaa;}
.value{text-align:right;word-break:break-word;}
a{color:#00AE42;text-decoration:none;}
</style>
</head>
<body>
<div class="card">
<h2>Diagnostics</h2>
%ROWS%
<br>
<a href="/">Back</a>
</div>
</body>
</html>
)rawliteral";

  String rows = "";

  auto addRow = [&](String key, String value) {
    rows += "<div class='row'><div class='key'>";
    rows += htmlEscape(key);
    rows += "</div><div class='value'>";
    rows += htmlEscape(value);
    rows += "</div></div>";
  };

  addRow("Firmware", FW_VERSION);
  addRow("Mode", portalMode ? "AP Portal" : "WiFi Client");
  addRow("Demo", demoMode ? String("ON - ") + demoStageNames[demoStage] : "Off");
  addRow("WiFi", WiFi.status() == WL_CONNECTED ? "Connected" : "Disconnected");
  addRow("IP", WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : WiFi.softAPIP().toString());
  addRow("RSSI", WiFi.status() == WL_CONNECTED ? String(WiFi.RSSI()) + " dBm" : "-");
  addRow("Free heap", String(ESP.getFreeHeap()));
  addRow("Min free heap", String(ESP.getMinFreeHeap()));
  addRow("Max alloc heap", String(ESP.getMaxAllocHeap()));
  addRow("Printer IP", cfg.printerIp.isEmpty() ? "Not set" : cfg.printerIp);
  addRow("Printer Serial", cfg.printerSerial.isEmpty() ? "Not set" : cfg.printerSerial);
  addRow("Access Code", cfg.printerAccessCode.isEmpty() ? "Not set" : "Set");
  addRow("MQTT", mqttConnected ? "Connected" : (mqttAuthFailed ? "Auth failed" : "Disconnected"));
  addRow("MQTT last report", mqttLastMessageMs == 0 ? "-" : String((millis() - mqttLastMessageMs) / 1000) + " s ago");
  addRow("Time Zone", cfg.tzName);
  addRow("POSIX TZ", cfg.tzPosix);
  addRow("OTA", otaReady ? (otaActive ? "Updating " + String(otaProgress) + "%" : "Ready") : "Disabled");
  addRow("OTA Password", cfg.otaPass.isEmpty() ? "Not set" : "Set");
  addRow("Backlight", backlightStatusText());
  addRow("Phase", data.phase);
  addRow("Status", data.status);
  addRow("Progress", isnan(data.progress) ? "-" : String(data.progress, 1));
  addRow("Filament", data.filament);
  addRow("Nozzle", isnan(data.nozzleTemp) ? "-" : String(data.nozzleTemp, 1));
  addRow("Bed", isnan(data.bedTemp) ? "-" : String(data.bedTemp, 1));
  addRow("Layer", (isnan(data.currentLayer) || isnan(data.totalLayers)) ? "-" : String((int)data.currentLayer) + " / " + String((int)data.totalLayers));
  addRow("Print error", String(data.printError));

  page.replace("%ROWS%", rows);

  return page;
}

/**********************************************************
 * WEB SERVER HANDLERS
 **********************************************************/
void handleRoot() {
  if (!requireWebAccess(false)) return;
  server.send(200, "text/html", htmlPage());
}

void handleDiagnostics() {
  if (!requireWebAccess(false)) return;
  server.send(200, "text/html", diagnosticsPage());
}

void handleWifiScan() {
  if (!requireWebAccess(true)) return;

  int count = WiFi.scanNetworks(false, true);
  String json = "[";

  for (int i = 0; i < count; i++) {
    if (i > 0) json += ",";

    json += "{\"ssid\":\"";
    json += jsonEscape(WiFi.SSID(i));
    json += "\",\"rssi\":";
    json += String(WiFi.RSSI(i));
    json += ",\"secure\":";
    json += (WiFi.encryptionType(i) == WIFI_AUTH_OPEN) ? "false" : "true";
    json += "}";
  }

  json += "]";
  WiFi.scanDelete();

  server.send(200, "application/json", json);
}

String restartReturnPage(String title, String message, String guidance) {
  String guidanceBlock = "";
  if (guidance.length() > 0) {
    guidanceBlock = "<p class=\"small\">" + htmlEscape(guidance) + "</p>";
  }

  String page = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>%TITLE%</title>
<style>
body{background:#111;color:white;font-family:-apple-system,BlinkMacSystemFont,sans-serif;padding:20px;}
.card{max-width:550px;margin:auto;background:#1c1c1e;padding:20px;border-radius:18px;}
.small{color:#aaa;font-size:14px;line-height:1.4;}
a{color:#00AE42;text-decoration:none;}
</style>
</head>
<body>
<div class="card">
<h2>%TITLE%</h2>
<p>%MESSAGE%</p>
%GUIDANCE_BLOCK%
<p class="small">If the device keeps the same network address, this page will try to reopen the configuration automatically.</p>
<p><a href="/">Try opening configuration</a></p>
</div>
<script>
function tryOpenConfig(){
  fetch('/',{cache:'no-store'})
    .then(r=>{
      if(r.ok){
        window.location.href='/';
      }else{
        setTimeout(tryOpenConfig,1000);
      }
    })
    .catch(()=>setTimeout(tryOpenConfig,1000));
}
setTimeout(tryOpenConfig,3000);
</script>
</body>
</html>
)rawliteral";

  page.replace("%TITLE%", htmlEscape(title));
  page.replace("%MESSAGE%", htmlEscape(message));
  page.replace("%GUIDANCE_BLOCK%", guidanceBlock);
  return page;
}

void handleRestart() {
  if (!requireWebAccess(true)) return;

  server.send(200, "text/html", restartReturnPage(
    "Restarting...",
    "Restarting device...",
    ""
  ));
  delay(800);
  ESP.restart();
}

void handleFactoryReset() {
  if (!requireWebAccess(false)) return;

  String page = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Factory Reset</title>
<style>
body{background:#111;color:white;font-family:-apple-system,BlinkMacSystemFont,sans-serif;padding:20px;}
.card{max-width:550px;margin:auto;background:#1c1c1e;padding:20px;border-radius:18px;}
.warn{color:#ff453a;font-weight:bold;}
button{width:100%;padding:14px;border:none;border-radius:12px;background:#ff453a;color:white;font-size:18px;font-weight:bold;margin-top:10px;}
a{display:block;color:#00AE42;text-decoration:none;margin-top:18px;}
</style>
</head>
<body>
<div class="card">
<h2>Factory Reset</h2>
<p class="warn">This will erase WiFi, printer, OTA, Web UI password, and time zone configuration.</p>
<p>The device will restart and open the setup portal if it cannot connect to WiFi.</p>
<form action="/factory-reset-confirm" method="POST">
<input type="hidden" name="csrf" value="%CSRF%">
<button type="submit">Confirm Factory Reset</button>
</form>
<a href="/">Cancel and go back</a>
</div>
</body>
</html>
)rawliteral";

  page.replace("%CSRF%", csrfToken);
  server.send(200, "text/html", page);
}

void handleFactoryResetConfirm() {
  if (!requireWebAccess(true)) return;

  clearStoredConfig();

  server.send(200, "text/html", "<h2>Factory reset done.</h2><p>Restarting...</p>");
  delay(1200);
  ESP.restart();
}

void handleSave() {
  if (!requireWebAccess(true)) return;

  String wifiSsid = server.arg("wifi_ssid");
  String wifiPass = server.arg("wifi_pass");
  String printerIp = server.arg("prn_ip");
  String printerSerial = server.arg("prn_serial");
  String printerCode = server.arg("prn_code");
  String otaPass = server.arg("ota_pass");
  String webPass = server.arg("web_pass");
  int brightPct = server.hasArg("bright_pct") ? server.arg("bright_pct").toInt() : (int)cfg.brightness;
  int dimPct = server.hasArg("dim_pct") ? server.arg("dim_pct").toInt() : (int)cfg.dimBrightness;
  int dimSec = server.hasArg("dim_sec") ? server.arg("dim_sec").toInt() : (int)cfg.dimTimeoutSec;

  printerIp.trim();
  printerSerial.trim();
  webPass.trim();

  if (!printerIp.isEmpty() && !isValidIpv4(printerIp)) {
    server.send(400, "text/plain", "Printer IP must be a valid IPv4 address");
    return;
  }

  if (printerSerial.length() > 32) {
    server.send(400, "text/plain", "Printer serial is too long");
    return;
  }

  if (printerCode.length() > 64) {
    server.send(400, "text/plain", "Printer access code is too long");
    return;
  }

  if (!webPass.isEmpty() && webPass.length() < 8) {
    server.send(400, "text/plain", "Web UI password must be at least 8 characters");
    return;
  }

  if (brightPct < 5 || brightPct > 100) {
    server.send(400, "text/plain", "Brightness must be between 5 and 100");
    return;
  }

  if (dimPct < 0 || dimPct > 100) {
    server.send(400, "text/plain", "Dim brightness must be between 0 and 100");
    return;
  }

  if (dimSec < 0 || dimSec > 3600) {
    server.send(400, "text/plain", "Dim timeout must be between 0 and 3600 seconds");
    return;
  }

  if (dimPct > brightPct) dimPct = brightPct;

  cfg.wifiSsid = wifiSsid;
  if (!wifiPass.isEmpty()) cfg.wifiPass = wifiPass;
  cfg.printerIp = printerIp;
  cfg.printerSerial = printerSerial;
  if (!printerCode.isEmpty()) cfg.printerAccessCode = printerCode;

  if (server.hasArg("ota_disable")) {
    cfg.otaPass = "";
  } else if (!otaPass.isEmpty()) {
    cfg.otaPass = otaPass;
  }

  if (!webPass.isEmpty()) cfg.webPass = webPass;

  cfg.tzName = server.arg("tz_name");
  cfg.tzPosix = server.arg("tz_posix");
  normalizeTimeZoneConfig();

  cfg.brightness = (uint8_t)brightPct;
  cfg.dimBrightness = (uint8_t)dimPct;
  cfg.dimTimeoutSec = (uint16_t)dimSec;
  cfg.nightMode = server.hasArg("night_mode");

  saveConfig();

  server.send(200, "text/html", restartReturnPage(
    "Saved.",
    "Restarting device...",
    "If this was the first setup, reconnect to your normal WiFi network, find this device in your router or network device list, then open its IP address to finish configuration."
  ));
  delay(1500);
  ESP.restart();
}

/**********************************************************
 * WEB SERVER SETUP
 **********************************************************/
void handleWpsStart() {
  if (!requireWebAccess(true)) return;

  server.send(200, "application/json", "{\"status\":\"starting\"}");
  delay(300);

  if (!startWps()) {
    Serial.println("WPS start failed");
  }

  uiDirty = true;
}

void setupWebServer() {
  if (webServerStarted) return;

  server.on("/", handleRoot);
  server.on("/save", HTTP_POST, handleSave);
  server.on("/diagnostics", handleDiagnostics);
  server.on("/wifi-scan", handleWifiScan);
  server.on("/tz-options", handleTzOptions);
  server.on("/restart", HTTP_POST, handleRestart);
  server.on("/factory-reset", HTTP_GET, handleFactoryReset);
  server.on("/factory-reset-confirm", HTTP_POST, handleFactoryResetConfirm);
  server.on("/wps", HTTP_POST, handleWpsStart);
  server.begin();
  webServerStarted = true;

  Serial.println("Web server started");
}

/**********************************************************
 * CONFIGURATION PORTAL
 *
 * Spustí vlastní hotspot pouze pokud není možné
 * připojit se k uložené WiFi síti.
 **********************************************************/
void startPortal() {
  portalMode = true;

  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(apSsid, apPass);

  setupWebServer();

  Serial.println("Portal started");
  Serial.print("AP IP: ");
  Serial.println(WiFi.softAPIP());
}

/**********************************************************
 * WIFI CONNECTION
 *
 * Připojení k domácí WiFi.
 * Pokud se připojení podaří, web server běží
 * na lokální IP adrese zařízení.
 **********************************************************/
bool connectWifi() {
  if (cfg.wifiSsid.isEmpty()) return false;

  showBootMessage("WiFi", "Connecting");

  WiFi.mode(WIFI_STA);
  WiFi.begin(cfg.wifiSsid.c_str(), cfg.wifiPass.c_str());

  Serial.print("Connecting to WiFi");

  unsigned long start = millis();
  unsigned long lastDot = 0;

  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    serviceDisplayDuringSetup(20);

    if (millis() - lastDot >= 500) {
      lastDot = millis();
      Serial.print(".");
    }
  }

  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    portalMode = false;

    Serial.println("WiFi connected.");
    Serial.print("STA IP: ");
    Serial.println(WiFi.localIP());

    setupWebServer();
    showBootMessage("WiFi", WiFi.localIP().toString());

    return true;
  }

  return false;
}


/**********************************************************
 * BAMBU LAB LOCAL MQTT
 *
 * The printer stays in cloud mode (Bambu Handy keeps working).
 * Local MQTT: TLS on port 8883, user "bblp", password = access code.
 * Subscribe to device/<serial>/report; send pushall to
 * device/<serial>/request to get the full report after connect.
 **********************************************************/
const size_t MQTT_RX_BUF_SIZE = 8192;
uint8_t mqttRxBuf[MQTT_RX_BUF_SIZE];
size_t mqttRxLen = 0;
size_t mqttDiscardBytes = 0;
const size_t MQTT_TX_BUF_SIZE = 512;
uint8_t mqttTxBuf[MQTT_TX_BUF_SIZE];
size_t mqttTxLen = 0;

bool printerConfigured() {
  return !cfg.printerIp.isEmpty() &&
         !cfg.printerSerial.isEmpty() &&
         !cfg.printerAccessCode.isEmpty();
}

int jsonToInt(JsonVariant value, int fallback = 0) {
  if (value.isNull()) return fallback;
  if (value.is<const char*>()) {
    String text(value.as<const char*>());
    text.trim();
    if (text.isEmpty()) return fallback;
    return text.toInt();
  }
  return value.as<int>();
}

// stg_cur -> stage name (same names as preparingText() uses).
const char* stageNameFor(int stg) {
  switch (stg) {
    case -1: return "idle";
    case 0: return "printing";
    case 1: return "auto_bed_leveling";
    case 2: return "heatbed_preheating";
    case 3: return "sweeping_xy_mech_mode";
    case 4: return "changing_filament";
    case 5: return "m400_pause";
    case 6: return "paused_filament_runout";
    case 7: return "heating_hotend";
    case 8: return "calibrating_extrusion";
    case 9: return "scanning_bed_surface";
    case 10: return "inspecting_first_layer";
    case 11: return "identifying_build_plate_type";
    case 12: return "calibrating_micro_lidar";
    case 13: return "homing_toolhead";
    case 14: return "cleaning_nozzle_tip";
    case 15: return "checking_extruder_temperature";
    case 16: return "paused_user";
    case 17: return "paused_front_cover_falling";
    case 18: return "calibrating_micro_lidar";
    case 19: return "calibrating_extrusion_flow";
    case 20: return "paused_nozzle_temperature_malfunction";
    case 21: return "paused_heat_bed_temperature_malfunction";
    case 22: return "filament_unloading";
    case 23: return "paused_skipped_step";
    case 24: return "filament_loading";
    case 25: return "calibrating_motor_noise";
    case 26: return "paused_ams_lost";
    case 27: return "paused_low_fan_speed_heat_break";
    case 28: return "paused_chamber_temperature_control_error";
    case 29: return "cooling_chamber";
    case 30: return "paused_user_gcode";
    case 31: return "motor_noise_showoff";
    case 32: return "paused_nozzle_filament_covered_detected";
    case 33: return "paused_cutter_error";
    case 34: return "paused_first_layer_error";
    case 35: return "paused_nozzle_clog";
    case 36: return "check_absolute_accuracy_before_calibration";
    case 37: return "absolute_accuracy_calibration";
    case 38: return "check_absolute_accuracy_after_calibration";
    case 39: return "calibrate_nozzle_offset";
    case 40: return "bed_level_high_temperature";
    case 41: return "check_quick_release";
    case 42: return "check_door_and_cover";
    case 43: return "laser_calibration";
    case 44: return "check_plaform";
    case 45: return "check_birdeye_camera_position";
    case 46: return "calibrate_birdeye_camera";
    case 47: return "bed_level_phase_1";
    case 48: return "bed_level_phase_2";
    case 49: return "heating_chamber";
    case 50: return "heated_bedcooling";
    case 51: return "print_calibration_lines";
    case 52: return "check_material";
    case 53: return "calibrating_live_view_camera";
    case 54: return "waiting_for_heatbed_temperature";
    case 55: return "check_material_position";
    case 56: return "calibrating_cutter_model_offset";
    case 57: return "measuring_surface";
    case 58: return "thermal_preconditioning";
    case 59: return "homing_blade_holder";
    case 60: return "calibrating_camera_offset";
    case 61: return "calibrating_blade_holder_position";
    case 62: return "hotend_pick_place_test";
    case 63: return "waiting_chamber_temperature_equalize";
    case 64: return "preparing_hotend";
    case 65: return "calibrating_detection_nozzle_clumping";
    case 66: return "purifying_chamber_air";
    case 67: return "measuring_rotary_attachment";
    case 68: return "moving_toolhead_above_purge_chute";
    case 69: return "cooling_nozzle";
    case 70: return "moving_toolhead_to_center_of_heatbed";
    case 71: return "active_arc_fitting";
    case 72: return "hotend_type_detection";
    case 73: return "build_plate_alignment_detection";
    case 74: return "heatbed_surface_foreign_object_detection";
    case 75: return "heatbed_underside_foreign_object_detection";
    case 76: return "pre_extrusion_before_printing";
    case 77: return "preparing_ams";
    case 82: return "heatbed_stabilizing";
    case 255: return "idle";
    default: return "";
  }
}

void updateFinishTimeFromRemaining(int remainingMinutes) {
  if (remainingMinutes <= 0) {
    data.finishTime = "";
    return;
  }

  time_t now = time(nullptr);
  if (now < 100000) return;

  time_t finish = now + (time_t)remainingMinutes * 60;
  struct tm *t = localtime(&finish);
  char buffer[8];
  snprintf(buffer, sizeof(buffer), "%02d:%02d", t->tm_hour, t->tm_min);
  data.finishTime = String(buffer);
}

String extractFilament(JsonObject pr) {
  int trayNow = 255;
  JsonVariant trayNowValue = pr["ams"]["tray_now"];
  if (!trayNowValue.isNull()) {
    trayNow = jsonToInt(trayNowValue, 255);
  }

  if (trayNow >= 0 && trayNow <= 253) {
    JsonArray amsArray = pr["ams"]["ams"].as<JsonArray>();
    for (JsonObject unit : amsArray) {
      JsonArray trays = unit["tray"].as<JsonArray>();
      for (JsonObject tray : trays) {
        if (jsonToInt(tray["id"], -1) == trayNow) {
          String type = String(tray["tray_type"] | "");
          if (!type.isEmpty()) return type;
        }
      }
    }
  }

  String external = String(pr["vt_tray"]["tray_type"] | "");
  return external;
}

void handleMqttReport(const uint8_t *payload, size_t payloadLen) {
  if (payloadLen == 0) return;

  DynamicJsonDocument filter(1024);
  filter["print"]["gcode_state"] = true;
  filter["print"]["stg_cur"] = true;
  filter["print"]["mc_percent"] = true;
  filter["print"]["mc_remaining_time"] = true;
  filter["print"]["layer_num"] = true;
  filter["print"]["total_layer_num"] = true;
  filter["print"]["nozzle_temper"] = true;
  filter["print"]["bed_temper"] = true;
  filter["print"]["print_error"] = true;
  filter["print"]["ams"] = true;
  filter["print"]["vt_tray"] = true;

  DynamicJsonDocument doc(4096);
  DeserializationError error = deserializeJson(doc, payload, payloadLen, DeserializationOption::Filter(filter));
  if (error) {
    Serial.print("MQTT JSON error: ");
    Serial.println(error.c_str());
    return;
  }

  JsonObject pr = doc["print"];
  if (pr.isNull()) return;

  if (pr.containsKey("gcode_state")) {
    String state = String(pr["gcode_state"] | "");
    state.toLowerCase();
    data.status = state;

    if (state == "idle" || state == "offline") {
      data.phase = state;
    } else if (state == "finish") {
      data.phase = "idle";
    }
  }

  if (pr.containsKey("stg_cur") &&
      data.status != "idle" &&
      data.status != "offline" &&
      data.status != "finish") {
    int stg = jsonToInt(pr["stg_cur"], -1);
    const char* name = stageNameFor(stg);
    if (name != nullptr && name[0] != '\0') {
      data.phase = name;
    }
  }

  if (pr.containsKey("mc_percent")) {
    data.progress = pr["mc_percent"].as<float>();
  }
  if (pr.containsKey("layer_num")) {
    data.currentLayer = pr["layer_num"].as<float>();
  }
  if (pr.containsKey("total_layer_num")) {
    data.totalLayers = pr["total_layer_num"].as<float>();
  }
  if (pr.containsKey("nozzle_temper")) {
    data.nozzleTemp = pr["nozzle_temper"].as<float>();
  }
  if (pr.containsKey("bed_temper")) {
    data.bedTemp = pr["bed_temper"].as<float>();
  }
  if (pr.containsKey("print_error")) {
    data.printError = jsonToInt(pr["print_error"], 0);
  }
  if (pr.containsKey("mc_remaining_time")) {
    updateFinishTimeFromRemaining(jsonToInt(pr["mc_remaining_time"], 0));
  }
  if (pr.containsKey("ams") || pr.containsKey("vt_tray")) {
    data.filament = extractFilament(pr);
  }

  printerDataSeen = true;
  uiDirty = true;
}

void mqttTxReset() {
  mqttTxLen = 0;
}

void mqttTxByte(uint8_t value) {
  if (mqttTxLen < MQTT_TX_BUF_SIZE) {
    mqttTxBuf[mqttTxLen++] = value;
  }
}

void mqttTxString(const String &value) {
  uint16_t len = (uint16_t)value.length();
  mqttTxByte((uint8_t)(len >> 8));
  mqttTxByte((uint8_t)(len & 0xFF));
  for (size_t i = 0; i < value.length(); i++) {
    mqttTxByte((uint8_t)value[i]);
  }
}

void mqttTxRemainingLength(size_t length) {
  do {
    uint8_t byte = (uint8_t)(length % 128);
    length /= 128;
    if (length > 0) byte |= 0x80;
    mqttTxByte(byte);
  } while (length > 0);
}

bool mqttTxFlush() {
  if (mqttTxLen == 0) return true;

  size_t offset = 0;
  while (offset < mqttTxLen) {
    size_t sent = mqttClient.write(mqttTxBuf + offset, mqttTxLen - offset);
    if (sent == 0) break;
    offset += sent;
  }

  bool ok = (offset == mqttTxLen);
  if (!ok) {
    Serial.print("MQTT write failed: ");
    Serial.print(offset);
    Serial.print("/");
    Serial.println(mqttTxLen);
  }
  mqttTxLen = 0;
  return ok;
}

bool mqttSendConnect() {
  String clientId = mqttClientId;
  size_t remaining = 10 + (2 + clientId.length()) + (2 + 4) + (2 + cfg.printerAccessCode.length());

  mqttTxReset();
  mqttTxByte(0x10);
  mqttTxRemainingLength(remaining);
  mqttTxString("MQTT");
  mqttTxByte(0x04); // MQTT 3.1.1
  mqttTxByte(0xC2); // username + password + clean session
  mqttTxByte(0x00);
  mqttTxByte(0x3C); // keepalive 60s
  mqttTxString(clientId);
  mqttTxString("bblp");
  mqttTxString(cfg.printerAccessCode);
  Serial.print("MQTT CONNECT packet: ");
  Serial.print(mqttTxLen);
  Serial.print(" bytes, client id: ");
  Serial.println(clientId);
  return mqttTxFlush();
}

bool mqttSendSubscribe() {
  String topic = "device/" + cfg.printerSerial + "/report";
  size_t remaining = 2 + (2 + topic.length()) + 1;

  mqttTxReset();
  mqttTxByte(0x82);
  mqttTxRemainingLength(remaining);
  mqttTxByte(0x00);
  mqttTxByte(0x01);
  mqttTxString(topic);
  mqttTxByte(0x00);
  return mqttTxFlush();
}

bool mqttSendPushall() {
  String topic = "device/" + cfg.printerSerial + "/request";
  const char* payload = "{\"pushing\":{\"sequence_id\":\"1\",\"command\":\"pushall\"}}";
  size_t payloadLen = strlen(payload);
  size_t remaining = (2 + topic.length()) + payloadLen;

  mqttTxReset();
  mqttTxByte(0x30);
  mqttTxRemainingLength(remaining);
  mqttTxString(topic);
  for (size_t i = 0; i < payloadLen; i++) {
    mqttTxByte((uint8_t)payload[i]);
  }
  return mqttTxFlush();
}

bool mqttSendPing() {
  mqttTxReset();
  mqttTxByte(0xC0);
  mqttTxByte(0x00);
  return mqttTxFlush();
}

void mqttDisconnect() {
  if (mqttConnected || mqttClient.connected()) {
    mqttClient.stop();
  }
  mqttConnected = false;
  mqttSubscribed = false;
  mqttRxLen = 0;
  mqttDiscardBytes = 0;
}

bool mqttConnect() {
  if (!printerConfigured() || WiFi.status() != WL_CONNECTED) return false;

  mqttDisconnect();
  Serial.print("MQTT connecting to ");
  Serial.print(cfg.printerIp);
  Serial.println(":8883");

  mqttClient.setInsecure();
  mqttClient.setHandshakeTimeout(4000);

  if (!mqttClient.connect(cfg.printerIp.c_str(), 8883, 4000)) {
    char errBuf[64];
    int err = mqttClient.lastError(errBuf, sizeof(errBuf));
    Serial.print("MQTT TLS connect failed");
    if (err) {
      Serial.print(" (");
      Serial.print(err);
      Serial.print(": ");
      Serial.print(errBuf);
      Serial.print(")");
    }
    Serial.print(", free heap ");
    Serial.println(ESP.getFreeHeap());
    return false;
  }

  if (!mqttSendConnect()) {
    Serial.println("MQTT CONNECT write failed");
    mqttDisconnect();
    return false;
  }

  uint8_t connack[4] = {0, 0, 0, 0};
  int got = 0;
  int remainingLen = 0;
  unsigned long start = millis();

  while (millis() - start < 6000) {
    if (!mqttClient.connected()) break;

    while (mqttClient.available() > 0 && got < 4) {
      connack[got++] = (uint8_t)mqttClient.read();
      if (got == 2) {
        remainingLen = connack[1] & 0x7F;
      }
      if (got >= 2 + remainingLen) break;
    }
    if (got >= 2 + remainingLen) break;
    serviceDisplayDuringSetup(5);
  }

  if (got < 4 || connack[0] != 0x20) {
    Serial.print("MQTT no CONNACK, got ");
    Serial.print(got);
    Serial.print(" bytes:");
    for (int i = 0; i < got; i++) {
      Serial.print(" ");
      if (connack[i] < 16) Serial.print("0");
      Serial.print(connack[i], HEX);
    }
    Serial.print(", connected=");
    Serial.print(mqttClient.connected());
    char errBuf[64];
    int err = mqttClient.lastError(errBuf, sizeof(errBuf));
    Serial.print(", err=");
    Serial.print(err);
    Serial.print(" ");
    Serial.print(errBuf);
    Serial.print(", heap=");
    Serial.println(ESP.getFreeHeap());
    mqttDisconnect();
    return false;
  }

  uint8_t rc = connack[3];
  if (rc != 0) {
    Serial.print("MQTT CONNACK error: ");
    Serial.println(rc);
    mqttAuthFailed = (rc == 4 || rc == 5);
    mqttDisconnect();
    return false;
  }

  if (!mqttSendSubscribe() || !mqttSendPushall()) {
    Serial.println("MQTT subscribe/pushall write failed");
    mqttDisconnect();
    return false;
  }

  mqttConnected = true;
  mqttAuthFailed = false;
  mqttSubscribed = true;
  mqttLastPingMs = millis();
  mqttLastMessageMs = millis();
  mqttRxLen = 0;
  mqttDiscardBytes = 0;
  Serial.println("MQTT connected");
  uiDirty = true;
  return true;
}

void mqttProcessBuffer() {
  while (mqttRxLen >= 2) {
    size_t value = 0;
    size_t multiplier = 1;
    size_t idx = 1;
    bool complete = false;

    while (idx < mqttRxLen && idx <= 4) {
      uint8_t encoded = mqttRxBuf[idx];
      value += (size_t)(encoded & 0x7F) * multiplier;
      idx++;
      if ((encoded & 0x80) == 0) {
        complete = true;
        break;
      }
      multiplier *= 128;
    }

    if (!complete) {
      if (idx >= 4) {
        Serial.println("MQTT bad remaining length");
        mqttDisconnect();
      }
      return;
    }

    size_t total = idx + value;
    if (total > MQTT_RX_BUF_SIZE) {
      size_t bufferedPayload = mqttRxLen - idx;
      mqttDiscardBytes = value > bufferedPayload ? value - bufferedPayload : 0;
      mqttRxLen = 0;
      Serial.println("MQTT packet too large, skipped");
      return;
    }

    if (mqttRxLen < total) return;

    uint8_t packetType = mqttRxBuf[0] >> 4;
    uint8_t flags = mqttRxBuf[0] & 0x0F;

    if (packetType == 3 && value >= 2) {
      size_t pos = idx;
      uint16_t topicLen = ((uint16_t)mqttRxBuf[pos] << 8) | mqttRxBuf[pos + 1];
      pos += 2;

      if (pos + topicLen <= total) {
        pos += topicLen;
        uint8_t qos = (flags >> 1) & 0x03;
        if (qos > 0 && pos + 2 <= total) {
          pos += 2;
        }
        if (pos <= total) {
          handleMqttReport(mqttRxBuf + pos, total - pos);
        }
      }
    }

    mqttRxLen -= total;
    memmove(mqttRxBuf, mqttRxBuf + total, mqttRxLen);
  }
}

void serviceMqtt() {
  if (!printerConfigured() || WiFi.status() != WL_CONNECTED) {
    if (mqttConnected || mqttClient.connected()) {
      mqttDisconnect();
      uiDirty = true;
    }
    return;
  }

  if (!mqttConnected) {
    if (mqttAttemptCount > 0 && millis() - mqttLastAttemptMs < mqttRetryDelayMs) {
      return;
    }

    mqttLastAttemptMs = millis();
    mqttAttemptCount++;

    if (mqttConnect()) {
      mqttRetryDelayMs = 2000;
    } else {
      if (mqttRetryDelayMs < 2000) {
        mqttRetryDelayMs = 3000;
      } else {
        mqttRetryDelayMs *= 2;
        if (mqttRetryDelayMs > 30000) mqttRetryDelayMs = 30000;
      }
      uiDirty = true;
    }
    return;
  }

  if (!mqttClient.connected()) {
    Serial.println("MQTT disconnected");
    mqttDisconnect();
    mqttAttemptCount = 0;
    uiDirty = true;
    return;
  }

  unsigned long now = millis();

  if (now - mqttLastPingMs > 25000) {
    mqttSendPing();
    mqttLastPingMs = now;
  }

  if (now - mqttLastMessageMs > 90000) {
    Serial.println("MQTT keepalive timeout");
    mqttDisconnect();
    mqttAttemptCount = 0;
    uiDirty = true;
    return;
  }

  while (mqttClient.available() > 0) {
    if (mqttDiscardBytes > 0) {
      uint8_t tmp[64];
      int avail = mqttClient.available();
      size_t want = (size_t)avail < sizeof(tmp) ? (size_t)avail : sizeof(tmp);
      if (want > mqttDiscardBytes) want = mqttDiscardBytes;
      int got = mqttClient.read(tmp, want);
      if (got <= 0) break;
      mqttDiscardBytes -= (size_t)got;
      mqttLastMessageMs = now;
      continue;
    }

    size_t space = MQTT_RX_BUF_SIZE - mqttRxLen;
    if (space == 0) {
      mqttRxLen = 0;
      space = MQTT_RX_BUF_SIZE;
    }

    int avail = mqttClient.available();
    size_t want = (size_t)avail < space ? (size_t)avail : space;
    int got = mqttClient.read(mqttRxBuf + mqttRxLen, want);
    if (got <= 0) break;

    mqttRxLen += (size_t)got;
    mqttLastMessageMs = now;
    mqttProcessBuffer();
  }
}

/**********************************************************
 * PRINTER STATE HELPERS
 **********************************************************/
bool statusPaused() {
  return data.status == "pause" ||
         data.status == "Pause" ||
         data.status == "paused" ||
         data.status == "Paused";
}

bool objectDetectionPhase() {
  return data.phase == "heatbed_surface_foreign_object_detection" ||
         data.phase == "heatbed_underside_foreign_object_detection";
}

bool objectDetection() {
  return objectDetectionPhase() && statusPaused();
}

bool isOfflineState() {
  return data.phase == "offline" ||
         data.phase == "Offline" ||
         data.phase == "unavailable";
}

bool isIdleOrOffline() {
  return data.phase == "idle" ||
         data.phase == "Idle" ||
         isOfflineState();
}

bool isFinishRaw() {
  bool finishStatus = data.status == "finish" || data.status == "Finish";

  if (!finishStatus) return false;
  if (isnan(data.progress)) return false;
  if (data.progress < 99.5) return false;

  return true;
}

bool isPrinting() {
  if (data.status == "failed") return false;
  return (data.phase == "printing" ||
          data.phase == "Printing" ||
          statusPaused()) && !objectDetection();
}

float realProgress() {
  if (isnan(data.progress)) return 0;

  float progress = data.progress;

  if (progress < 0) progress = 0;
  if (progress > 100) progress = 100;

  return progress;
}

/**********************************************************
 * DATE / TIME TEXT HELPERS
 **********************************************************/
String currentTimeText() {
  time_t now = time(nullptr);

  if (now < 100000) return "--:--";

  struct tm* t = localtime(&now);

  char buffer[16];
  snprintf(buffer, sizeof(buffer), "%02d:%02d", t->tm_hour, t->tm_min);
  return String(buffer);
}

String currentDateText() {
  time_t now = time(nullptr);

  if (now < 100000) return "";

  struct tm* t = localtime(&now);

  char buffer[20];
  snprintf(buffer, sizeof(buffer), "%02d.%02d.%04d", t->tm_mday, t->tm_mon + 1, t->tm_year + 1900);
  return String(buffer);
}

long daysFromCivil(int year, unsigned month, unsigned day) {
  year -= month <= 2;
  const int era = (year >= 0 ? year : year - 399) / 400;
  const unsigned yoe = (unsigned)(year - era * 400);
  const unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097L + (long)doe - 719468L;
}

bool isDigitAt(String value, int index) {
  return index >= 0 &&
         index < (int)value.length() &&
         value[index] >= '0' &&
         value[index] <= '9';
}

int twoDigitsAt(String value, int index) {
  if (!isDigitAt(value, index) || !isDigitAt(value, index + 1)) return -1;
  return (value[index] - '0') * 10 + (value[index + 1] - '0');
}

int fourDigitsAt(String value, int index) {
  if (!isDigitAt(value, index) ||
      !isDigitAt(value, index + 1) ||
      !isDigitAt(value, index + 2) ||
      !isDigitAt(value, index + 3)) {
    return -1;
  }

  return (value[index] - '0') * 1000 +
         (value[index + 1] - '0') * 100 +
         (value[index + 2] - '0') * 10 +
         (value[index + 3] - '0');
}

String finishTimeText() {
  String value = data.finishTime;
  value.trim();

  if (value.isEmpty() || value == "unknown" || value == "unavailable") return "";

  if (value.length() == 5 &&
      isDigitAt(value, 0) &&
      isDigitAt(value, 1) &&
      value[2] == ':' &&
      isDigitAt(value, 3) &&
      isDigitAt(value, 4)) {
    return value;
  }

  if (value.length() >= 19 && value[4] == '-' && value[7] == '-' && value[10] == 'T') {
    int year = fourDigitsAt(value, 0);
    int month = twoDigitsAt(value, 5);
    int day = twoDigitsAt(value, 8);
    int hour = twoDigitsAt(value, 11);
    int minute = twoDigitsAt(value, 14);
    int second = twoDigitsAt(value, 17);

    if (year > 1970 && month >= 1 && month <= 12 && day >= 1 && day <= 31 &&
        hour >= 0 && hour <= 23 && minute >= 0 && minute <= 59 && second >= 0 && second <= 59) {
      int offsetSeconds = 0;

      if (value.length() >= 25 && (value[19] == '+' || value[19] == '-')) {
        int offsetHours = twoDigitsAt(value, 20);
        int offsetMinutes = twoDigitsAt(value, 23);

        if (offsetHours >= 0 && offsetMinutes >= 0) {
          offsetSeconds = offsetHours * 3600 + offsetMinutes * 60;
          if (value[19] == '-') offsetSeconds = -offsetSeconds;
        }
      }

      long days = daysFromCivil(year, (unsigned)month, (unsigned)day);
      time_t utc = (time_t)((long long)days * 86400LL + hour * 3600L + minute * 60L + second - offsetSeconds);
      struct tm* local = localtime(&utc);

      char buffer[16];
      snprintf(buffer, sizeof(buffer), "%02d:%02d", local->tm_hour, local->tm_min);
      return String(buffer);
    }
  }

  return value;
}

String filamentText() {
  if (data.filament == "Empty" ||
      data.filament == "unknown" ||
      data.filament == "unavailable" ||
      data.filament == "") {
    return "No filament";
  }

  return data.filament;
}

/**********************************************************
 * PREPARING PHASE TRANSLATIONS
 *
 * Převod interních Bambu Lab fází na čitelný text
 * pro displej.
 **********************************************************/
String preparingText() {
  if (isPrinting()) return "";
  if (isIdleOrOffline()) return "";
  if (data.status == "failed") return "Print\nFailed";

  if (objectDetectionPhase()) {
    if (statusPaused()) return "Object\nDetected";
    return "Object\nDetection";
  }

  String phase = data.phase;

  if (phase == "preparing_hotend") return "Preparing\nHotend";
  if (phase == "heating_hotend") return "Heating\nHotend";
  if (phase == "heated_temperature") return "Heated\nTemp";
  if (phase == "heatbed_preheating") return "Bed\nPreheating";
  if (phase == "heating_chamber") return "Heating\nChamber";
  if (phase == "waiting_chamber_temperature_equalize") return "Chamber\nTemp\nEqualize";
  if (phase == "preparing_ams") return "Preparing\nAMS";
  if (phase == "changing_filament") return "Changing\nFilament";
  if (phase == "filament_loading") return "Filament\nLoading";
  if (phase == "filament_unloading") return "Filament\nUnloading";
  if (phase == "check_material") return "Check\nMaterial";
  if (phase == "check_material_position") return "Check\nMaterial\nPosition";
  if (phase == "identifying_build_plate_type") return "Scanning\nBuildplate\nType";
  if (phase == "check_platform") return "Check\nPlatform";
  if (phase == "check_plaform") return "Check\nPlatform";
  if (phase == "check_absolute_accuracy_before_calibration") return "Check\nAccuracy";
  if (phase == "check_absolute_accuracy_after_calibration") return "Check\nAccuracy";
  if (phase == "absolute_accuracy_calibration") return "Accuracy\nCalibration";
  if (phase == "calibrate_nozzle_offset") return "Nozzle\nOffset\nCalibration";
  if (phase == "calibrating_extrusion_flow") return "Flow\nCalibration";
  if (phase == "calibrating_extrusion") return "Extrusion\nCalibration";
  if (phase == "calibrating_live_view_camera") return "Live View\nCamera\nCalibration";
  if (phase == "calibrating_camera_offset") return "Camera\nOffset\nCalibration";
  if (phase == "laser_calibration") return "Laser\nCalibration";
  if (phase == "calibrating_micro_lidar") return "MicroLidar\nCalibration";
  if (phase == "calibrating_blade_holder_position") return "Blade\nHolder\nCalibration";
  if (phase == "calibrating_cutter_model_offset") return "Cutter\nModel\nCalibration";
  if (phase == "calibrating_detection_nozzle_clumping") return "Nozzle\nCheck";
  if (phase == "cleaning_nozzle_tip") return "Cleaning\nNozzle\nTip";
  if (phase == "cooling_nozzle") return "Cooling\nNozzle";
  if (phase == "purifying_chamber_air") return "Purifying\nChamber\nAir";
  if (phase == "homing_toolhead") return "Homing\nToolhead";
  if (phase == "moving_toolhead_to_center_of_heatbed") return "Toolhead\nPositioning";
  if (phase == "moving_toolhead_above_purge_chute") return "Toolhead\nPositioning";
  if (phase == "bed_level_phase_1") return "Automatic\nBed\nLeveling";
  if (phase == "bed_level_phase_2") return "Automatic\nBed\nLeveling";
  if (phase == "bed_level_high_temperature") return "Bed Level\nHigh\nTemp";
  if (phase == "calibrating_motor_noise") return "Motor\nNoise\nCalibration";
  if (phase == "active_arc_fitting") return "Active\nArc\nFitting";
  if (phase == "measuring_surface") return "Measuring\nSurface";
  if (phase == "measuring_rotary_attachment") return "Measuring\nRotary\nAttachment";
  if (phase == "build_plate_alignment_detection") return "Plate\nAlignment\nDetection";
  if (phase == "inspecting_first_layer") return "First\nLayer\nInspect";
  if (phase == "scanning_bed_surface") return "Bed\nSurface\nScanning";
  if (phase == "check_quick_release") return "Check\nQuick\nRelease";
  if (phase == "pre_extrusion_before_printing") return "Pre\nExtrusion";
  if (phase == "heated_bedcooling") return "Bed\nCooling";
  if (phase == "check_birdeye_camera_position") return "Check\nBirdEye\nCamera";
  if (phase == "homing_blade_holder") return "Blade\nHolder\nHoming";
  if (phase == "auto_bed_leveling") return "Automatic\nBed\nLeveling";
  if (phase == "check_door_and_cover") return "Check\nDoor";
  if (phase == "hotend_type_detection") return "Hotend\nType\nDetection";
  if (phase == "waiting_for_heatbed_temperature") return "Waiting\nfor\nBed Temp";
  if (phase == "print_calibration_lines") return "Print\nCalibration\nLine";
  if (phase == "hotend_pick_place_test") return "Hotend\nTest";
  if (phase == "motor_noise_showoff") return "Motor\nNoise\nShowoff";
  if (phase == "paused_skipped_step") return "Paused\nSkipped\nStep";
  if (phase == "checking_extruder_temperature") return "Extruder\nTemp\nCheck";
  if (phase == "paused_nozzle_filament_covered_detected") return "Nozzle\nError";
  if (phase == "calibrate_birdeye_camera") return "Calibration\nBirdEye\nCamera";
  if (phase == "paused_low_fan_speed_heat_break") return "Fan\nError";
  if (phase == "cooling_chamber") return "Cooling\nChamber";
  if (phase == "sweeping_xy_mech_mode") return "XY\nVibration\nSweeping";
  if (phase == "thermal_preconditioning") return "Thermal\nPrecondition.";

  return "Preparing";
}

/**********************************************************
 * SERVICE STATUS HELPERS
 **********************************************************/
bool hasPrinterData() {
  return data.phase.length() > 0 ||
         data.status.length() > 0 ||
         !isnan(data.progress);
}

String portalAccessText() {
  String text = apSsid;
  text += " WiFi\nPASS: ";
  text += apPass;
  text += "\nIP: ";
  text += WiFi.softAPIP().toString();
  text += "\nWEB: ";
  text += cfg.webPass;
  return text;
}

String serviceStatusTitle() {
  if (factoryConfirmPending) return "Factory Reset";
  if (demoMode) return "";
  if (otaActive) return "OTA Update";
  if (wpsActive) return "WPS Setup";
  if (portalMode) return "Connect to";
  if (WiFi.status() != WL_CONNECTED) return "WiFi Lost";
  if (!printerConfigured()) return "Setup Printer";
  if (mqttAuthFailed) return "MQTT Auth";
  if (!mqttConnected) return "MQTT Link";
  if (!hasPrinterData()) return "Printer";
  return "";
}

String serviceStatusDetail() {
  if (factoryConfirmPending) return "Press button\nto confirm";
  if (otaActive) return String(otaProgress) + "%";
  if (wpsActive) return "Press router\nWPS button";
  if (portalMode) return portalAccessText();
  if (WiFi.status() != WL_CONNECTED) return "Reconnecting";
  if (!printerConfigured()) return String("Open config\nWeb: ") + cfg.webPass;
  if (mqttAuthFailed) return "Check code";
  if (!mqttConnected) return "Reconnecting";
  if (!hasPrinterData()) return "Waiting data";
  return "";
}

bool serviceStatusActive() {
  return serviceStatusTitle().length() > 0;
}

/**********************************************************
 * STATUS TEXT
 **********************************************************/
String statusText() {
  String serviceTitle = serviceStatusTitle();
  if (wpsActive) {
    unsigned long elapsed = millis() - wpsStartedMs;
    unsigned long secs = elapsed < wpsTimeoutMs ? (wpsTimeoutMs - elapsed + 999) / 1000 : 0;
    return String("WPS ") + String(secs) + "s";
  }
  if (portalMode) return "Setup";
  if (factoryConfirmPending) return "Confirm";
  if (serviceTitle.length() > 0) return otaActive ? "OTA Update" : "Service";

  if (finishDisplayActive()) return "Finish";
  if (statusPaused() && !objectDetection()) return "Paused";
  if (isOfflineState()) return "Offline";
  if (data.status == "failed") return "Failed";
  if (data.phase == "idle" || data.phase == "Idle") return "Ready";
  if (isPrinting()) return "Printing";
  return "Preparing";
}

/**********************************************************
 * BACKLIGHT CONTROL
 *
 * Full brightness while printing/preparing/paused/failed,
 * during Finish, OTA, WPS and the setup portal. Ready/clock,
 * Offline and service screens (MQTT Link, WiFi Lost, ...)
 * dim to the configured dim level after the timeout.
 * Night mode dims the Ready/clock screen immediately
 * between 22:00 and 07:00 local time.
 *
 * Fades use the LEDC hardware fade (LAC), so transitions
 * stay smooth even when loop() is blocked by LVGL/SPI.
 **********************************************************/
bool nightModeActive() {
  if (!cfg.nightMode) return false;

  time_t now = time(nullptr);
  if (now < 100000) return false;

  struct tm* t = localtime(&now);
  return t->tm_hour >= 22 || t->tm_hour < 7;
}

uint32_t backlightDutyForPercent(uint8_t pct) {
  if (pct > 100) pct = 100;
  uint32_t duty = blGammaTable[pct];
#ifdef TFT_BL_INVERTED
  duty = BL_PWM_MAX - duty;
#endif
  return duty;
}

uint8_t backlightPercentFromDuty(uint32_t duty) {
#ifdef TFT_BL_INVERTED
  duty = duty >= BL_PWM_MAX ? 0 : BL_PWM_MAX - duty;
#endif
  uint8_t best = 0;
  uint32_t bestDiff = 0xFFFFFFFFUL;

  for (uint8_t i = 0; i <= 100; i++) {
    uint32_t d = blGammaTable[i];
    uint32_t diff = d > duty ? d - duty : duty - d;
    if (diff < bestDiff) {
      bestDiff = diff;
      best = i;
    }
  }

  return best;
}

void backlightInit() {
  for (int i = 0; i <= 100; i++) {
    float v = (float)i / 100.0f;
    blGammaTable[i] = (uint16_t)lroundf(powf(v, 2.2f) * (float)BL_PWM_MAX);
  }

  ledcAttach(TFT_BL, BL_PWM_FREQ, BL_PWM_RES);
  blReady = true;
  backlightSetImmediate(80);
}

void backlightSetImmediate(uint8_t pct) {
  if (pct > 100) pct = 100;
  blTargetPct = pct;

  if (blReady) {
    ledcWrite(TFT_BL, backlightDutyForPercent(pct));
  }
}

void backlightStateKeyUpdate(unsigned long now) {
  if (now - blLastKeyMs < 250) return;
  blLastKeyMs = now;

  String key = statusText();
  key += '|';
  key += serviceStatusTitle();

  if (portalMode) key += 'P';
  if (wpsActive) key += 'W';
  if (otaActive) key += 'O';

  if (key != blLastStateKey) {
    blLastStateKey = key;
    blLastActivityMs = now;
  }
}

uint8_t backlightTargetPercent(unsigned long now) {
  if (blOverridePct >= 0) return (uint8_t)blOverridePct;

  bool active = portalMode || wpsActive || otaActive ||
                factoryConfirmPending ||
                finishDisplayActive() ||
                data.status == "failed" ||
                objectDetection() ||
                statusPaused() ||
                isPrinting() ||
                (!isIdleOrOffline() && printerDataSeen);

  if (active) return cfg.brightness;

  if (cfg.dimTimeoutSec == 0) return cfg.brightness;

  if (cfg.nightMode && isIdleOrOffline() && !serviceStatusActive() && nightModeActive()) {
    return cfg.dimBrightness;
  }

  unsigned long timeoutMs = (unsigned long)cfg.dimTimeoutSec * 1000UL;
  if (now - blLastActivityMs >= timeoutMs) return cfg.dimBrightness;

  return cfg.brightness;
}

void serviceBacklight() {
  if (!blReady) return;

  unsigned long now = millis();
  backlightStateKeyUpdate(now);

  uint8_t target = backlightTargetPercent(now);
  if (target == blTargetPct) return;

  uint32_t targetDuty = backlightDutyForPercent(target);
  uint32_t currentDuty = ledcRead(TFT_BL);

  blTargetPct = target;

  if (targetDuty == currentDuty) return;

  uint32_t diff = targetDuty > currentDuty ? targetDuty - currentDuty : currentDuty - targetDuty;
  int fadeMs = (int)(800UL * diff / BL_PWM_MAX);
  if (fadeMs < 120) fadeMs = 120;
  if (fadeMs > 1500) fadeMs = 1500;

  // Hardware fade keeps the transition smooth regardless of loop() blocking.
  if (!ledcFade(TFT_BL, currentDuty, targetDuty, fadeMs)) {
    ledcWrite(TFT_BL, targetDuty);
  }
}

String backlightStatusText() {
  String text = String(backlightPercentFromDuty(ledcRead(TFT_BL))) + "% (target ";
  text += String(backlightTargetPercent(millis())) + "%, ";
  text += String(cfg.brightness) + "/" + String(cfg.dimBrightness) + "%, ";
  text += String(cfg.dimTimeoutSec) + "s";
  if (cfg.nightMode) text += ", night";
  if (blOverridePct >= 0) text += ", override " + String(blOverridePct) + "%";
  text += ")";
  return text;
}

void printBacklightStatus() {
  Serial.print("Backlight: current=");
  Serial.print(backlightPercentFromDuty(ledcRead(TFT_BL)));
  Serial.print("% target=");
  Serial.print(backlightTargetPercent(millis()));
  Serial.print("% bright=");
  Serial.print(cfg.brightness);
  Serial.print("% dim=");
  Serial.print(cfg.dimBrightness);
  Serial.print("% timeout=");
  Serial.print(cfg.dimTimeoutSec);
  Serial.print("s night=");
  Serial.print(cfg.nightMode ? "on" : "off");
  Serial.print(" nightActive=");
  Serial.print(nightModeActive() ? "yes" : "no");
  if (blOverridePct >= 0) {
    Serial.print(" override=");
    Serial.print(blOverridePct);
    Serial.print("%");
  }
  Serial.println();
}

/**********************************************************
 * FINISH LOGIC
 *
 * Po dokončení zobrazí krátce obrazovku Finish.
 **********************************************************/
void updateFinishLogic() {
  if (!printerDataSeen) return;

  bool printingNow = isPrinting();
  bool finishNow = isFinishRaw();

  if (printingNow) {
    printWasActive = true;
  }

  if (finishNow && printWasActive && !finishSeen) {
    finishDisplayUntilMs = millis() + 30000UL;
    finishSeen = true;
    printWasActive = false;
  }

  if (!finishNow) {
    finishSeen = false;
  }

  if (finishDisplayUntilMs > 0 && !finishDisplayActive()) {
    finishDisplayUntilMs = 0;
  }

}

/**********************************************************
 * DISPLAY LAYOUTS
 *
 * Samostatné pozice pro každou obrazovku.
 * Díky tomu lze ladit Ready / Printing / Preparing
 * bez rozbití ostatních obrazovek.
 **********************************************************/
void layoutClockScreen() {
  lv_obj_align(status_label, LV_ALIGN_TOP_MID, 0, 50);
  lv_obj_align(center_label, LV_ALIGN_TOP_MID, 0, 82);
  lv_obj_align(bottom_label, LV_ALIGN_TOP_MID, 0, 145);
}

void layoutPrintingScreen() {
  lv_obj_align(status_label, LV_ALIGN_TOP_MID, 0, 46);
  lv_obj_align(center_label, LV_ALIGN_TOP_MID, 0, 78);
  lv_obj_align(bottom_label, LV_ALIGN_TOP_MID, 0, 140);
  lv_obj_align(temp_row, LV_ALIGN_TOP_MID, 0, 164);
  lv_obj_align(detail_label, LV_ALIGN_TOP_MID, 0, 194);
}

void layoutPreparingScreen() {
  lv_obj_align(status_label, LV_ALIGN_TOP_MID, 0, 46);
  lv_obj_align(preparing_label, LV_ALIGN_TOP_MID, 0, 82);
}

void layoutFinishScreen() {
  lv_obj_align(status_label, LV_ALIGN_TOP_MID, 0, 50);
  lv_obj_align(center_label, LV_ALIGN_TOP_MID, 0, 82);
}

void layoutServiceScreen() {
  lv_obj_align(status_label, LV_ALIGN_TOP_MID, 0, 46);
  lv_obj_align(preparing_label, LV_ALIGN_TOP_MID, 0, 86);
  lv_obj_align(bottom_label, LV_ALIGN_TOP_MID, 0, 156);
}

void layoutSetupScreen() {
  lv_obj_align(status_label, LV_ALIGN_TOP_MID, 0, 42);
  lv_obj_align(preparing_label, LV_ALIGN_TOP_MID, 0, 78);
  lv_obj_align(bottom_label, LV_ALIGN_TOP_MID, 0, 128);
}

void setTempRowVisible(bool visible) {
  if (temp_row == nullptr) return;

  if (visible) {
    lv_obj_clear_flag(temp_row, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_add_flag(temp_row, LV_OBJ_FLAG_HIDDEN);
  }
}

int animatedArcValue(int target, bool smooth) {
  if (!smooth) {
    displayedArcValue = target;
    arcSmoothWasActive = false;
    return target;
  }

  if (!arcSmoothWasActive) {
    displayedArcValue = target;
    arcSmoothWasActive = true;
    return target;
  }

  float diff = target - displayedArcValue;

  float diffAbs = diff < 0 ? -diff : diff;

  if (diffAbs < 0.35) {
    displayedArcValue = target;
  } else {
    float step = diff * 0.28;

    if (step > 0 && step < 0.6) step = 0.6;
    if (step < 0 && step > -0.6) step = -0.6;

    displayedArcValue += step;
  }

  if (displayedArcValue < 0) displayedArcValue = 0;
  if (displayedArcValue > 100) displayedArcValue = 100;

  return (int)round(displayedArcValue);
}

void serviceDisplayDuringSetup(uint16_t waitMs) {
  uint32_t now = millis();
  lv_tick_inc(now - lastTick);
  lastTick = now;
  lv_timer_handler();
  delay(waitMs);
}

/**********************************************************
 * UI RENDER CACHE
 *
 * Re-applying identical texts/styles to LVGL invalidates
 * widgets and triggers full redraws; cache the rendered
 * state and only touch LVGL when a value actually changes.
 **********************************************************/
enum UiScreenKind : int8_t {
  UI_SCREEN_NONE = -1,
  UI_SCREEN_SERVICE = 0,
  UI_SCREEN_PORTAL,
  UI_SCREEN_FINISH,
  UI_SCREEN_FAILED,
  UI_SCREEN_PRINTING,
  UI_SCREEN_CLOCK,
  UI_SCREEN_PREPARING
};

struct UiRenderCache {
  bool initialized = false;
  int8_t screen = UI_SCREEN_NONE;
  int16_t arcValue = -1;
  uint32_t arcColor = 0xFFFFFFFFUL;
  String status;
  String center;
  String preparing;
  String bottom;
  String detail;
  String nozzle;
  String bed;
  bool tempsVisible = false;
};

UiRenderCache uiCache;

void uiInvalidateCache() {
  uiCache.initialized = false;
  uiCache.screen = UI_SCREEN_NONE;
  uiCache.arcValue = -1;
  uiCache.arcColor = 0xFFFFFFFFUL;
  uiCache.status = "";
  uiCache.center = "";
  uiCache.preparing = "";
  uiCache.bottom = "";
  uiCache.detail = "";
  uiCache.nozzle = "";
  uiCache.bed = "";
  uiCache.tempsVisible = false;
}

void uiSetLabelText(lv_obj_t *label, String &cache, const String &value) {
  if (uiCache.initialized && cache == value) return;

  cache = value;
  lv_label_set_text(label, cache.c_str());
}

void uiSetTempRowVisible(bool visible) {
  if (uiCache.initialized && uiCache.tempsVisible == visible) return;

  uiCache.tempsVisible = visible;
  setTempRowVisible(visible);
}

void showBootMessage(String title, String detail) {
  if (status_label == nullptr) return;

  layoutServiceScreen();

  displayedArcValue = 0;
  arcSmoothWasActive = false;
  lv_arc_set_value(progress_arc, 0);
  lv_obj_set_style_arc_color(progress_arc, lv_color_hex(0x0A84FF), LV_PART_INDICATOR);

  lv_label_set_text(status_label, title.c_str());
  lv_label_set_text(center_label, "");
  lv_label_set_text(preparing_label, detail.c_str());
  lv_label_set_text(bottom_label, "");
  lv_label_set_text(temps_label, "");
  lv_label_set_text(detail_label, "");
  setTempRowVisible(false);

  lv_obj_add_flag(center_label, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(preparing_label, LV_OBJ_FLAG_HIDDEN);

  uiInvalidateCache();

  serviceDisplayDuringSetup(5);
}

/**********************************************************
 * LVGL UI SETUP
 *
 * Vytvoření všech prvků na displeji.
 **********************************************************/
void setupLvglUi() {
  lv_obj_t *screen = lv_screen_active();

  lv_obj_set_style_bg_color(screen, lv_color_hex(0x000000), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, LV_PART_MAIN);

  progress_arc = lv_arc_create(screen);
  lv_obj_set_size(progress_arc, 210, 210);
  lv_obj_align(progress_arc, LV_ALIGN_CENTER, 0, 0);

  lv_arc_set_range(progress_arc, 0, 100);
  lv_arc_set_value(progress_arc, 0);
  lv_arc_set_bg_angles(progress_arc, 135, 45);
  lv_obj_remove_style(progress_arc, NULL, LV_PART_KNOB);

  lv_obj_set_style_arc_width(progress_arc, 12, LV_PART_MAIN);
  lv_obj_set_style_arc_width(progress_arc, 12, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(progress_arc, lv_color_hex(0x303030), LV_PART_MAIN);
  lv_obj_set_style_arc_color(progress_arc, lv_color_hex(0x00AE42), LV_PART_INDICATOR);

  status_label = lv_label_create(screen);
  lv_label_set_text(status_label, "Starting");
  lv_obj_set_width(status_label, 220);
  lv_obj_set_style_text_align(status_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  lv_obj_set_style_text_color(status_label, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_text_font(status_label, &lv_font_montserrat_16, LV_PART_MAIN);
  lv_obj_align(status_label, LV_ALIGN_TOP_MID, 0, 50);

  center_label = lv_label_create(screen);
  lv_label_set_text(center_label, "--:--");
  lv_obj_set_width(center_label, 240);
  lv_obj_set_style_text_align(center_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  lv_obj_set_style_text_color(center_label, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_text_font(center_label, &lv_font_montserrat_48, LV_PART_MAIN);
  lv_obj_align(center_label, LV_ALIGN_TOP_MID, 0, 82);

  preparing_label = lv_label_create(screen);
  lv_label_set_text(preparing_label, "");
  lv_obj_set_width(preparing_label, 220);
  lv_obj_set_style_text_align(preparing_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  lv_obj_set_style_text_color(preparing_label, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_text_font(preparing_label, &lv_font_montserrat_28, LV_PART_MAIN);
  lv_obj_align(preparing_label, LV_ALIGN_TOP_MID, 0, 82);

  bottom_label = lv_label_create(screen);
  lv_label_set_text(bottom_label, "");
  lv_obj_set_width(bottom_label, 210);
  lv_obj_set_style_text_align(bottom_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  lv_obj_set_style_text_color(bottom_label, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_text_font(bottom_label, &lv_font_montserrat_16, LV_PART_MAIN);
  lv_obj_set_style_text_line_space(bottom_label, 2, LV_PART_MAIN);
  lv_obj_align(bottom_label, LV_ALIGN_TOP_MID, 0, 140);

  temps_label = lv_label_create(screen);
  lv_label_set_text(temps_label, "");
  lv_obj_set_width(temps_label, 220);
  lv_obj_set_style_text_align(temps_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  lv_obj_set_style_text_color(temps_label, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_text_font(temps_label, &lv_font_montserrat_20, LV_PART_MAIN);
  lv_obj_align(temps_label, LV_ALIGN_TOP_MID, 0, 164);
  lv_obj_add_flag(temps_label, LV_OBJ_FLAG_HIDDEN);

  temp_row = lv_obj_create(screen);
  lv_obj_remove_style_all(temp_row);
  lv_obj_set_size(temp_row, 160, 24);
  lv_obj_align(temp_row, LV_ALIGN_TOP_MID, 0, 164);
  lv_obj_add_flag(temp_row, LV_OBJ_FLAG_HIDDEN);

  nozzle_icon = lv_line_create(temp_row);
  lv_line_set_points(nozzle_icon, nozzleIconPoints, sizeof(nozzleIconPoints) / sizeof(nozzleIconPoints[0]));
  lv_obj_set_size(nozzle_icon, 16, 16);
  lv_obj_set_pos(nozzle_icon, 13, 4);
  lv_obj_set_style_line_width(nozzle_icon, 2, LV_PART_MAIN);
  lv_obj_set_style_line_color(nozzle_icon, lv_color_hex(0x00AE42), LV_PART_MAIN);
  lv_obj_set_style_line_rounded(nozzle_icon, true, LV_PART_MAIN);

  nozzle_temp_label = lv_label_create(temp_row);
  lv_label_set_text(nozzle_temp_label, "--°");
  lv_obj_set_width(nozzle_temp_label, 48);
  lv_obj_set_pos(nozzle_temp_label, 33, 0);
  lv_obj_set_style_text_align(nozzle_temp_label, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
  lv_obj_set_style_text_color(nozzle_temp_label, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_text_font(nozzle_temp_label, &lv_font_montserrat_20, LV_PART_MAIN);

  bed_icon = lv_line_create(temp_row);
  lv_line_set_points(bed_icon, bedIconPoints, sizeof(bedIconPoints) / sizeof(bedIconPoints[0]));
  lv_obj_set_size(bed_icon, 18, 14);
  lv_obj_set_pos(bed_icon, 86, 5);
  lv_obj_set_style_line_width(bed_icon, 2, LV_PART_MAIN);
  lv_obj_set_style_line_color(bed_icon, lv_color_hex(0x00AE42), LV_PART_MAIN);
  lv_obj_set_style_line_rounded(bed_icon, true, LV_PART_MAIN);

  bed_temp_label = lv_label_create(temp_row);
  lv_label_set_text(bed_temp_label, "--°");
  lv_obj_set_width(bed_temp_label, 48);
  lv_obj_set_pos(bed_temp_label, 108, 0);
  lv_obj_set_style_text_align(bed_temp_label, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
  lv_obj_set_style_text_color(bed_temp_label, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_text_font(bed_temp_label, &lv_font_montserrat_20, LV_PART_MAIN);

  detail_label = lv_label_create(screen);
  lv_label_set_text(detail_label, "");
  lv_obj_set_width(detail_label, 220);
  lv_obj_set_style_text_align(detail_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  lv_obj_set_style_text_color(detail_label, lv_color_hex(0x00AE42), LV_PART_MAIN);
  lv_obj_set_style_text_font(detail_label, &lv_font_montserrat_20, LV_PART_MAIN);
  lv_obj_align(detail_label, LV_ALIGN_TOP_MID, 0, 194);
}

/**********************************************************
 * DISPLAY UPDATE
 *
 * Přepočítá aktuální obrazovku podle dat tiskárny.
 *
 * ARC barvy:
 * - zelená  = Ready / Printing
 * - modrá   = Preparing
 * - oranžová = Paused
 * - červená = Object detection / error
 * - šedá    = Offline
 **********************************************************/
void uiApplyScreen(uint8_t kind) {
  if (uiCache.initialized && uiCache.screen == (int8_t)kind) return;

  uiCache.screen = (int8_t)kind;

  switch (kind) {
    case UI_SCREEN_PORTAL:
      layoutSetupScreen();
      lv_obj_add_flag(center_label, LV_OBJ_FLAG_HIDDEN);
      lv_obj_clear_flag(preparing_label, LV_OBJ_FLAG_HIDDEN);
      break;
    case UI_SCREEN_SERVICE:
    case UI_SCREEN_FAILED:
      layoutServiceScreen();
      lv_obj_add_flag(center_label, LV_OBJ_FLAG_HIDDEN);
      lv_obj_clear_flag(preparing_label, LV_OBJ_FLAG_HIDDEN);
      break;
    case UI_SCREEN_FINISH:
      layoutFinishScreen();
      lv_obj_clear_flag(center_label, LV_OBJ_FLAG_HIDDEN);
      lv_obj_add_flag(preparing_label, LV_OBJ_FLAG_HIDDEN);
      break;
    case UI_SCREEN_PRINTING:
      layoutPrintingScreen();
      lv_obj_clear_flag(center_label, LV_OBJ_FLAG_HIDDEN);
      lv_obj_add_flag(preparing_label, LV_OBJ_FLAG_HIDDEN);
      break;
    case UI_SCREEN_CLOCK:
      layoutClockScreen();
      lv_obj_clear_flag(center_label, LV_OBJ_FLAG_HIDDEN);
      lv_obj_add_flag(preparing_label, LV_OBJ_FLAG_HIDDEN);
      break;
    default:
      layoutPreparingScreen();
      lv_obj_add_flag(center_label, LV_OBJ_FLAG_HIDDEN);
      lv_obj_clear_flag(preparing_label, LV_OBJ_FLAG_HIDDEN);
      break;
  }

  uiSetTempRowVisible(kind == UI_SCREEN_PRINTING);
}

void updateUi() {
  updateFinishLogic();

  uint32_t nowSec = currentSeconds();
  bool finishActive = finishDisplayActive();
  bool serviceActive = serviceStatusActive();
  String serviceTitle = serviceStatusTitle();

  int arcValue = 0;
  bool smoothArc = false;
  lv_color_t arcColor = lv_color_hex(0x00AE42);

  if (serviceActive) {
    if (otaActive) {
      arcValue = otaProgress;
      arcColor = lv_color_hex(0x00AE42);
    } else if (serviceTitle == "MQTT Link" || serviceTitle == "Printer" || serviceTitle == "WPS Setup") {
      int s = nowSec % 20;
      arcValue = s <= 10 ? s * 10 : (20 - s) * 10;
      arcColor = lv_color_hex(0x0A84FF);
    } else {
      arcValue = 100;
      arcColor = (nowSec % 2 == 0) ? lv_color_hex(0xF5272A) : lv_color_hex(0x303030);
    }

  } else if (finishActive) {
    arcValue = 100;
    arcColor = (nowSec % 2 == 0) ? lv_color_hex(0x00AE42) : lv_color_hex(0x303030);

  } else if (data.status == "failed") {
    arcValue = 100;
    arcColor = lv_color_hex(0xF5272A);

  } else if (objectDetection()) {
    arcValue = 100;
    arcColor = (nowSec % 2 == 0) ? lv_color_hex(0xF5272A) : lv_color_hex(0x303030);

  } else if (statusPaused()) {
    arcValue = (int)realProgress();
    smoothArc = true;
    arcColor = (nowSec % 2 == 0) ? lv_color_hex(0xFF9500) : lv_color_hex(0x303030);

  } else if (isPrinting()) {
    arcValue = (int)realProgress();
    smoothArc = true;
    arcColor = lv_color_hex(0x00AE42);

  } else if (isOfflineState()) {
    arcValue = 100;
    arcColor = lv_color_hex(0x8E8E93);

  } else if (isIdleOrOffline()) {
    arcValue = 100;
    arcColor = lv_color_hex(0x00AE42);

  } else {
    int s = nowSec % 20;
    arcValue = s <= 10 ? s * 10 : (20 - s) * 10;
    arcColor = lv_color_hex(0x0A84FF);
  }

  int newArcValue = animatedArcValue(arcValue, smoothArc);
  if (!uiCache.initialized || newArcValue != uiCache.arcValue) {
    uiCache.arcValue = newArcValue;
    lv_arc_set_value(progress_arc, newArcValue);
  }

  uint32_t arcColorKey = lv_color_to_u32(arcColor);
  if (!uiCache.initialized || arcColorKey != uiCache.arcColor) {
    uiCache.arcColor = arcColorKey;
    lv_obj_set_style_arc_color(progress_arc, arcColor, LV_PART_INDICATOR);
  }

  String statusLine = statusText();
  if (demoMode) statusLine += " DEMO";
  uiSetLabelText(status_label, uiCache.status, statusLine);

  uint8_t screenKind = UI_SCREEN_PREPARING;
  String centerText = "";
  String preparingValue = "";
  String bottomValue = "";
  String detailValue = "";
  String nozzleValue = "";
  String bedValue = "";

  if (serviceActive) {
    screenKind = portalMode ? UI_SCREEN_PORTAL : UI_SCREEN_SERVICE;
    preparingValue = serviceTitle;
    bottomValue = serviceStatusDetail();

  } else if (finishActive) {
    screenKind = UI_SCREEN_FINISH;
    centerText = "100%";

  } else if (data.status == "failed") {
    screenKind = UI_SCREEN_FAILED;
    preparingValue = preparingText();
    if (data.printError != 0) {
      bottomValue = "Err " + String(data.printError);
    }

  } else if (isPrinting()) {
    screenKind = UI_SCREEN_PRINTING;
    centerText = String((int)round(realProgress())) + "%";
    bottomValue = filamentText();
    nozzleValue = isnan(data.nozzleTemp) ? "--°" : String((int)round(data.nozzleTemp)) + "°";
    bedValue = isnan(data.bedTemp) ? "--°" : String((int)round(data.bedTemp)) + "°";

    int slide = nowSec % 9;
    String finish = finishTimeText();

    if (slide < 3 && finish.length() > 0) {
      detailValue = finish;
    } else if (slide < 6 && !isnan(data.currentLayer) && !isnan(data.totalLayers)) {
      detailValue = String((int)data.currentLayer) + " / " + String((int)data.totalLayers);
    }

  } else if (isIdleOrOffline()) {
    screenKind = UI_SCREEN_CLOCK;
    centerText = currentTimeText();
    bottomValue = currentDateText();

  } else {
    screenKind = UI_SCREEN_PREPARING;
    preparingValue = preparingText();
  }

  uiApplyScreen(screenKind);

  uiSetLabelText(center_label, uiCache.center, centerText);
  uiSetLabelText(preparing_label, uiCache.preparing, preparingValue);
  uiSetLabelText(bottom_label, uiCache.bottom, bottomValue);
  uiSetLabelText(detail_label, uiCache.detail, detailValue);

  if (screenKind == UI_SCREEN_PRINTING) {
    uiSetLabelText(nozzle_temp_label, uiCache.nozzle, nozzleValue);
    uiSetLabelText(bed_temp_label, uiCache.bed, bedValue);
  }

  uiCache.initialized = true;
}

/**********************************************************
 * TIME SETUP
 **********************************************************/
void setupTime() {
  normalizeTimeZoneConfig();
  configTzTime(cfg.tzPosix.c_str(), "pool.ntp.org", "time.nist.gov");
}

/**********************************************************
 * OTA UPDATE SETUP
 **********************************************************/
void setupOta() {
  if (otaReady) return;
  if (portalMode || WiFi.status() != WL_CONNECTED) return;

  if (cfg.otaPass.isEmpty()) {
    Serial.println("OTA disabled: no OTA password configured");
    return;
  }

  ArduinoOTA.setHostname("circle-a1-monitor");
  ArduinoOTA.setPassword(cfg.otaPass.c_str());

  ArduinoOTA.onStart([]() {
    otaActive = true;
    otaProgress = 0;
    uiDirty = true;
    Serial.println("OTA start");
  });

  ArduinoOTA.onEnd([]() {
    otaProgress = 100;
    uiDirty = true;
    Serial.println("OTA end");
  });

  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
    if (total > 0) {
      otaProgress = (progress * 100) / total;
      uiDirty = true;
    }
  });

  ArduinoOTA.onError([](ota_error_t error) {
    otaActive = false;
    uiDirty = true;

    Serial.print("OTA error: ");
    Serial.println((int)error);
  });

  ArduinoOTA.begin();
  otaReady = true;

  Serial.println("OTA ready");
}

/**********************************************************
 * WIFI WATCHDOG
 *
 * Own reconnect loop with backoff and portal handling:
 * - portal mode exits automatically when the STA reconnects;
 * - a long outage reopens the setup portal until WiFi returns.
 **********************************************************/
void exitPortalMode() {
  portalMode = false;

  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);

  Serial.println("Portal stopped: WiFi connected");
  Serial.print("STA IP: ");
  Serial.println(WiFi.localIP());

  setupTime();
  setupOta();

  mqttAttemptCount = 0;
  mqttRetryDelayMs = 0;
  mqttLastAttemptMs = 0;
  uiDirty = true;
}

void serviceWifi() {
  bool connected = WiFi.status() == WL_CONNECTED;
  unsigned long now = millis();

  if (connected) {
    if (portalMode) {
      exitPortalMode();
    }

    if (!wifiWasConnected) {
      wifiWasConnected = true;
      wifiDisconnectedSinceMs = 0;
      wifiRetryDelayMs = wifiRetryMinMs;

      Serial.println("WiFi connected");
      Serial.print("STA IP: ");
      Serial.println(WiFi.localIP());

      mqttAttemptCount = 0;
      mqttRetryDelayMs = 0;
      mqttLastAttemptMs = 0;
      uiDirty = true;
    }

    return;
  }

  if (wifiWasConnected) {
    wifiWasConnected = false;
    wifiDisconnectedSinceMs = now;
    wifiRetryDelayMs = wifiRetryMinMs;
    wifiLastAttemptMs = now;

    Serial.println("WiFi lost, reconnecting...");
    uiDirty = true;
  } else if (wifiDisconnectedSinceMs == 0) {
    wifiDisconnectedSinceMs = now;
    wifiLastAttemptMs = now;
  }

  if (cfg.wifiSsid.isEmpty() || wpsActive) {
    return;
  }

  if (now - wifiLastAttemptMs >= wifiRetryDelayMs) {
    wifiLastAttemptMs = now;

    Serial.print("WiFi retry, delay was ");
    Serial.print(wifiRetryDelayMs);
    Serial.println(" ms");

    WiFi.begin(cfg.wifiSsid.c_str(), cfg.wifiPass.c_str());

    if (wifiRetryDelayMs < wifiRetryMaxMs) {
      wifiRetryDelayMs *= 2;
      if (wifiRetryDelayMs > wifiRetryMaxMs) wifiRetryDelayMs = wifiRetryMaxMs;
    }
  }

  if (!portalMode && now - wifiDisconnectedSinceMs >= wifiPortalReopenMs) {
    Serial.println("WiFi lost for too long, reopening setup portal");
    startPortal();
    uiDirty = true;
  }
}

/**********************************************************
 * DISPLAY SETUP
 **********************************************************/
void setupDisplay() {
  spi.begin(TFT_SCLK, -1, TFT_MOSI, TFT_CS);

  tft.begin(TFT_SPI_FREQ);
  tft.setRotation(0);
  tft.fillScreen(GC9A01A_BLACK);
  backlightInit();

  lv_init();

  disp = lv_display_create(240, 240);
  lv_display_set_flush_cb(disp, flush_cb);
  lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
  lv_display_set_buffers(
    disp,
    draw_buf,
    NULL,
    sizeof(draw_buf),
    LV_DISPLAY_RENDER_MODE_PARTIAL
  );

  setupLvglUi();

  lastTick = millis();
  serviceDisplayDuringSetup(5);
}

/**********************************************************
 * SETUP
 **********************************************************/
void setup() {
  Serial.begin(115200);
  pinMode(BTN_BOOT_PIN, INPUT_PULLUP);
  delay(800);

  setupDisplay();
  showBootMessage("Starting", "Loading config");
  loadConfig();
  backlightSetImmediate(cfg.brightness);

  csrfToken = randomHex(16);
  mqttClientId = "circle-a1-" + randomHex(4);
  WiFi.onEvent(onWifiWpsEvent);
  WiFi.setAutoReconnect(false);
  Serial.print("Web UI login: ");
  Serial.print(webAuthUser);
  Serial.print(" / ");
  Serial.println(cfg.webPass);

  bool wifiOk = connectWifi();

  if (!wifiOk) {
    if (cfg.wifiSsid.isEmpty()) {
      Serial.println("No WiFi configured, starting automatic WPS PBC...");
      if (startWps()) {
        while (wpsActive) {
          serviceWps(false);
          updateUi();
          serviceDisplayDuringSetup(20);
        }
      }
    }

    startPortal();
    updateUi();
    serviceDisplayDuringSetup(5);
  }

  if (wifiOk) {
    showBootMessage("Time", "Syncing clock");
    setupTime();
    showBootMessage("OTA", "Starting");
    setupOta();

    if (printerConfigured()) {
      showBootMessage("Printer", "Connecting");
    } else {
      showBootMessage("Setup", "Open config");
    }
  }

  updateUi();
  serviceDisplayDuringSetup(5);
}

/**********************************************************
 * MAIN LOOP
 *
 * serviceMqtt() keeps the local MQTT connection to the printer alive
 * and reconnects with backoff when it drops.
 **********************************************************/
void loop() {
  serviceWps();
  serviceWifi();
  serviceButton();
  handleSerialCommands();
  serviceDemo();
  serviceBacklight();

  uint32_t now = millis();
  lv_tick_inc(now - lastTick);
  lastTick = now;

  server.handleClient();

  if (!otaActive && !demoMode) {
    serviceMqtt();
  }

  if (WiFi.status() == WL_CONNECTED) {
    if (otaReady) {
      ArduinoOTA.handle();
    }

    if (otaActive) {
      if (uiDirty || millis() - lastUiUpdate > uiUpdateInterval) {
        uiDirty = false;
        lastUiUpdate = millis();
        updateUi();
      }

      lv_timer_handler();
      delay(5);
      return;
    }

  }

  if (uiDirty || millis() - lastUiUpdate > uiUpdateInterval) {
    uiDirty = false;
    lastUiUpdate = millis();
    updateUi();
  }

  lv_timer_handler();
  delay(5);
}
