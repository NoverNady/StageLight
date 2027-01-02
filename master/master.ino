/*
 * ============================================================================
 * StageLight — Shadow Theater 3-Curtain RGB Lighting Controller
 * MASTER FIRMWARE (ESP32 DevKit 38-Pin) — With Dual-Mode OTA Support
 * ============================================================================
 * Board ID:      1 (Master)
 * IR Emitter:    GPIO 4 (driving 2N2222 NPN low-side switch -> IR LED)
 * Wi-Fi SoftAP:  SSID "StageLight" | Pass "12345678" | IP 192.168.4.1 | Ch 1
 * UDP Sync Port: 4210
 * Web UI:        http://192.168.4.1/ (served gzipped from PROGMEM web_ui.h)
 * Partition:     Default 4MB with spiffs (1.2MB APP/1.5MB SPIFFS)
 *
 * Required Arduino Libraries:
 *   1. IRremoteESP8266 (by David Conran / Crankshaft)
 *   2. ArduinoJson (v6.x or v7.x by Benoit Blanchon)
 * ============================================================================
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <LittleFS.h>
#include <ArduinoJson.h>

#include "protocol.h"
#include "ir_controller.h"
#include "udp_sync.h"
#include "show_engine.h"
#include "ota_manager.h"
#include "web_ui.h"

// Hardware pin configuration
static const uint16_t MASTER_IR_PIN = 4;

// ArduinoJson v6 / v7 seamless compatibility macros
#if ARDUINOJSON_VERSION_MAJOR >= 7
  #define SL_JSON_DOC(name, cap)         JsonDocument name
  #define SL_ADD_ARRAY(parent, key)      (parent)[key].to<JsonArray>()
  #define SL_ADD_OBJECT(parent, key)     (parent)[key].to<JsonObject>()
  #define SL_ARRAY_ADD_OBJ(arr)          (arr).add<JsonObject>()
#else
  #define SL_JSON_DOC(name, cap)         DynamicJsonDocument name(cap)
  #define SL_ADD_ARRAY(parent, key)      (parent).createNestedArray(key)
  #define SL_ADD_OBJECT(parent, key)     (parent).createNestedObject(key)
  #define SL_ARRAY_ADD_OBJ(arr)          (arr).createNestedObject()
#endif

// Core subsystems
IrController   irController(MASTER_IR_PIN);
UdpSyncManager udpSync;
ShowEngine     showEngine(irController, udpSync);
OtaManager     otaManager(udpSync, showEngine);
WebServer      server(80);

// Pump callback passed to OtaManager so HTTP/UDP remain responsive during cloud fetches
static void otaPumpCallback() {
  server.handleClient();
  udpSync.update();
  irController.update();
}

// ============================================================================
// HTTP Helpers
// ============================================================================
static void sendJson(int statusCode, const String& body) {
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(statusCode, "application/json; charset=utf-8", body);
}

static void sendOkJson(const char* extraJson = nullptr) {
  if (extraJson && extraJson[0] != '\0') {
    String body = String("{\"ok\":true,") + extraJson + "}";
    sendJson(200, body);
  } else {
    sendJson(200, "{\"ok\":true}");
  }
}

static void sendErrorJson(int statusCode, const char* message) {
  SL_JSON_DOC(doc, 384);
  doc["ok"] = false;
  doc["error"] = message;
  String out;
  serializeJson(doc, out);
  sendJson(statusCode, out);
}

static void handleCorsPreflight() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
  server.send(204);
}

// ============================================================================
// Stage & Timeline Route Handlers
// ============================================================================
static void handleRoot() {
  server.sendHeader("Content-Encoding", "gzip");
  server.sendHeader("Cache-Control", "no-cache");
  server.send_P(200, "text/html; charset=utf-8",
                reinterpret_cast<const char*>(WEB_UI_GZ),
                WEB_UI_GZ_LEN);
}

static void handleGetState() {
  SL_JSON_DOC(doc, 2560);

  doc["fwVersion"]  = MASTER_FW_VERSION;
  doc["playback"]   = showEngine.getPlaybackStateStr();
  doc["elapsedMs"]  = showEngine.getElapsedMs();
  doc["nextCueIdx"] = showEngine.getNextCueIdx();
  doc["cueCount"]   = showEngine.getCueCount();
  doc["durationMs"] = showEngine.getDurationMs();

  const StageConfig& cfg = showEngine.getConfig();
  doc["autoOnBeforeColor"] = cfg.autoOnBeforeColor;
  doc["wakeDelayMs"]       = cfg.wakeDelayMs;
  doc["dimSteps"]          = cfg.dimSteps;
  doc["stepDelayMs"]       = cfg.stepDelayMs;
  doc["preDimBeforeOff"]   = cfg.preDimBeforeOff;

  JsonObject mapping = SL_ADD_OBJECT(doc, "mapping");
  mapping["right"]  = cfg.slotToBoard[SLOT_RIGHT];
  mapping["center"] = cfg.slotToBoard[SLOT_CENTER];
  mapping["left"]   = cfg.slotToBoard[SLOT_LEFT];

  JsonArray boards = SL_ADD_ARRAY(doc, "boards");
  for (uint8_t b = 1; b <= BOARD_COUNT; b++) {
    JsonObject obj = SL_ARRAY_ADD_OBJ(boards);
    obj["id"]             = b;
    obj["online"]         = udpSync.isBoardOnline(b);
    obj["family"]         = irFamilyToStr(cfg.boardFamily[b - 1]);
    obj["reportedFamily"] = udpSync.getBoardReportedFamilyStr(b);
    obj["familySynced"]   = udpSync.isBoardFamilySynced(b);
    obj["ip"]             = udpSync.getBoardIpString(b);
    obj["lastSeenMs"]     = udpSync.getLastSeenAgoMs(b);
    obj["version"]        = udpSync.getBoardVersion(b);
    obj["otaState"]       = udpSync.getBoardOtaState(b);
    obj["otaDetail"]      = udpSync.getBoardOtaDetail(b);
  }

  static const char* SLOT_NAMES[SLOT_COUNT] = { "right", "center", "left" };
  JsonArray curtains = SL_ADD_ARRAY(doc, "curtains");
  for (uint8_t s = 0; s < SLOT_COUNT; s++) {
    const CurtainState& st = showEngine.getCurtainState(s);
    const uint8_t boardId = cfg.slotToBoard[s];
    JsonObject obj = SL_ARRAY_ADD_OBJ(curtains);
    obj["slot"]     = SLOT_NAMES[s];
    obj["boardId"]  = boardId;
    obj["online"]   = udpSync.isBoardOnline(boardId);
    obj["power"]    = st.power;
    obj["colorKey"] = st.colorKey;
    obj["modeKey"]  = st.modeKey;
    obj["lastKey"]  = st.lastKey;
    obj["dimLevel"] = st.dimLevel;
  }

  String out;
  serializeJson(doc, out);
  sendJson(200, out);
}

static void handlePostCmd() {
  if (!server.hasArg("plain")) {
    sendErrorJson(400, "Missing request body");
    return;
  }

  SL_JSON_DOC(doc, 256);
  DeserializationError err = deserializeJson(doc, server.arg("plain"));
  if (err) {
    sendErrorJson(400, "Invalid JSON");
    return;
  }

  const uint8_t mask = doc["mask"] | 0;
  const int keyIdx   = doc["keyIdx"] | -1;
  if (mask == 0 || mask > 0x07 || keyIdx < 0 || keyIdx >= KEY_COUNT) {
    sendErrorJson(400, "Invalid mask or keyIdx");
    return;
  }

  showEngine.dispatchSlotCommand(mask, static_cast<uint8_t>(keyIdx), true);
  sendOkJson();
}

static void handleGetCues() {
  SL_JSON_DOC(doc, 16384);
  doc["maxCues"] = MAX_SHOW_CUES;
  JsonArray arr = SL_ADD_ARRAY(doc, "cues");

  const uint16_t count = showEngine.getCueCount();
  for (uint16_t i = 0; i < count; i++) {
    const ShowCue& c = showEngine.getCue(i);
    JsonObject obj = SL_ARRAY_ADD_OBJ(arr);
    obj["timeMs"]     = c.timeMs;
    obj["mask"]       = c.mask;
    obj["keyIdx"]     = c.keyIdx;
    obj["transition"] = c.transition;
    if (c.modeSpeedSteps != 0) {
      obj["modeSpeedSteps"] = c.modeSpeedSteps;
    }
    if (c.keyIdx == KEY_CUSTOM_CYCLE && c.cycleCount >= 2) {
      JsonArray cols = SL_ADD_ARRAY(obj, "cycleColors");
      for (uint8_t k = 0; k < c.cycleCount; k++) {
        cols.add(c.cycleColors[k]);
      }
      obj["cycleIntervalMs"] = c.cycleIntervalMs;
    }
    obj["label"]      = c.label;
  }

  String out;
  serializeJson(doc, out);
  sendJson(200, out);
}

static void handlePostCues() {
  if (!server.hasArg("plain")) {
    sendErrorJson(400, "Missing request body");
    return;
  }

  SL_JSON_DOC(doc, 16384);
  DeserializationError err = deserializeJson(doc, server.arg("plain"));
  if (err) {
    sendErrorJson(400, "Invalid JSON");
    return;
  }

  JsonArray arr = doc["cues"].as<JsonArray>();
  if (arr.isNull()) {
    sendErrorJson(400, "Missing cues array");
    return;
  }

  static ShowCue staging[MAX_SHOW_CUES];
  uint16_t count = 0;

  for (JsonVariant v : arr) {
    if (count >= MAX_SHOW_CUES) break;
    JsonObject obj = v.as<JsonObject>();
    if (obj.isNull()) continue;

    ShowCue& c = staging[count];
    memset(&c, 0, sizeof(ShowCue));
    c.timeMs = obj["timeMs"] | 0UL;
    c.mask   = static_cast<uint8_t>((obj["mask"] | 0) & 0x07);
    const int key = obj["keyIdx"] | static_cast<int>(KEY_WHITE);
    if (key == KEY_CUSTOM_CYCLE) {
      c.keyIdx = KEY_CUSTOM_CYCLE;
      JsonArray cols = obj["cycleColors"].as<JsonArray>();
      uint8_t cc = 0;
      if (!cols.isNull()) {
        for (JsonVariant cv : cols) {
          if (cc >= MAX_CYCLE_COLORS) break;
          int colKey = cv | -1;
          if (colKey >= 0 && colKey < KEY_COUNT && isColorKey(static_cast<uint8_t>(colKey))) {
            c.cycleColors[cc++] = static_cast<uint8_t>(colKey);
          }
        }
      }
      c.cycleCount = cc;
      c.cycleIntervalMs = static_cast<uint16_t>(obj["cycleIntervalMs"] | static_cast<int>(DEFAULT_CYCLE_INTERVAL_MS));
    } else {
      c.keyIdx = (key >= 0 && key < KEY_COUNT) ? static_cast<uint8_t>(key) : static_cast<uint8_t>(KEY_WHITE);
      c.cycleCount = 0;
      c.cycleIntervalMs = DEFAULT_CYCLE_INTERVAL_MS;
    }
    const int trans = obj["transition"] | 0;
    c.transition = (trans >= 0 && trans <= TRANS_DIP_DIM) ? static_cast<uint8_t>(trans) : static_cast<uint8_t>(TRANS_INSTANT);
    const int speedSteps = obj["modeSpeedSteps"] | 0;
    c.modeSpeedSteps = static_cast<int8_t>(speedSteps < -4 ? -4 : (speedSteps > 4 ? 4 : speedSteps));
    const char* lbl = obj["label"] | "";
    ShowEngine::copyUtf8Safe(c.label, CUE_LABEL_BYTES, lbl);

    if (c.mask != 0 && (c.keyIdx != KEY_CUSTOM_CYCLE || c.cycleCount >= 2)) {
      count++;
    }
  }

  if (!showEngine.setCues(staging, count, true)) {
    sendErrorJson(500, "Failed to persist cues to flash");
    return;
  }

  char extra[32];
  snprintf(extra, sizeof(extra), "\"savedCount\":%u", static_cast<unsigned int>(count));
  sendOkJson(extra);
}

static void handleShowStart() {
  uint32_t fromMs = 0;
  if (server.hasArg("plain") && server.arg("plain").length() > 0) {
    SL_JSON_DOC(doc, 256);
    if (!deserializeJson(doc, server.arg("plain"))) {
      fromMs = doc["fromMs"] | 0UL;
    }
  }
  showEngine.startShow(fromMs);
  sendOkJson();
}

static void handleShowPause() {
  showEngine.pauseShow();
  sendOkJson();
}

static void handleShowResume() {
  showEngine.resumeShow();
  sendOkJson();
}

static void handleShowStop() {
  bool blackout = false;
  if (server.hasArg("plain") && server.arg("plain").length() > 0) {
    SL_JSON_DOC(doc, 256);
    if (!deserializeJson(doc, server.arg("plain"))) {
      blackout = doc["blackout"] | false;
    }
  }
  showEngine.stopShow(blackout);
  sendOkJson();
}

static void handleShowSeek() {
  if (!server.hasArg("plain")) {
    sendErrorJson(400, "Missing request body");
    return;
  }
  SL_JSON_DOC(doc, 256);
  if (deserializeJson(doc, server.arg("plain"))) {
    sendErrorJson(400, "Invalid JSON");
    return;
  }
  const uint32_t timeMs = doc["timeMs"] | 0UL;
  const bool autoStart  = doc["start"] | false;
  showEngine.seekShow(timeMs, autoStart);
  sendOkJson();
}

static void handlePostConfig() {
  if (!server.hasArg("plain")) {
    sendErrorJson(400, "Missing request body");
    return;
  }

  SL_JSON_DOC(doc, 512);
  if (deserializeJson(doc, server.arg("plain"))) {
    sendErrorJson(400, "Invalid JSON");
    return;
  }

  const StageConfig& current = showEngine.getConfig();
  uint8_t slotToBoard[SLOT_COUNT] = {
    current.slotToBoard[SLOT_RIGHT],
    current.slotToBoard[SLOT_CENTER],
    current.slotToBoard[SLOT_LEFT]
  };
  IrFamily families[BOARD_COUNT] = {
    current.boardFamily[0],
    current.boardFamily[1],
    current.boardFamily[2]
  };
  bool autoOn = current.autoOnBeforeColor;
  uint16_t wakeDelayMs = current.wakeDelayMs;
  uint8_t dimSteps = current.dimSteps;
  uint16_t stepDelayMs = current.stepDelayMs;
  int8_t preDimBeforeOff = current.preDimBeforeOff ? 1 : 0;

  if (!doc["mapping"].isNull()) {
    JsonObject m = doc["mapping"].as<JsonObject>();
    if (!m["right"].isNull())  slotToBoard[SLOT_RIGHT]  = m["right"].as<uint8_t>();
    if (!m["center"].isNull()) slotToBoard[SLOT_CENTER] = m["center"].as<uint8_t>();
    if (!m["left"].isNull())   slotToBoard[SLOT_LEFT]   = m["left"].as<uint8_t>();
  }

  if (!doc["families"].isNull()) {
    JsonObject f = doc["families"].as<JsonObject>();
    if (!f["1"].isNull()) families[0] = irFamilyFromStr(f["1"].as<const char*>());
    if (!f["2"].isNull()) families[1] = irFamilyFromStr(f["2"].as<const char*>());
    if (!f["3"].isNull()) families[2] = irFamilyFromStr(f["3"].as<const char*>());
  }

  if (!doc["autoOnBeforeColor"].isNull()) {
    autoOn = doc["autoOnBeforeColor"].as<bool>();
  }
  if (!doc["wakeDelayMs"].isNull()) {
    wakeDelayMs = doc["wakeDelayMs"].as<uint16_t>();
  }
  if (!doc["dimSteps"].isNull()) {
    dimSteps = doc["dimSteps"].as<uint8_t>();
  }
  if (!doc["stepDelayMs"].isNull()) {
    stepDelayMs = doc["stepDelayMs"].as<uint16_t>();
  }
  if (!doc["preDimBeforeOff"].isNull()) {
    preDimBeforeOff = doc["preDimBeforeOff"].as<bool>() ? 1 : 0;
  }

  if (!showEngine.updateConfig(slotToBoard, families, autoOn, wakeDelayMs, dimSteps, stepDelayMs, preDimBeforeOff)) {
    sendErrorJson(400, "Invalid stage mapping (must assign boards 1, 2, 3 uniquely)");
    return;
  }

  sendOkJson();
}

static void handlePostIdentify() {
  if (!server.hasArg("plain")) {
    sendErrorJson(400, "Missing request body");
    return;
  }
  SL_JSON_DOC(doc, 256);
  if (deserializeJson(doc, server.arg("plain"))) {
    sendErrorJson(400, "Invalid JSON");
    return;
  }
  const uint8_t boardId = doc["boardId"] | 0;
  if (!showEngine.triggerIdentify(boardId)) {
    sendErrorJson(400, "Invalid boardId (expected 1..3)");
    return;
  }
  sendOkJson();
}

// ============================================================================
// Dual-Mode OTA Route Handlers (Cloud Pull + Local Offline Web OTA)
// ============================================================================
static void handleGetOtaStatus() {
  SL_JSON_DOC(doc, 5120);

  doc["masterVersion"] = MASTER_FW_VERSION;
  doc["showRunning"]   = otaManager.isShowRunning();

  JsonArray boards = SL_ADD_ARRAY(doc, "boards");
  for (uint8_t b = 1; b <= BOARD_COUNT; b++) {
    JsonObject obj = SL_ARRAY_ADD_OBJ(boards);
    obj["id"]        = b;
    obj["online"]    = udpSync.isBoardOnline(b);
    obj["version"]   = udpSync.getBoardVersion(b);
    obj["otaState"]  = udpSync.getBoardOtaState(b);
    obj["otaDetail"] = udpSync.getBoardOtaDetail(b);
  }

  const OtaConfig& otaCfg = otaManager.getConfig();
  JsonObject cfgObj = SL_ADD_OBJECT(doc, "config");
  cfgObj["staSsid"]     = otaCfg.staSsid;
  cfgObj["hasPass"]     = (otaCfg.staPass[0] != '\0'); // Never expose raw Wi-Fi password
  cfgObj["manifestUrl"] = otaCfg.manifestUrl;

  JsonObject staged = SL_ADD_OBJECT(doc, "stagedSlave");
  staged["available"] = otaManager.hasStagedSlaveBin();
  staged["size"]      = static_cast<unsigned long>(otaManager.getStagedSlaveSize());

  const OtaManifestInfo& mf = otaManager.getManifest();
  JsonObject mfObj = SL_ADD_OBJECT(doc, "manifest");
  mfObj["checked"]       = mf.checked;
  mfObj["version"]       = mf.version;
  mfObj["notes"]         = mf.notes;
  mfObj["masterVersion"] = mf.masterVersion;
  mfObj["masterUrl"]     = mf.masterUrl;
  mfObj["slaveVersion"]  = mf.slaveVersion;
  mfObj["slaveUrl"]      = mf.slaveUrl;

  bool masterUpd = mf.checked && (compareSemVer(mf.masterVersion, MASTER_FW_VERSION) > 0);
  bool slaveUpd  = false;
  if (mf.checked && mf.slaveVersion[0] != '\0') {
    for (uint8_t b = 2; b <= BOARD_COUNT; b++) {
      if (udpSync.isBoardOnline(b) && compareSemVer(mf.slaveVersion, udpSync.getBoardVersion(b)) > 0) {
        slaveUpd = true;
      }
    }
    if (!udpSync.isBoardOnline(2) && !udpSync.isBoardOnline(3)) {
      slaveUpd = (compareSemVer(mf.slaveVersion, SLAVE_FW_VERSION) > 0);
    }
  }
  mfObj["masterUpdateAvailable"] = masterUpd;
  mfObj["slaveUpdateAvailable"]  = slaveUpd;

  JsonArray relArr = SL_ADD_ARRAY(mfObj, "releases");
  for (uint8_t i = 0; i < mf.releaseCount; i++) {
    JsonObject ro = SL_ARRAY_ADD_OBJ(relArr);
    ro["version"]   = mf.releases[i].version;
    ro["notes"]     = mf.releases[i].notes;
    ro["masterUrl"] = mf.releases[i].masterUrl;
    ro["slaveUrl"]  = mf.releases[i].slaveUrl;
  }

  JsonObject job = SL_ADD_OBJECT(doc, "job");
  job["active"]   = otaManager.isBusy();
  job["mode"]     = otaManager.getModeStr();
  job["phase"]    = otaManager.getPhaseStr();
  job["progress"] = otaManager.getJobProgress();
  job["message"]  = otaManager.getJobMessage();
  job["error"]    = otaManager.getJobError();

  String out;
  serializeJson(doc, out);
  sendJson(200, out);
}

static void handlePostOtaConfig() {
  if (!server.hasArg("plain")) {
    sendErrorJson(400, "Missing request body");
    return;
  }
  SL_JSON_DOC(doc, 768);
  if (deserializeJson(doc, server.arg("plain"))) {
    sendErrorJson(400, "Invalid JSON");
    return;
  }

  const char* ssid = doc["staSsid"].isNull() ? nullptr : doc["staSsid"].as<const char*>();
  const char* url  = doc["manifestUrl"].isNull() ? nullptr : doc["manifestUrl"].as<const char*>();
  const bool clearPass  = doc["clearPass"] | false;
  const bool hasNewPass = !doc["staPass"].isNull();
  const char* pass      = hasNewPass ? (doc["staPass"].as<const char*>()) : nullptr;
  const bool updatePass = hasNewPass && pass != nullptr && (pass[0] != '\0');

  if (!otaManager.saveConfig(ssid, pass, updatePass, clearPass, url)) {
    sendErrorJson(500, "فشل حفظ إعدادات التحديث السحابي");
    return;
  }

  const OtaConfig& saved = otaManager.getConfig();
  SL_JSON_DOC(resp, 512);
  resp["ok"]          = true;
  resp["staSsid"]     = saved.staSsid;
  resp["hasPass"]     = (saved.staPass[0] != '\0');
  resp["manifestUrl"] = saved.manifestUrl;
  String out;
  serializeJson(resp, out);
  sendJson(200, out);
}

static void handleGetOtaScan() {
  if (otaManager.isShowRunning()) {
    sendErrorJson(409, "أوقف العرض التلقائي أولاً قبل البحث عن الشبكات");
    return;
  }
  SL_JSON_DOC(doc, 2048);
  doc["ok"] = true;
  JsonArray nets = SL_ADD_ARRAY(doc, "networks");
  char err[128] = { 0 };
  if (otaManager.scanNearbyWifi(nets, err, sizeof(err)) < 0) {
    sendErrorJson(409, err[0] ? err : "تعذر البحث عن الشبكات");
    return;
  }
  String out;
  serializeJson(doc, out);
  sendJson(200, out);
}

static void handlePostOtaCloudCheck() {
  if (otaManager.isShowRunning()) {
    sendErrorJson(409, "أوقف العرض التلقائي أولاً قبل التحديث");
    return;
  }
  char err[128] = { 0 };
  if (!otaManager.startCloudCheck(err, sizeof(err))) {
    sendErrorJson(409, err);
    return;
  }
  sendOkJson("\"started\":true");
}

static void handlePostOtaCloudUpdate() {
  if (otaManager.isShowRunning()) {
    sendErrorJson(409, "أوقف العرض التلقائي أولاً قبل التحديث");
    return;
  }
  if (!server.hasArg("plain")) {
    sendErrorJson(400, "Missing request body");
    return;
  }
  SL_JSON_DOC(doc, 384);
  if (deserializeJson(doc, server.arg("plain"))) {
    sendErrorJson(400, "Invalid JSON");
    return;
  }

  const char* targetStr = doc["target"] | "all";
  const uint8_t mask    = static_cast<uint8_t>((doc["slaveMask"] | 6) & 0x06);
  const char* version   = doc["version"] | "";

  OtaCloudTarget target = OTA_TARGET_NONE;
  if (strcmp(targetStr, "slaves") == 0)      target = OTA_TARGET_SLAVES;
  else if (strcmp(targetStr, "master") == 0) target = OTA_TARGET_MASTER;
  else if (strcmp(targetStr, "all") == 0)    target = OTA_TARGET_ALL;

  char err[128] = { 0 };
  if (!otaManager.startCloudUpdate(target, mask, version, err, sizeof(err))) {
    sendErrorJson(409, err);
    return;
  }
  sendOkJson("\"started\":true");
}

static void handlePostOtaTriggerSlaves() {
  if (otaManager.isShowRunning()) {
    sendErrorJson(409, "أوقف العرض التلقائي أولاً قبل التحديث");
    return;
  }
  uint8_t mask = 0x06;
  if (server.hasArg("plain") && server.arg("plain").length() > 0) {
    SL_JSON_DOC(doc, 256);
    if (!deserializeJson(doc, server.arg("plain"))) {
      mask = static_cast<uint8_t>((doc["mask"] | 6) & 0x06);
    }
  }
  char err[128] = { 0 };
  if (!otaManager.triggerStagedSlaves(mask, err, sizeof(err))) {
    sendErrorJson(409, err);
    return;
  }
  sendOkJson();
}

// Local Offline Web OTA: Master .bin Upload
static void handleLocalMasterUploadChunk() {
  HTTPUpload& upload = server.upload();
  if (upload.status == UPLOAD_FILE_START) {
    otaManager.beginLocalUpload(true, 0, false);
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    otaManager.writeLocalUploadChunk(upload.buf, upload.currentSize);
  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    otaManager.abortLocalUpload();
  }
}

static void handleLocalMasterUploadDone() {
  if (otaManager.isShowRunning()) {
    otaManager.abortLocalUpload();
    sendErrorJson(409, "أوقف العرض التلقائي أولاً قبل التحديث");
    return;
  }
  char err[128] = { 0 };
  if (!otaManager.finishLocalUpload(err, sizeof(err))) {
    sendErrorJson(400, err);
    return;
  }
  sendOkJson("\"rebooting\":true");
}

// Local Offline Web OTA: Slave .bin Upload -> LittleFS /ota/slave.bin
static void handleLocalSlaveUploadChunk() {
  HTTPUpload& upload = server.upload();
  if (upload.status == UPLOAD_FILE_START) {
    uint8_t mask = 0x06;
    if (server.hasArg("mask")) {
      int m = server.arg("mask").toInt();
      if (m > 0 && (m & 0x06)) mask = static_cast<uint8_t>(m & 0x06);
    }
    const bool autoTrig = !server.hasArg("autoTrigger") || (server.arg("autoTrigger") != "0");
    otaManager.beginLocalUpload(false, mask, autoTrig);
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    otaManager.writeLocalUploadChunk(upload.buf, upload.currentSize);
  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    otaManager.abortLocalUpload();
  }
}

static void handleLocalSlaveUploadDone() {
  if (otaManager.isShowRunning()) {
    otaManager.abortLocalUpload();
    sendErrorJson(409, "أوقف العرض التلقائي أولاً قبل التحديث");
    return;
  }
  char err[128] = { 0 };
  if (!otaManager.finishLocalUpload(err, sizeof(err))) {
    sendErrorJson(400, err);
    return;
  }
  char extra[64];
  snprintf(extra, sizeof(extra), "\"size\":%lu",
           static_cast<unsigned long>(otaManager.getStagedSlaveSize()));
  sendOkJson(extra);
}

// Local HTTP endpoint pulled by NodeMCU Slaves over StageLight AP
static void handleServeSlaveBin() {
  if (!otaManager.hasStagedSlaveBin()) {
    sendErrorJson(404, "No staged slave.bin available");
    return;
  }
  File f = LittleFS.open(OTA_SLAVE_BIN_PATH, "r");
  if (!f) {
    sendErrorJson(500, "Failed to open staged slave.bin");
    return;
  }
  server.sendHeader("Cache-Control", "no-store");
  server.streamFile(f, "application/octet-stream");
  f.close();
}

// ============================================================================
// Setup & Loop
// ============================================================================
void setup() {
  Serial.begin(115200);
  delay(100);
  Serial.printf("\n[StageLight] Booting ESP32 Master (#1) | FW %s...\n", MASTER_FW_VERSION);

  irController.begin();

  // Normal stage mode: pure WIFI_AP on Channel 1 with sleep disabled
  WiFi.mode(WIFI_AP);
  WiFi.setSleep(false);

  const IPAddress localIp(192, 168, 4, 1);
  const IPAddress gateway(192, 168, 4, 1);
  const IPAddress subnet(255, 255, 255, 0);
  WiFi.softAPConfig(localIp, gateway, subnet);
  WiFi.softAP(STAGELIGHT_AP_SSID, STAGELIGHT_AP_PASS, STAGELIGHT_AP_CHANNEL, 0, 8);

  Serial.print("[StageLight] SoftAP ready: ");
  Serial.print(STAGELIGHT_AP_SSID);
  Serial.print(" @ ");
  Serial.println(WiFi.softAPIP());

  udpSync.begin(STAGELIGHT_UDP_PORT);
  showEngine.begin();
  otaManager.begin(otaPumpCallback);

  // Stage & Timeline routes
  server.on("/",                HTTP_GET,     handleRoot);
  server.on("/api/state",       HTTP_GET,     handleGetState);
  server.on("/api/cmd",         HTTP_POST,    handlePostCmd);
  server.on("/api/cues",        HTTP_GET,     handleGetCues);
  server.on("/api/cues",        HTTP_POST,    handlePostCues);
  server.on("/api/show/start",  HTTP_POST,    handleShowStart);
  server.on("/api/show/pause",  HTTP_POST,    handleShowPause);
  server.on("/api/show/resume", HTTP_POST,    handleShowResume);
  server.on("/api/show/stop",   HTTP_POST,    handleShowStop);
  server.on("/api/show/seek",   HTTP_POST,    handleShowSeek);
  server.on("/api/config",      HTTP_POST,    handlePostConfig);
  server.on("/api/identify",    HTTP_POST,    handlePostIdentify);

  // Dual-Mode OTA routes
  server.on("/api/ota/status",         HTTP_GET,  handleGetOtaStatus);
  server.on("/api/ota/scan",           HTTP_GET,  handleGetOtaScan);
  server.on("/api/ota/config",         HTTP_POST, handlePostOtaConfig);
  server.on("/api/ota/cloud/check",    HTTP_POST, handlePostOtaCloudCheck);
  server.on("/api/ota/cloud/update",   HTTP_POST, handlePostOtaCloudUpdate);
  server.on("/api/ota/slaves/trigger", HTTP_POST, handlePostOtaTriggerSlaves);
  server.on("/api/ota/local/master",   HTTP_POST, handleLocalMasterUploadDone, handleLocalMasterUploadChunk);
  server.on("/api/ota/local/slave",    HTTP_POST, handleLocalSlaveUploadDone,  handleLocalSlaveUploadChunk);
  server.on("/ota/slave.bin",          HTTP_GET,  handleServeSlaveBin);

  server.onNotFound([]() {
    if (server.method() == HTTP_OPTIONS) {
      handleCorsPreflight();
      return;
    }
    sendErrorJson(404, "Not found");
  });

  server.enableDelay(false);
  server.begin();
  Serial.println("[StageLight] HTTP server listening on port 80.");
}

void loop() {
  server.handleClient();
  udpSync.update();
  showEngine.update();
  irController.update();
  otaManager.update();
}
