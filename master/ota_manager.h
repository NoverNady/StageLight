#ifndef STAGELIGHT_OTA_MANAGER_H
#define STAGELIGHT_OTA_MANAGER_H

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <LittleFS.h>
#include <Update.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <string.h>

#include "protocol.h"
#include "udp_sync.h"
#include "show_engine.h"

#define OTA_DEFAULT_MANIFEST_URL "https://raw.githubusercontent.com/NoverNady/StageLight/main/ota/manifest.json"
#define OTA_SLAVE_BIN_PATH       "/ota/slave.bin"
#define OTA_SLAVE_TMP_PATH       "/ota/slave.tmp"
#define OTA_LOCAL_SLAVE_URL      "http://192.168.4.1/ota/slave.bin"
#define OTA_STA_TIMEOUT_MS       20000UL
#define OTA_MIN_FIRMWARE_BYTES   1024UL
#define OTA_MAX_SLAVE_BYTES      1048576UL // 1 MB max for ESP8266 binary
#define OTA_MAX_RELEASES         10

typedef void (*OtaPumpCallback)();

enum OtaCloudTarget : uint8_t {
  OTA_TARGET_NONE   = 0,
  OTA_TARGET_SLAVES = 1,
  OTA_TARGET_MASTER = 2,
  OTA_TARGET_ALL    = 3
};

enum OtaJobPhase : uint8_t {
  JOB_IDLE = 0,
  JOB_CLOUD_CHECK,
  JOB_CLOUD_DOWNLOAD_SLAVE,
  JOB_WAIT_SLAVES_RECONNECT,
  JOB_WAIT_SLAVES_FLASH,
  JOB_CLOUD_UPDATE_MASTER,
  JOB_DONE,
  JOB_ERROR
};

struct OtaConfig {
  char staSsid[65];
  char staPass[65];
  char manifestUrl[256];
};

struct OtaReleaseItem {
  char version[FW_VERSION_MAX_LEN];
  char notes[96];
  char masterUrl[160];
  char slaveUrl[160];
};

struct OtaManifestInfo {
  bool checked;
  char version[FW_VERSION_MAX_LEN];
  char notes[160];
  char masterVersion[FW_VERSION_MAX_LEN];
  char masterUrl[256];
  char slaveVersion[FW_VERSION_MAX_LEN];
  char slaveUrl[256];
  uint8_t releaseCount;
  OtaReleaseItem releases[OTA_MAX_RELEASES];
};

// Dual-Mode OTA Manager:
//   Method A: Cloud Pull OTA (temporary WIFI_AP_STA -> HTTPS/HTTP manifest & bins
//             with 302 redirect support -> restore pure WIFI_AP Ch 1 -> UDP OTA).
//   Method B: Local Offline Web OTA (browser multipart upload directly to ESP32
//             Update partition or LittleFS /ota/slave.bin -> local HTTP pull).
class OtaManager {
public:
  OtaManager(UdpSyncManager& udp, ShowEngine& show)
    : _udp(udp),
      _show(show),
      _pump(nullptr),
      _fsReady(false),
      _phase(JOB_IDLE),
      _cloudTarget(OTA_TARGET_NONE),
      _targetSlaveMask(0x06),
      _jobProgress(0),
      _phaseStartedMs(0),
      _apRestoredAtMs(0),
      _rebootScheduled(false),
      _rebootAtMs(0),
      _localUploadActive(false),
      _localUploadIsMaster(false),
      _localUploadOk(false),
      _localUploadBytes(0),
      _localSlaveAutoTrigger(false),
      _localSlaveMask(0x06) {
    memset(&_cfg, 0, sizeof(_cfg));
    strncpy(_cfg.manifestUrl, OTA_DEFAULT_MANIFEST_URL, sizeof(_cfg.manifestUrl) - 1);
    memset(&_manifest, 0, sizeof(_manifest));
    _selectedVersion[0] = '\0';
    _activeMasterUrl[0] = '\0';
    _activeSlaveUrl[0]  = '\0';
    _jobMessage[0] = '\0';
    _jobError[0] = '\0';
    _localUploadError[0] = '\0';
  }

  void begin(OtaPumpCallback pumpCb) {
    _pump = pumpCb;
    _fsReady = LittleFS.begin(true);
    if (_fsReady && !LittleFS.exists("/ota")) {
      LittleFS.mkdir("/ota");
    }
    loadConfig();
    Serial.printf("[OTA] Initialized | FW %s | LittleFS=%s | StagedSlave=%u B\n",
                  MASTER_FW_VERSION,
                  _fsReady ? "OK" : "FAIL",
                  static_cast<unsigned int>(getStagedSlaveSize()));
  }

  // Call every loop() iteration (drives async cloud jobs & delayed reboots).
  void update() {
    if (_rebootScheduled && static_cast<long>(millis() - _rebootAtMs) >= 0) {
      _rebootScheduled = false;
      Serial.println("[OTA] Rebooting ESP32 Master into new firmware...");
      delay(50);
      ESP.restart();
      return;
    }

    switch (_phase) {
      case JOB_CLOUD_CHECK:
        runCloudCheckBlocking();
        break;
      case JOB_CLOUD_DOWNLOAD_SLAVE:
        runCloudDownloadSlaveBlocking();
        break;
      case JOB_WAIT_SLAVES_RECONNECT:
        stepWaitSlavesReconnect();
        break;
      case JOB_WAIT_SLAVES_FLASH:
        stepWaitSlavesFlash();
        break;
      case JOB_CLOUD_UPDATE_MASTER:
        runCloudUpdateMasterBlocking();
        break;
      default:
        break;
    }
  }

  // --------------------------------------------------------------------------
  // Safety Checks & State Getters
  // --------------------------------------------------------------------------
  bool isShowRunning() const {
    return _show.getPlaybackState() == PLAYBACK_RUNNING;
  }

  bool isBusy() const {
    return _localUploadActive ||
           _rebootScheduled ||
           (_phase != JOB_IDLE && _phase != JOB_DONE && _phase != JOB_ERROR);
  }

  bool isFsReady() const { return _fsReady; }

  bool hasStagedSlaveBin() const {
    return getStagedSlaveSize() >= OTA_MIN_FIRMWARE_BYTES;
  }

  size_t getStagedSlaveSize() const {
    if (!_fsReady || !LittleFS.exists(OTA_SLAVE_BIN_PATH)) return 0;
    File f = LittleFS.open(OTA_SLAVE_BIN_PATH, "r");
    if (!f) return 0;
    const size_t sz = f.size();
    int magic = (sz > 0) ? f.read() : -1;
    f.close();
    if (magic != ESP_IMAGE_MAGIC_BYTE || sz < OTA_MIN_FIRMWARE_BYTES) return 0;
    return sz;
  }

  const OtaConfig& getConfig() const { return _cfg; }
  const OtaManifestInfo& getManifest() const { return _manifest; }
  OtaJobPhase getPhase() const { return _phase; }
  uint8_t getJobProgress() const { return _jobProgress; }
  const char* getJobMessage() const { return _jobMessage; }
  const char* getJobError() const { return _jobError; }

  const char* getPhaseStr() const {
    switch (_phase) {
      case JOB_CLOUD_CHECK:           return "CHECKING";
      case JOB_CLOUD_DOWNLOAD_SLAVE:  return "DOWNLOADING_SLAVE";
      case JOB_WAIT_SLAVES_RECONNECT: return "WAITING_SLAVES";
      case JOB_WAIT_SLAVES_FLASH:     return "UPDATING_SLAVES";
      case JOB_CLOUD_UPDATE_MASTER:   return "UPDATING_MASTER";
      case JOB_DONE:                  return "DONE";
      case JOB_ERROR:                 return "ERROR";
      default:                        return "IDLE";
    }
  }

  const char* getModeStr() const {
    if (_localUploadActive) return "LOCAL";
    switch (_cloudTarget) {
      case OTA_TARGET_SLAVES: return "CLOUD_SLAVES";
      case OTA_TARGET_MASTER: return "CLOUD_MASTER";
      case OTA_TARGET_ALL:    return "CLOUD_ALL";
      default:                return (_phase == JOB_CLOUD_CHECK) ? "CLOUD_CHECK" : "IDLE";
    }
  }

  // --------------------------------------------------------------------------
  // Config Persistence (Preferences NVS)
  // --------------------------------------------------------------------------
  static void copyTrimmed(char* dst, size_t dstSize, const char* src) {
    if (!dst || dstSize == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') src++;
    size_t len = strlen(src);
    while (len > 0 && (src[len - 1] == ' ' || src[len - 1] == '\t' || src[len - 1] == '\r' || src[len - 1] == '\n')) {
      len--;
    }
    if (len >= dstSize) len = dstSize - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
  }

  static bool isLegacyPlaceholderUrl(const char* url) {
    return (!url || url[0] == '\0' || strstr(url, "<user>") != nullptr || strstr(url, "<repo>") != nullptr);
  }

  bool saveConfig(const char* ssid, const char* pass, bool updatePass, bool clearPass, const char* manifestUrl) {
    if (ssid != nullptr) {
      copyTrimmed(_cfg.staSsid, sizeof(_cfg.staSsid), ssid);
    }
    if (clearPass) {
      _cfg.staPass[0] = '\0';
    } else if (updatePass && pass != nullptr) {
      strncpy(_cfg.staPass, pass, sizeof(_cfg.staPass) - 1);
      _cfg.staPass[sizeof(_cfg.staPass) - 1] = '\0';
    }
    if (manifestUrl != nullptr) {
      char trimmedUrl[256];
      copyTrimmed(trimmedUrl, sizeof(trimmedUrl), manifestUrl);
      if (trimmedUrl[0] == '\0' || isLegacyPlaceholderUrl(trimmedUrl)) {
        strncpy(_cfg.manifestUrl, OTA_DEFAULT_MANIFEST_URL, sizeof(_cfg.manifestUrl) - 1);
        _cfg.manifestUrl[sizeof(_cfg.manifestUrl) - 1] = '\0';
      } else {
        strncpy(_cfg.manifestUrl, trimmedUrl, sizeof(_cfg.manifestUrl) - 1);
        _cfg.manifestUrl[sizeof(_cfg.manifestUrl) - 1] = '\0';
      }
    }

    Preferences prefs;
    if (!prefs.begin("stagelight_ota", false)) {
      Serial.println("[OTA] ERROR: Preferences.begin('stagelight_ota', false) failed!");
      return false;
    }
    prefs.putString("ssid", _cfg.staSsid);
    prefs.putString("pass", _cfg.staPass);
    prefs.putString("murl", _cfg.manifestUrl);
    prefs.end();

    Serial.printf("[OTA] Saved config: SSID='%s' hasPass=%d url='%s'\n",
                  _cfg.staSsid,
                  (_cfg.staPass[0] != '\0') ? 1 : 0,
                  _cfg.manifestUrl);
    return true;
  }

  // Scans nearby 2.4GHz Wi-Fi networks temporarily and restores pure WIFI_AP on Ch 1.
  int scanNearbyWifi(JsonArray& outArray, char* errOut, size_t errOutSize) {
    if (!validateCanStart(errOut, errOutSize)) return -1;

    WiFi.persistent(false);
    WiFi.mode(WIFI_AP_STA);
    WiFi.setSleep(false);
    WiFi.disconnect(false, false);
    delay(80);

    int count = WiFi.scanNetworks(false, false);
    if (count > 0) {
      // Limit to top 15 unique SSIDs (strongest RSSI first)
      int added = 0;
      for (int i = 0; i < count && added < 15; i++) {
        String ssid = WiFi.SSID(i);
        if (ssid.length() == 0) continue;

        bool dup = false;
        for (int j = 0; j < i; j++) {
          if (WiFi.SSID(j) == ssid) { dup = true; break; }
        }
        if (dup) continue;

#if ARDUINOJSON_VERSION_MAJOR >= 7
        JsonObject item = outArray.add<JsonObject>();
#else
        JsonObject item = outArray.createNestedObject();
#endif
        item["ssid"] = ssid;
        item["rssi"] = WiFi.RSSI(i);
        item["open"] = (WiFi.encryptionType(i) == WIFI_AUTH_OPEN);
        added++;
      }
    }

    WiFi.scanDelete();
    restorePureAp();
    return (count < 0) ? 0 : count;
  }

  // --------------------------------------------------------------------------
  // Method A: Cloud Pull OTA Job Starters
  // --------------------------------------------------------------------------
  bool startCloudCheck(char* errOut, size_t errOutSize) {
    if (!validateCanStart(errOut, errOutSize)) return false;
    if (_cfg.staSsid[0] == '\0') {
      snprintf(errOut, errOutSize, "أدخل اسم شبكة الواي فاي للإنترنت أولاً");
      return false;
    }
    if (strncmp(_cfg.manifestUrl, "http://", 7) != 0 && strncmp(_cfg.manifestUrl, "https://", 8) != 0) {
      snprintf(errOut, errOutSize, "رابط manifest.json غير صالح");
      return false;
    }

    _cloudTarget = OTA_TARGET_NONE;
    _jobError[0] = '\0';
    _jobProgress = 10;
    setMessage("جارٍ الاتصال بالإنترنت لفحص التحديثات...");
    _phase = JOB_CLOUD_CHECK;
    _phaseStartedMs = millis();
    return true;
  }

  bool startCloudUpdate(OtaCloudTarget target, uint8_t slaveMask, const char* version, char* errOut, size_t errOutSize) {
    if (!validateCanStart(errOut, errOutSize)) return false;
    if (_cfg.staSsid[0] == '\0') {
      snprintf(errOut, errOutSize, "أدخل اسم شبكة الواي فاي للإنترنت أولاً");
      return false;
    }
    if (target == OTA_TARGET_NONE) {
      snprintf(errOut, errOutSize, "هدف التحديث غير صالح");
      return false;
    }
    if ((target == OTA_TARGET_SLAVES || target == OTA_TARGET_ALL) && !_fsReady) {
      snprintf(errOut, errOutSize, "ذاكرة LittleFS غير مهيأة على الماستر");
      return false;
    }

    // Resolve URLs for requested release version (supports both upgrade and rollback)
    _selectedVersion[0] = '\0';
    _activeMasterUrl[0] = '\0';
    _activeSlaveUrl[0]  = '\0';
    if (version && version[0] != '\0') {
      for (uint8_t i = 0; i < _manifest.releaseCount; i++) {
        if (strcmp(_manifest.releases[i].version, version) == 0) {
          strncpy(_selectedVersion, _manifest.releases[i].version, sizeof(_selectedVersion) - 1);
          strncpy(_activeMasterUrl, _manifest.releases[i].masterUrl, sizeof(_activeMasterUrl) - 1);
          strncpy(_activeSlaveUrl,  _manifest.releases[i].slaveUrl,  sizeof(_activeSlaveUrl) - 1);
          break;
        }
      }
      if (_selectedVersion[0] == '\0' && _manifest.checked &&
          strcmp(_manifest.version, version) != 0) {
        snprintf(errOut, errOutSize, "الإصدار المطلوب غير موجود في قائمة الإصدارات");
        return false;
      }
    }
    if (_activeMasterUrl[0] == '\0' && _manifest.checked) {
      strncpy(_selectedVersion, _manifest.version, sizeof(_selectedVersion) - 1);
      strncpy(_activeMasterUrl, _manifest.masterUrl, sizeof(_activeMasterUrl) - 1);
      strncpy(_activeSlaveUrl,  _manifest.slaveUrl,  sizeof(_activeSlaveUrl) - 1);
    }

    _cloudTarget = target;
    _targetSlaveMask = (slaveMask & 0x06) ? (slaveMask & 0x06) : 0x06;
    _jobError[0] = '\0';
    _jobProgress = 5;

    if (target == OTA_TARGET_MASTER) {
      setMessage("جارٍ بدء تثبيت الماستر من السحابة...");
      _phase = JOB_CLOUD_UPDATE_MASTER;
    } else {
      setMessage("جارٍ الاتصال بالسحابة لتحميل إصدار السليفات...");
      _phase = JOB_CLOUD_DOWNLOAD_SLAVE;
    }
    _phaseStartedMs = millis();
    return true;
  }

  // Trigger Slaves to pull an already-staged /ota/slave.bin over local Wi-Fi AP
  bool triggerStagedSlaves(uint8_t slaveMask, char* errOut, size_t errOutSize) {
    if (isShowRunning()) {
      snprintf(errOut, errOutSize, "أوقف العرض التلقائي أولاً قبل التحديث");
      return false;
    }
    if (isBusy()) {
      snprintf(errOut, errOutSize, "عملية تحديث أخرى قيد التنفيذ حالياً");
      return false;
    }
    if (!hasStagedSlaveBin()) {
      snprintf(errOut, errOutSize, "لا يوجد ملف slave.bin محفوظ على الماستر");
      return false;
    }

    slaveMask = (slaveMask & 0x06) ? (slaveMask & 0x06) : 0x06;
    _udp.sendOtaCommand(slaveMask, OTA_LOCAL_SLAVE_URL);
    _jobError[0] = '\0';
    _jobProgress = 100;
    setMessage("تم إرسال أمر التحديث المحلي للسليفات عبر Wi-Fi");
    _phase = JOB_DONE;
    return true;
  }

  // --------------------------------------------------------------------------
  // Method B: Local Offline Web OTA Multipart Upload Streaming
  // --------------------------------------------------------------------------
  void beginLocalUpload(bool isMaster, uint8_t slaveMask, bool autoTrigger) {
    _localUploadActive = true;
    _localUploadIsMaster = isMaster;
    _localUploadOk = false;
    _localUploadBytes = 0;
    _localUploadError[0] = '\0';
    _localSlaveMask = (slaveMask & 0x06) ? (slaveMask & 0x06) : 0x06;
    _localSlaveAutoTrigger = autoTrigger;

    if (isShowRunning()) {
      setLocalUploadError("أوقف العرض التلقائي أولاً قبل التحديث");
      return;
    }
    if (_phase != JOB_IDLE && _phase != JOB_DONE && _phase != JOB_ERROR) {
      setLocalUploadError("عملية تحديث سحابية قيد التنفيذ حالياً");
      return;
    }

    if (!isMaster) {
      if (!_fsReady) {
        setLocalUploadError("ذاكرة LittleFS غير متاحة");
        return;
      }
      if (!LittleFS.exists("/ota")) LittleFS.mkdir("/ota");
      if (LittleFS.exists(OTA_SLAVE_TMP_PATH)) LittleFS.remove(OTA_SLAVE_TMP_PATH);
      _uploadFile = LittleFS.open(OTA_SLAVE_TMP_PATH, "w");
      if (!_uploadFile) {
        setLocalUploadError("فشل فتح ملف التخزين المؤقت في LittleFS");
        return;
      }
    } else {
      _udp.setBoardOtaStatus(BOARD_ID_MASTER, "FLASHING", "جارٍ استقبال الملف المحلي...");
    }

    _localUploadOk = true;
  }

  void writeLocalUploadChunk(const uint8_t* data, size_t len) {
    if (!_localUploadActive || !_localUploadOk || len == 0) return;

    // Validate ESP firmware magic byte (0xE9) on very first byte
    if (_localUploadBytes == 0) {
      if (data[0] != ESP_IMAGE_MAGIC_BYTE) {
        setLocalUploadError("ملف غير صالح: يجب أن يبدأ ملف Firmware بالبايت السحري 0xE9");
        cleanupFailedLocalUpload();
        return;
      }
      if (_localUploadIsMaster) {
        if (!Update.begin(UPDATE_SIZE_UNKNOWN)) {
          setLocalUploadError("فشل تهيئة ذاكرة التحديث (Update.begin)");
          cleanupFailedLocalUpload();
          return;
        }
      }
    }

    if (_localUploadIsMaster) {
      if (Update.write(const_cast<uint8_t*>(data), len) != len) {
        setLocalUploadError("فشل الكتابة في ذاكرة الفلاش أثناء تحديث الماستر");
        cleanupFailedLocalUpload();
        return;
      }
    } else {
      if (_localUploadBytes + len > OTA_MAX_SLAVE_BYTES) {
        setLocalUploadError("حجم ملف slave.bin يتجاوز الحد المسموح (1MB)");
        cleanupFailedLocalUpload();
        return;
      }
      if (!_uploadFile || _uploadFile.write(data, len) != len) {
        setLocalUploadError("فشل حفظ slave.bin في ذاكرة LittleFS");
        cleanupFailedLocalUpload();
        return;
      }
    }

    _localUploadBytes += len;
  }

  bool finishLocalUpload(char* errOut, size_t errOutSize) {
    const bool wasMaster = _localUploadIsMaster;
    const bool ok = _localUploadOk;
    const size_t total = _localUploadBytes;

    if (ok && total < OTA_MIN_FIRMWARE_BYTES) {
      setLocalUploadError("الملف فارغ أو أصغر من الحد الأدنى الصالح");
      cleanupFailedLocalUpload();
    }

    if (!_localUploadOk) {
      snprintf(errOut, errOutSize, "%s", _localUploadError[0] ? _localUploadError : "فشل رفع الملف");
      _localUploadActive = false;
      if (wasMaster) {
        _udp.setBoardOtaStatus(BOARD_ID_MASTER, "ERROR", errOut);
      }
      return false;
    }

    if (wasMaster) {
      if (!Update.end(true) || !Update.isFinished()) {
        snprintf(errOut, errOutSize, "فشل التحقق النهائي من ملف الماستر");
        _udp.setBoardOtaStatus(BOARD_ID_MASTER, "ERROR", errOut);
        _localUploadActive = false;
        return false;
      }
      _udp.setBoardOtaStatus(BOARD_ID_MASTER, "REBOOTING", "تم التثبيت — جارٍ إعادة التشغيل");
      _localUploadActive = false;
      _rebootScheduled = true;
      _rebootAtMs = millis() + 700UL;
      return true;
    }

    // Slave binary finished writing to /ota/slave.tmp -> atomically swap to /ota/slave.bin
    if (_uploadFile) _uploadFile.close();
    if (LittleFS.exists(OTA_SLAVE_BIN_PATH)) LittleFS.remove(OTA_SLAVE_BIN_PATH);
    if (!LittleFS.rename(OTA_SLAVE_TMP_PATH, OTA_SLAVE_BIN_PATH)) {
      LittleFS.remove(OTA_SLAVE_TMP_PATH);
      snprintf(errOut, errOutSize, "فشل حفظ الملف النهائي /ota/slave.bin");
      _localUploadActive = false;
      return false;
    }

    _localUploadActive = false;
    if (_localSlaveAutoTrigger) {
      _udp.sendOtaCommand(_localSlaveMask, OTA_LOCAL_SLAVE_URL);
    }
    return true;
  }

  void abortLocalUpload() {
    if (!_localUploadActive) return;
    setLocalUploadError("تم إلغاء الرفع قبل الاكتمال");
    cleanupFailedLocalUpload();
    _localUploadActive = false;
  }

  const char* getLocalUploadError() const { return _localUploadError; }
  size_t getLocalUploadBytes() const { return _localUploadBytes; }

private:
  void pumpNetwork() {
    if (_pump) _pump();
    yield();
  }

  void setMessage(const char* msg) {
    strncpy(_jobMessage, msg ? msg : "", sizeof(_jobMessage) - 1);
    _jobMessage[sizeof(_jobMessage) - 1] = '\0';
  }

  void failJob(const char* err) {
    strncpy(_jobError, err ? err : "حدث خطأ غير متوقع", sizeof(_jobError) - 1);
    _jobError[sizeof(_jobError) - 1] = '\0';
    setMessage(_jobError);
    _phase = JOB_ERROR;
    Serial.printf("[OTA] ERROR: %s\n", _jobError);
  }

  void setLocalUploadError(const char* err) {
    _localUploadOk = false;
    strncpy(_localUploadError, err ? err : "خطأ في الرفع", sizeof(_localUploadError) - 1);
    _localUploadError[sizeof(_localUploadError) - 1] = '\0';
  }

  void cleanupFailedLocalUpload() {
    if (_localUploadIsMaster) {
      Update.abort();
    } else {
      if (_uploadFile) _uploadFile.close();
      if (_fsReady && LittleFS.exists(OTA_SLAVE_TMP_PATH)) {
        LittleFS.remove(OTA_SLAVE_TMP_PATH);
      }
    }
  }

  bool validateCanStart(char* errOut, size_t errOutSize) const {
    if (isShowRunning()) {
      snprintf(errOut, errOutSize, "أوقف العرض التلقائي أولاً قبل التحديث");
      return false;
    }
    if (isBusy()) {
      snprintf(errOut, errOutSize, "عملية تحديث أخرى قيد التنفيذ حالياً");
      return false;
    }
    return true;
  }

  void loadConfig() {
    Preferences prefs;
    if (!prefs.begin("stagelight_ota", true)) return;
    String s = prefs.getString("ssid", "");
    String p = prefs.getString("pass", "");
    String u = prefs.getString("murl", OTA_DEFAULT_MANIFEST_URL);
    prefs.end();

    copyTrimmed(_cfg.staSsid, sizeof(_cfg.staSsid), s.c_str());
    strncpy(_cfg.staPass, p.c_str(), sizeof(_cfg.staPass) - 1);
    _cfg.staPass[sizeof(_cfg.staPass) - 1] = '\0';

    if (u.length() > 0 && !isLegacyPlaceholderUrl(u.c_str())) {
      copyTrimmed(_cfg.manifestUrl, sizeof(_cfg.manifestUrl), u.c_str());
    } else {
      strncpy(_cfg.manifestUrl, OTA_DEFAULT_MANIFEST_URL, sizeof(_cfg.manifestUrl) - 1);
      _cfg.manifestUrl[sizeof(_cfg.manifestUrl) - 1] = '\0';
    }
  }

  // --------------------------------------------------------------------------
  // Temporary AP+STA Wi-Fi Switch & Pure AP Channel-1 Restoration (CRITICAL)
  // --------------------------------------------------------------------------
  bool connectTemporarySta() {
    setMessage("جارٍ الاتصال بشبكة التحديث (حتى 20 ثانية)...");
    _jobProgress = 12;

    Serial.printf("[OTA] Connecting temporary STA -> SSID='%s' (hasPass=%d)\n",
                  _cfg.staSsid, (_cfg.staPass[0] != '\0') ? 1 : 0);

    WiFi.persistent(false);
    WiFi.mode(WIFI_AP_STA);
    WiFi.setSleep(false);
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(false, false);
    delay(120);

    if (_cfg.staPass[0] == '\0') {
      WiFi.begin(_cfg.staSsid);
    } else {
      WiFi.begin(_cfg.staSsid, _cfg.staPass);
    }

    const unsigned long startMs = millis();
    wl_status_t lastStatus = WL_IDLE_STATUS;
    while (WiFi.status() != WL_CONNECTED && (millis() - startMs) < OTA_STA_TIMEOUT_MS) {
      lastStatus = WiFi.status();
      if (lastStatus == WL_NO_SSID_AVAIL && (millis() - startMs) > 6000UL) {
        break;
      }
      if (lastStatus == WL_CONNECT_FAILED && (millis() - startMs) > 6000UL) {
        break;
      }
      pumpNetwork();
      delay(50);
    }

    lastStatus = WiFi.status();
    if (lastStatus != WL_CONNECTED) {
      Serial.printf("[OTA] STA connect failed! WiFi.status()=%d\n", static_cast<int>(lastStatus));
      restorePureAp();
      if (lastStatus == WL_NO_SSID_AVAIL) {
        failJob("الشبكة غير موجودة — تأكد من الاسم وأنها 2.4GHz وليست 5GHz");
      } else if (lastStatus == WL_CONNECT_FAILED) {
        failJob("كلمة مرور الواي فاي غير صحيحة أو رفض الراوتر الاتصال");
      } else {
        failJob("تعذر الاتصال بشبكة الواي فاي (تأكد من 2.4GHz والاسم وكلمة المرور)");
      }
      return false;
    }

    Serial.printf("[OTA] Temporary STA connected, IP=%s, RSSI=%d\n",
                  WiFi.localIP().toString().c_str(),
                  static_cast<int>(WiFi.RSSI()));
    return true;
  }

  void restorePureAp() {
    WiFi.disconnect(true, false);
    delay(40);
    WiFi.mode(WIFI_AP);
    WiFi.setSleep(false);
    const IPAddress localIp(192, 168, 4, 1);
    const IPAddress gateway(192, 168, 4, 1);
    const IPAddress subnet(255, 255, 255, 0);
    WiFi.softAPConfig(localIp, gateway, subnet);
    WiFi.softAP(STAGELIGHT_AP_SSID, STAGELIGHT_AP_PASS, STAGELIGHT_AP_CHANNEL, 0, 8);
    _apRestoredAtMs = millis();
    Serial.println("[OTA] Restored pure WIFI_AP on Channel 1.");
  }

  // Helper to configure HTTPClient for either HTTP or HTTPS with GitHub 302 redirect support
  bool beginHttpWithRedirects(HTTPClient& http, WiFiClient& plainClient, WiFiClientSecure& tlsClient, const char* url) {
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http.setRedirectLimit(6);
    http.setTimeout(20000);
    http.setReuse(false);

    if (strncmp(url, "https://", 8) == 0) {
      tlsClient.setInsecure();
      return http.begin(tlsClient, url);
    }
    return http.begin(plainClient, url);
  }

  bool fetchManifestWithActiveSta() {
    setMessage("جارٍ قراءة ملف manifest.json من السحابة...");
    _jobProgress = 25;
    pumpNetwork();

    WiFiClient plainClient;
    WiFiClientSecure tlsClient;
    HTTPClient http;
    if (!beginHttpWithRedirects(http, plainClient, tlsClient, _cfg.manifestUrl)) {
      failJob("فشل فتح اتصال HTTP(S) لرابط manifest.json");
      return false;
    }

    const int code = http.GET();
    if (code != HTTP_CODE_OK) {
      char err[96];
      snprintf(err, sizeof(err), "فشل تحميل manifest.json (HTTP %d)", code);
      http.end();
      failJob(err);
      return false;
    }

    String payload = http.getString();
    http.end();

#if ARDUINOJSON_VERSION_MAJOR >= 7
    JsonDocument doc;
#else
    DynamicJsonDocument doc(4096);
#endif
    if (deserializeJson(doc, payload)) {
      failJob("ملف manifest.json غير صالح (خطأ JSON)");
      return false;
    }

    const char* topVer = doc["version"] | "";
    const char* notes  = doc["notes"] | "";
    const char* mVer   = doc["master"]["version"] | topVer;
    const char* mUrl   = doc["master"]["url"] | "";
    const char* sVer   = doc["slave"]["version"] | topVer;
    const char* sUrl   = doc["slave"]["url"] | "";

    if (topVer[0] == '\0' && mVer[0] == '\0' && sVer[0] == '\0') {
      failJob("ملف manifest.json لا يحتوي على رقم إصدار صالح");
      return false;
    }

    memset(&_manifest, 0, sizeof(_manifest));
    _manifest.checked = true;
    strncpy(_manifest.version, topVer[0] ? topVer : mVer, sizeof(_manifest.version) - 1);
    ShowEngine::copyUtf8Safe(_manifest.notes, sizeof(_manifest.notes), notes);
    strncpy(_manifest.masterVersion, mVer, sizeof(_manifest.masterVersion) - 1);
    strncpy(_manifest.masterUrl, mUrl, sizeof(_manifest.masterUrl) - 1);
    strncpy(_manifest.slaveVersion, sVer, sizeof(_manifest.slaveVersion) - 1);
    strncpy(_manifest.slaveUrl, sUrl, sizeof(_manifest.slaveUrl) - 1);

    // Parse optional releases history array (newest first, up to OTA_MAX_RELEASES)
    JsonArray relArr = doc["releases"].as<JsonArray>();
    if (!relArr.isNull()) {
      for (JsonVariant v : relArr) {
        if (_manifest.releaseCount >= OTA_MAX_RELEASES) break;
        JsonObject ro = v.as<JsonObject>();
        if (ro.isNull()) continue;
        const char* rv = ro["version"] | "";
        if (rv[0] == '\0') continue;
        OtaReleaseItem& item = _manifest.releases[_manifest.releaseCount++];
        strncpy(item.version, rv, sizeof(item.version) - 1);
        ShowEngine::copyUtf8Safe(item.notes, sizeof(item.notes), ro["notes"] | "");
        strncpy(item.masterUrl, ro["masterUrl"] | "", sizeof(item.masterUrl) - 1);
        strncpy(item.slaveUrl,  ro["slaveUrl"]  | "", sizeof(item.slaveUrl) - 1);
      }
    }
    if (_manifest.releaseCount == 0) {
      OtaReleaseItem& item = _manifest.releases[0];
      strncpy(item.version, _manifest.version, sizeof(item.version) - 1);
      ShowEngine::copyUtf8Safe(item.notes, sizeof(item.notes), _manifest.notes);
      strncpy(item.masterUrl, _manifest.masterUrl, sizeof(item.masterUrl) - 1);
      strncpy(item.slaveUrl,  _manifest.slaveUrl,  sizeof(item.slaveUrl) - 1);
      _manifest.releaseCount = 1;
    }

    Serial.printf("[OTA] Manifest OK: v%s (%u releases)\n",
                  _manifest.version, static_cast<unsigned int>(_manifest.releaseCount));
    return true;
  }

  // --------------------------------------------------------------------------
  // Cloud Job Steps
  // --------------------------------------------------------------------------
  void runCloudCheckBlocking() {
    if (!connectTemporarySta()) return;
    const bool ok = fetchManifestWithActiveSta();
    restorePureAp();
    if (ok) {
      _jobProgress = 100;
      setMessage("تم فحص التحديثات بنجاح");
      _phase = JOB_DONE;
    }
  }

  void runCloudDownloadSlaveBlocking() {
    if (!connectTemporarySta()) return;

    if (!_manifest.checked || (_activeSlaveUrl[0] == '\0' && _manifest.slaveUrl[0] == '\0')) {
      if (!fetchManifestWithActiveSta()) {
        restorePureAp();
        return;
      }
    }
    const char* slaveUrl = _activeSlaveUrl[0] ? _activeSlaveUrl : _manifest.slaveUrl;
    if (slaveUrl[0] == '\0') {
      restorePureAp();
      failJob("رابط slave.bin غير موجود في manifest.json");
      return;
    }

    setMessage("جارٍ تحميل slave.bin من السحابة إلى ذاكرة الماستر...");
    _jobProgress = 30;
    pumpNetwork();

    WiFiClient plainClient;
    WiFiClientSecure tlsClient;
    HTTPClient http;
    if (!beginHttpWithRedirects(http, plainClient, tlsClient, slaveUrl)) {
      restorePureAp();
      failJob("فشل الاتصال برابط تحميل slave.bin");
      return;
    }

    const int code = http.GET();
    if (code != HTTP_CODE_OK) {
      char err[96];
      snprintf(err, sizeof(err), "فشل تحميل slave.bin (HTTP %d)", code);
      http.end();
      restorePureAp();
      failJob(err);
      return;
    }

    const int contentLen = http.getSize();
    if (contentLen > 0 && static_cast<size_t>(contentLen) > OTA_MAX_SLAVE_BYTES) {
      http.end();
      restorePureAp();
      failJob("حجم ملف slave.bin أكبر من الحد المسموح (1MB)");
      return;
    }

    if (!LittleFS.exists("/ota")) LittleFS.mkdir("/ota");
    if (LittleFS.exists(OTA_SLAVE_TMP_PATH)) LittleFS.remove(OTA_SLAVE_TMP_PATH);
    File outFile = LittleFS.open(OTA_SLAVE_TMP_PATH, "w");
    if (!outFile) {
      http.end();
      restorePureAp();
      failJob("فشل إنشاء الملف المؤقت في LittleFS");
      return;
    }

    WiFiClient* stream = http.getStreamPtr();
    uint8_t buf[1024];
    size_t written = 0;
    bool magicChecked = false;
    unsigned long lastDataMs = millis();
    unsigned long lastPumpMs = millis();

    while (http.connected() || (stream && stream->available() > 0)) {
      if (contentLen > 0 && written >= static_cast<size_t>(contentLen)) break;

      size_t avail = stream ? stream->available() : 0;
      if (avail > 0) {
        size_t toRead = (avail > sizeof(buf)) ? sizeof(buf) : avail;
        int n = stream->readBytes(buf, toRead);
        if (n > 0) {
          if (!magicChecked) {
            magicChecked = true;
            if (buf[0] != ESP_IMAGE_MAGIC_BYTE) {
              outFile.close();
              LittleFS.remove(OTA_SLAVE_TMP_PATH);
              http.end();
              restorePureAp();
              failJob("ملف slave.bin غير صالح (البايت الأول ليس 0xE9)");
              return;
            }
          }
          if (written + static_cast<size_t>(n) > OTA_MAX_SLAVE_BYTES ||
              outFile.write(buf, static_cast<size_t>(n)) != static_cast<size_t>(n)) {
            outFile.close();
            LittleFS.remove(OTA_SLAVE_TMP_PATH);
            http.end();
            restorePureAp();
            failJob("فشل كتابة slave.bin في ذاكرة LittleFS");
            return;
          }
          written += static_cast<size_t>(n);
          lastDataMs = millis();

          if (contentLen > 0) {
            _jobProgress = static_cast<uint8_t>(30 + ((written * 55UL) / static_cast<size_t>(contentLen)));
          }
        }
      } else {
        if ((millis() - lastDataMs) > 15000UL) {
          outFile.close();
          LittleFS.remove(OTA_SLAVE_TMP_PATH);
          http.end();
          restorePureAp();
          failJob("انتهت مهلة تحميل slave.bin من السحابة");
          return;
        }
        delay(5);
      }

      if ((millis() - lastPumpMs) >= 120UL) {
        lastPumpMs = millis();
        pumpNetwork();
      }
    }

    outFile.close();
    http.end();

    // CRITICAL: Disconnect STA & restore pure WIFI_AP on Channel 1 BEFORE triggering Slaves!
    restorePureAp();

    if (written < OTA_MIN_FIRMWARE_BYTES || (contentLen > 0 && written != static_cast<size_t>(contentLen))) {
      LittleFS.remove(OTA_SLAVE_TMP_PATH);
      failJob("تحميل slave.bin غير مكتمل أو حجمه غير صالح");
      return;
    }

    if (LittleFS.exists(OTA_SLAVE_BIN_PATH)) LittleFS.remove(OTA_SLAVE_BIN_PATH);
    if (!LittleFS.rename(OTA_SLAVE_TMP_PATH, OTA_SLAVE_BIN_PATH)) {
      LittleFS.remove(OTA_SLAVE_TMP_PATH);
      failJob("فشل تثبيت ملف /ota/slave.bin في الذاكرة");
      return;
    }

    _jobProgress = 88;
    setMessage("تم العودة للقناة 1 — بانتظار إعادة اتصال السليفات...");
    _phase = JOB_WAIT_SLAVES_RECONNECT;
    _phaseStartedMs = millis();
  }

  void stepWaitSlavesReconnect() {
    const unsigned long elapsed = millis() - _phaseStartedMs;
    bool allFresh = true;
    for (uint8_t b = 2; b <= BOARD_COUNT; b++) {
      if ((_targetSlaveMask & boardIdToBit(b)) == 0) continue;
      if (_udp.getLastHeartbeatMs(b) < _apRestoredAtMs) {
        allFresh = false;
      }
    }

    // Wait at least 2.5s for Wi-Fi AP stabilization, max 9s for slaves to reconnect on Ch 1
    if ((elapsed >= 2500UL && allFresh) || elapsed >= 9000UL) {
      _udp.sendOtaCommand(_targetSlaveMask, OTA_LOCAL_SLAVE_URL);
      _jobProgress = (_cloudTarget == OTA_TARGET_ALL) ? 60 : 95;
      setMessage("تم إرسال أمر التحديث للسليفات — جارٍ التثبيت...");
      _phase = JOB_WAIT_SLAVES_FLASH;
      _phaseStartedMs = millis();
    }
  }

  void stepWaitSlavesFlash() {
    const unsigned long elapsed = millis() - _phaseStartedMs;
    bool anyPending = false;
    uint8_t doneCount = 0;
    uint8_t targetCount = 0;

    for (uint8_t b = 2; b <= BOARD_COUNT; b++) {
      if ((_targetSlaveMask & boardIdToBit(b)) == 0) continue;
      targetCount++;
      const char* st = _udp.getBoardOtaState(b);
      if (strcmp(st, "DONE") == 0) {
        doneCount++;
      } else if (strcmp(st, "ERROR") != 0) {
        anyPending = true;
      }
    }

    const bool finishedAll = (!anyPending) || (elapsed >= 45000UL);
    if (!finishedAll) {
      return;
    }

    if (_cloudTarget == OTA_TARGET_ALL) {
      // Proceed to Master cloud update after Slaves finish
      _jobProgress = 70;
      setMessage("اكتملت مرحلة السليفات — جارٍ بدء تحديث الماستر...");
      _phase = JOB_CLOUD_UPDATE_MASTER;
      _phaseStartedMs = millis();
    } else {
      _jobProgress = 100;
      if (doneCount == targetCount && targetCount > 0) {
        setMessage("تم تحديث جميع السليفات بنجاح!");
      } else {
        setMessage("انتهت مهلة انتظار بعض السليفات — راجع حالة كل لوحة أعلاه");
      }
      _phase = JOB_DONE;
    }
  }

  void runCloudUpdateMasterBlocking() {
    if (!connectTemporarySta()) return;

    if (!_manifest.checked || (_activeMasterUrl[0] == '\0' && _manifest.masterUrl[0] == '\0')) {
      if (!fetchManifestWithActiveSta()) {
        restorePureAp();
        return;
      }
    }
    const char* masterUrl = _activeMasterUrl[0] ? _activeMasterUrl : _manifest.masterUrl;
    if (masterUrl[0] == '\0') {
      restorePureAp();
      failJob("رابط master.bin غير موجود في manifest.json");
      return;
    }

    _udp.setBoardOtaStatus(BOARD_ID_MASTER, "DOWNLOADING", "جارٍ التحميل من السحابة...");
    setMessage("جارٍ تحميل وتثبيت master.bin على الماستر...");
    _jobProgress = 75;
    pumpNetwork();

    WiFiClient plainClient;
    WiFiClientSecure tlsClient;
    HTTPClient http;
    if (!beginHttpWithRedirects(http, plainClient, tlsClient, masterUrl)) {
      restorePureAp();
      _udp.setBoardOtaStatus(BOARD_ID_MASTER, "ERROR", "فشل الاتصال بالرابط");
      failJob("فشل الاتصال برابط تحميل master.bin");
      return;
    }

    const int code = http.GET();
    if (code != HTTP_CODE_OK) {
      char err[96];
      snprintf(err, sizeof(err), "فشل تحميل master.bin (HTTP %d)", code);
      http.end();
      restorePureAp();
      _udp.setBoardOtaStatus(BOARD_ID_MASTER, "ERROR", err);
      failJob(err);
      return;
    }

    const int contentLen = http.getSize();
    WiFiClient* stream = http.getStreamPtr();
    uint8_t buf[1024];
    size_t written = 0;
    bool started = false;
    unsigned long lastDataMs = millis();
    unsigned long lastPumpMs = millis();

    while (http.connected() || (stream && stream->available() > 0)) {
      if (contentLen > 0 && written >= static_cast<size_t>(contentLen)) break;

      size_t avail = stream ? stream->available() : 0;
      if (avail > 0) {
        size_t toRead = (avail > sizeof(buf)) ? sizeof(buf) : avail;
        int n = stream->readBytes(buf, toRead);
        if (n > 0) {
          if (!started) {
            if (buf[0] != ESP_IMAGE_MAGIC_BYTE) {
              http.end();
              restorePureAp();
              _udp.setBoardOtaStatus(BOARD_ID_MASTER, "ERROR", "ملف غير صالح (0xE9)");
              failJob("ملف master.bin غير صالح (البايت الأول ليس 0xE9)");
              return;
            }
            const size_t updateSize = (contentLen > 0) ? static_cast<size_t>(contentLen) : UPDATE_SIZE_UNKNOWN;
            if (!Update.begin(updateSize)) {
              http.end();
              restorePureAp();
              _udp.setBoardOtaStatus(BOARD_ID_MASTER, "ERROR", "Update.begin فشل");
              failJob("فشل تهيئة قسم التحديث على ESP32");
              return;
            }
            started = true;
            _udp.setBoardOtaStatus(BOARD_ID_MASTER, "FLASHING", "جارٍ الكتابة في الفلاش...");
          }

          if (Update.write(buf, static_cast<size_t>(n)) != static_cast<size_t>(n)) {
            Update.abort();
            http.end();
            restorePureAp();
            _udp.setBoardOtaStatus(BOARD_ID_MASTER, "ERROR", "خطأ في الكتابة");
            failJob("فشل كتابة master.bin في الذاكرة");
            return;
          }
          written += static_cast<size_t>(n);
          lastDataMs = millis();

          if (contentLen > 0) {
            _jobProgress = static_cast<uint8_t>(75 + ((written * 23UL) / static_cast<size_t>(contentLen)));
          }
        }
      } else {
        if ((millis() - lastDataMs) > 15000UL) {
          if (started) Update.abort();
          http.end();
          restorePureAp();
          _udp.setBoardOtaStatus(BOARD_ID_MASTER, "ERROR", "انتهت المهلة");
          failJob("انتهت مهلة تحميل master.bin");
          return;
        }
        delay(5);
      }

      if ((millis() - lastPumpMs) >= 120UL) {
        lastPumpMs = millis();
        pumpNetwork();
      }
    }

    http.end();
    restorePureAp();

    if (!started || written < OTA_MIN_FIRMWARE_BYTES ||
        (contentLen > 0 && written != static_cast<size_t>(contentLen)) ||
        !Update.end(true) || !Update.isFinished()) {
      if (started) Update.abort();
      _udp.setBoardOtaStatus(BOARD_ID_MASTER, "ERROR", "فشل التحقق النهائي");
      failJob("فشل التحقق النهائي من master.bin — لم يتم تعديل النظام");
      return;
    }

    _jobProgress = 100;
    _udp.setBoardOtaStatus(BOARD_ID_MASTER, "REBOOTING", "تم التثبيت — جارٍ إعادة التشغيل");
    setMessage("تم تحديث الماستر بنجاح! جارٍ إعادة التشغيل...");
    _phase = JOB_DONE;
    _rebootScheduled = true;
    _rebootAtMs = millis() + 900UL;
  }

  UdpSyncManager& _udp;
  ShowEngine&     _show;
  OtaPumpCallback _pump;

  bool _fsReady;
  OtaConfig       _cfg;
  OtaManifestInfo _manifest;
  char            _selectedVersion[FW_VERSION_MAX_LEN];
  char            _activeMasterUrl[256];
  char            _activeSlaveUrl[256];

  OtaJobPhase    _phase;
  OtaCloudTarget _cloudTarget;
  uint8_t        _targetSlaveMask;
  uint8_t        _jobProgress;
  char           _jobMessage[128];
  char           _jobError[128];
  unsigned long  _phaseStartedMs;
  unsigned long  _apRestoredAtMs;
  bool           _rebootScheduled;
  unsigned long  _rebootAtMs;

  // Local multipart upload state
  bool   _localUploadActive;
  bool   _localUploadIsMaster;
  bool   _localUploadOk;
  size_t _localUploadBytes;
  bool   _localSlaveAutoTrigger;
  uint8_t _localSlaveMask;
  File   _uploadFile;
  char   _localUploadError[128];
};

#endif // STAGELIGHT_OTA_MANAGER_H
