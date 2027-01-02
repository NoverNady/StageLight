/*
 * ============================================================================
 * StageLight — Shadow Theater 3-Curtain RGB Lighting Controller
 * SLAVE FIRMWARE (NodeMCU V3 / ESP-12E / ESP8266) — With Dual-Mode OTA Support
 * ============================================================================
 * UNIFIED OTA SLAVE_ID & REMOTE FAMILY PERSISTENCE:
 *   - Persists BOTH `slaveId` (2 or 3) AND `remoteFamily` (0=0xFF, 1=0xF7) in
 *     EEPROM with magic header 0x534C + version + XOR checksum.
 *   - Defaults if uninitialized: Slave #2 -> 0xFF (Remote 1), Slave #3 -> 0xF7 (Remote 2).
 *   - Updating via ONE unified `slave.bin` preserves both EEPROM `slaveId` and
 *     `remoteFamily` intact!
 *   - Receiving `CFG:<boardId>:<familyIdx>` from Master updates `activeFamily`
 *     and writes EEPROM only if changed.
 *   - Serial Monitor helpers (115200 baud):
 *       SETID 2  |  SETID 3  |  SETFAM FF  |  SETFAM F7  |  ID
 *
 * IR Emitter:    D2 (GPIO 4) driving 2N2222 NPN low-side switch -> IR LED
 * Wi-Fi STA:     Connects to Master SoftAP "StageLight" / "12345678"
 * UDP Sync Port: 4210
 *   - Sends HB:<id>:<version>:<familyIdx> to 192.168.4.1:4210 every 2000ms
 *   - Receives CMD:<seq>:<mask>:<keyIdx> (deduplicated by seq)
 *   - Receives CFG:<boardId>:<familyIdx> (dynamic 0xFF / 0xF7 override + EEPROM persist)
 *   - Receives OTA:<seq>:<mask>:<url>    (deduplicated by seq, pulls .bin over HTTP)
 *   - Sends OTAST:<id>:<state>:<detail>  (DOWNLOADING / FLASHING / REBOOTING / ERROR)
 *
 * Required Arduino Libraries:
 *   1. IRremoteESP8266 (by David Conran / Crankshaft)
 *   (EEPROM, ESP8266WiFi, WiFiUdp, ESP8266HTTPClient, Updater are built-in!)
 * ============================================================================
 */

// ==================== FIRST-FLASH DEFAULT CONFIGURATION ====================
#define DEFAULT_SLAVE_ID       2  // Used ONLY if EEPROM is uninitialized (2 or 3)
// Default remote family when EEPROM is uninitialized is derived automatically
// from slaveId: Slave #2 -> 0xFF (Remote 1), Slave #3 -> 0xF7 (Remote 2).
// ===========================================================================

#include <Arduino.h>
#include <EEPROM.h>
#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClient.h>
#include <WiFiUdp.h>
#include <IRsend.h>
#include "protocol.h"

#if (DEFAULT_SLAVE_ID < 2 || DEFAULT_SLAVE_ID > 3)
  #error "DEFAULT_SLAVE_ID must be 2 or 3"
#endif

// EEPROM layout (v2 persists slaveId + remoteFamily; migrates cleanly from v1)
static const uint16_t EEPROM_MAGIC      = 0x534C; // "SL"
static const uint8_t  EEPROM_VERSION_V1 = 1;
static const uint8_t  EEPROM_VERSION_V2 = 2;
static const size_t   EEPROM_SIZE       = 16;

struct SlaveEepromV1 {
  uint16_t magic;
  uint8_t  version;
  uint8_t  slaveId;
  uint8_t  checksum;
};

struct SlaveEepromV2 {
  uint16_t magic;
  uint8_t  version;
  uint8_t  slaveId;
  uint8_t  remoteFamily; // 0 = IR_FAMILY_FF, 1 = IR_FAMILY_F7
  uint8_t  checksum;
};

struct IrQueueItem {
  uint32_t code;
  uint8_t  keyIdx;
};

static const uint16_t SLAVE_IR_PIN = D2; // GPIO 4 on NodeMCU V3
static const uint8_t  IR_QUEUE_CAP = 24;
static const IPAddress MASTER_IP(192, 168, 4, 1);

IRsend  irsend(SLAVE_IR_PIN);
WiFiUDP udp;

// Active board identity & remote family loaded from EEPROM in setup()
static uint8_t  slaveId      = DEFAULT_SLAVE_ID;
static uint8_t  myBoardBit   = static_cast<uint8_t>(1U << (DEFAULT_SLAVE_ID - 1));
static IrFamily activeFamily = getDefaultBoardFamily(DEFAULT_SLAVE_ID);

// Separate sequence deduplication for CMD and OTA packets
static bool     hasLastCmdSeq = false;
static uint32_t lastCmdSeq    = 0;
static bool     hasLastOtaSeq = false;
static uint32_t lastOtaSeq    = 0;

// Pending OTA trigger (handled cleanly in loop() outside UDP drain)
static bool          pendingOta        = false;
static char          pendingOtaUrl[OTA_URL_MAX_LEN] = { 0 };
static unsigned long pendingOtaStartAt = 0;

// Non-blocking IR transmit ring buffer (enforces post-send 160ms / 260ms-after-ON gaps)
static IrQueueItem   irQueue[IR_QUEUE_CAP];
static uint8_t       irHead          = 0;
static uint8_t       irTail          = 0;
static uint8_t       irCount         = 0;
static unsigned long irLastSendEndMs = 0;
static unsigned long irRequiredGapMs = IR_GUARD_GAP_MS;
static bool          irHasSentOnce   = false;

// Heartbeat, Master dead-link watchdog & Wi-Fi reconnection tracking
static const unsigned long MASTER_SILENCE_TIMEOUT_MS = 6500UL; // 4 missed HBs (1.5s each)
static const unsigned long WIFI_RECONNECT_RETRY_MS   = 8000UL; // Never abort mid-DHCP handshake
static unsigned long lastHbMs         = 0;
static unsigned long lastMasterRxMs   = 0;
static bool          wasConnected     = false;
static unsigned long lastReconnectTry = 0;
static uint8_t       reconnectCount   = 0;

// Serial CLI buffer for optional "SETID 2/3", "SETFAM FF/F7", "ID" helpers
static char   serialLine[32];
static size_t serialLinePos = 0;

// ============================================================================
// EEPROM Persistent Slave ID + Remote Family (v2 with v1 migration)
// ============================================================================
static uint8_t computeV1Checksum(uint16_t magic, uint8_t ver, uint8_t id) {
  return static_cast<uint8_t>(((magic >> 8) & 0xFF) ^ (magic & 0xFF) ^ ver ^ id);
}

static uint8_t computeV2Checksum(uint16_t magic, uint8_t ver, uint8_t id, uint8_t fam) {
  return static_cast<uint8_t>(((magic >> 8) & 0xFF) ^ (magic & 0xFF) ^ ver ^ id ^ fam);
}

static void saveSlaveConfigToEeprom(uint8_t id, IrFamily fam) {
  if (id < 2 || id > 3) return;
  SlaveEepromV2 rec;
  rec.magic        = EEPROM_MAGIC;
  rec.version      = EEPROM_VERSION_V2;
  rec.slaveId      = id;
  rec.remoteFamily = (fam == IR_FAMILY_F7) ? 1 : 0;
  rec.checksum     = computeV2Checksum(rec.magic, rec.version, rec.slaveId, rec.remoteFamily);
  EEPROM.put(0, rec);
  EEPROM.commit();
}

static void loadOrInitSlaveConfig() {
  EEPROM.begin(EEPROM_SIZE);

  // 1. Check for v2 record (slaveId + remoteFamily)
  SlaveEepromV2 v2;
  EEPROM.get(0, v2);
  if (v2.magic == EEPROM_MAGIC &&
      v2.version == EEPROM_VERSION_V2 &&
      (v2.slaveId == 2 || v2.slaveId == 3) &&
      v2.remoteFamily <= 1 &&
      v2.checksum == computeV2Checksum(v2.magic, v2.version, v2.slaveId, v2.remoteFamily)) {
    slaveId      = v2.slaveId;
    activeFamily = (v2.remoteFamily == 1) ? IR_FAMILY_F7 : IR_FAMILY_FF;
    return;
  }

  // 2. Migrate cleanly from v1 record (preserving slaveId, initializing family from hardware default)
  SlaveEepromV1 v1;
  EEPROM.get(0, v1);
  if (v1.magic == EEPROM_MAGIC &&
      v1.version == EEPROM_VERSION_V1 &&
      (v1.slaveId == 2 || v1.slaveId == 3) &&
      v1.checksum == computeV1Checksum(v1.magic, v1.version, v1.slaveId)) {
    slaveId      = v1.slaveId;
    activeFamily = getDefaultBoardFamily(slaveId);
    saveSlaveConfigToEeprom(slaveId, activeFamily);
    return;
  }

  // 3. Fresh board: initialize from compile-time default and persist
  slaveId      = DEFAULT_SLAVE_ID;
  activeFamily = getDefaultBoardFamily(slaveId);
  saveSlaveConfigToEeprom(slaveId, activeFamily);
}

// ============================================================================
// Non-blocking Single-Shot NEC IR Transmission (Post-Send Cooldowns)
// ============================================================================
static void transmitIrNow(uint32_t code, uint8_t keyIdx) {
  // Single clean NEC frame (0 repeats) to eliminate floodlight flicker
  irsend.sendNEC(code, IR_NEC_BITS, IR_NEC_REPEATS);
  digitalWrite(SLAVE_IR_PIN, LOW); // Guarantee IR LED stays strictly OFF after frame
  // CRITICAL: Measure cooldown AFTER sendNEC() (~67.5ms) completes!
  irLastSendEndMs = millis();
  irRequiredGapMs = (keyIdx == KEY_ON) ? IR_POST_ON_GAP_MS : IR_GUARD_GAP_MS;
  irHasSentOnce   = true;
}

static void enqueueIrKey(uint8_t keyIdx, uint32_t seq) {
  const uint32_t code = getIrCode(activeFamily, keyIdx);
  if (code == 0) return;

  Serial.printf("[SLAVE id=%u fam=%s] seq=%lu key=%u code=0x%06lX\n",
                static_cast<unsigned int>(slaveId),
                irFamilyToStr(activeFamily),
                static_cast<unsigned long>(seq),
                static_cast<unsigned int>(keyIdx),
                static_cast<unsigned long>(code));

  const unsigned long now = millis();
  if (irCount == 0 && (!irHasSentOnce || (now - irLastSendEndMs) >= irRequiredGapMs)) {
    transmitIrNow(code, keyIdx);
    return;
  }

  if (irCount >= IR_QUEUE_CAP) {
    irHead = (irHead + 1) % IR_QUEUE_CAP;
    irCount--;
  }

  irQueue[irTail].code   = code;
  irQueue[irTail].keyIdx = keyIdx;
  irTail = (irTail + 1) % IR_QUEUE_CAP;
  irCount++;
}

static void updateIrQueue() {
  if (irCount == 0) return;
  const unsigned long now = millis();
  if (irHasSentOnce && (now - irLastSendEndMs) < irRequiredGapMs) {
    return;
  }

  const IrQueueItem item = irQueue[irHead];
  irHead = (irHead + 1) % IR_QUEUE_CAP;
  irCount--;
  transmitIrNow(item.code, item.keyIdx);
}

// ============================================================================
// UDP Heartbeat, Status Reporting & HTTP Pull OTA
// ============================================================================
static void sendUdpToMaster(const char* payload) {
  udp.beginPacket(MASTER_IP, STAGELIGHT_UDP_PORT);
  udp.write(reinterpret_cast<const uint8_t*>(payload), strlen(payload));
  udp.endPacket();
}

static void sendHeartbeat() {
  char pkt[40];
  snprintf(pkt, sizeof(pkt), "HB:%u:%s:%u",
           static_cast<unsigned int>(slaveId),
           SLAVE_FW_VERSION,
           static_cast<unsigned int>(activeFamily == IR_FAMILY_F7 ? 1 : 0));
  sendUdpToMaster(pkt);
  lastHbMs = millis();
}

static void sendOtaStatus(const char* state, const char* detail) {
  char pkt[112];
  snprintf(pkt, sizeof(pkt), "OTAST:%u:%s:%s",
           static_cast<unsigned int>(slaveId),
           state ? state : "ERROR",
           detail ? detail : "");
  sendUdpToMaster(pkt);
  Serial.printf("[Slave #%u] %s\n", static_cast<unsigned int>(slaveId), pkt);
}

static bool attemptHttpOtaOnce(const char* url, char* errOut, size_t errOutSize) {
  WiFiClient client;
  HTTPClient http;
  http.setTimeout(20000);
  http.setReuse(false);

  if (!http.begin(client, url)) {
    snprintf(errOut, errOutSize, "HTTP begin failed");
    return false;
  }

  const int httpCode = http.GET();
  if (httpCode != HTTP_CODE_OK) {
    snprintf(errOut, errOutSize, "HTTP %d", httpCode);
    http.end();
    return false;
  }

  const int contentLength = http.getSize();
  if (contentLength <= 1024) {
    snprintf(errOut, errOutSize, "Invalid size (%d)", contentLength);
    http.end();
    return false;
  }

  WiFiClient* stream = http.getStreamPtr();
  if (!stream) {
    snprintf(errOut, errOutSize, "No stream");
    http.end();
    return false;
  }

  // Read first chunk and verify ESP8266 firmware magic byte (0xE9) BEFORE Update.begin
  uint8_t buf[1024];
  unsigned long waitStart = millis();
  while (stream->available() == 0 && (millis() - waitStart) < 5000UL) {
    delay(10);
    yield();
  }
  int firstRead = stream->readBytes(buf, sizeof(buf));
  if (firstRead <= 0) {
    snprintf(errOut, errOutSize, "Empty stream");
    http.end();
    return false;
  }
  if (buf[0] != ESP_IMAGE_MAGIC_BYTE) {
    snprintf(errOut, errOutSize, "Bad magic 0x%02X", static_cast<unsigned int>(buf[0]));
    http.end();
    return false;
  }

  if (!Update.begin(static_cast<size_t>(contentLength))) {
    snprintf(errOut, errOutSize, "Update.begin err %u", static_cast<unsigned int>(Update.getError()));
    http.end();
    return false;
  }

  size_t writtenTotal = 0;
  if (Update.write(buf, static_cast<size_t>(firstRead)) != static_cast<size_t>(firstRead)) {
    snprintf(errOut, errOutSize, "Write err %u", static_cast<unsigned int>(Update.getError()));
    Update.end(false);
    http.end();
    return false;
  }
  writtenTotal += static_cast<size_t>(firstRead);

  int lastReportedPct = 0;
  unsigned long lastProgressMs = millis();
  sendOtaStatus("DOWNLOADING", "0%");

  while (writtenTotal < static_cast<size_t>(contentLength)) {
    if (!http.connected() && stream->available() == 0) {
      break;
    }

    size_t avail = stream->available();
    if (avail > 0) {
      size_t toRead = (avail > sizeof(buf)) ? sizeof(buf) : avail;
      int n = stream->readBytes(buf, toRead);
      if (n <= 0) {
        delay(5);
        yield();
        continue;
      }
      if (Update.write(buf, static_cast<size_t>(n)) != static_cast<size_t>(n)) {
        snprintf(errOut, errOutSize, "Flash write err %u", static_cast<unsigned int>(Update.getError()));
        Update.end(false);
        http.end();
        return false;
      }
      writtenTotal += static_cast<size_t>(n);
      lastProgressMs = millis();

      int pct = static_cast<int>((writtenTotal * 100UL) / static_cast<size_t>(contentLength));
      if (pct >= lastReportedPct + 15 || pct == 100) {
        lastReportedPct = pct;
        char pctBuf[12];
        snprintf(pctBuf, sizeof(pctBuf), "%d%%", pct);
        sendOtaStatus("DOWNLOADING", pctBuf);
      }
    } else {
      if ((millis() - lastProgressMs) > 15000UL) {
        snprintf(errOut, errOutSize, "Stream timeout");
        Update.end(false);
        http.end();
        return false;
      }
      delay(5);
    }
    yield();
  }

  http.end();

  if (writtenTotal != static_cast<size_t>(contentLength)) {
    snprintf(errOut, errOutSize, "Short read %u/%d",
             static_cast<unsigned int>(writtenTotal), contentLength);
    Update.end(false);
    return false;
  }

  sendOtaStatus("FLASHING", "Verifying");
  if (!Update.end(true) || !Update.isFinished()) {
    snprintf(errOut, errOutSize, "Update.end err %u", static_cast<unsigned int>(Update.getError()));
    return false;
  }

  return true;
}

static void performHttpOta(const char* url) {
  Serial.printf("[Slave #%u] Starting HTTP OTA from: %s\n",
                static_cast<unsigned int>(slaveId), url);
  sendOtaStatus("DOWNLOADING", "Connecting");

  char errMsg[48] = { 0 };
  bool ok = attemptHttpOtaOnce(url, errMsg, sizeof(errMsg));
  if (!ok) {
    // One clean retry in case Master WebServer was busy serving the other Slave
    Serial.printf("[Slave #%u] OTA attempt 1 failed (%s), retrying...\n",
                  static_cast<unsigned int>(slaveId), errMsg);
    delay(1200);
    yield();
    errMsg[0] = '\0';
    ok = attemptHttpOtaOnce(url, errMsg, sizeof(errMsg));
  }

  if (ok) {
    sendOtaStatus("REBOOTING", "OK");
    delay(250);
    ESP.restart();
  } else {
    sendOtaStatus("ERROR", errMsg[0] ? errMsg : "OTA failed");
  }
}

static void handleIncomingUdp() {
  int packetSize = udp.parsePacket();
  while (packetSize > 0) {
    char buf[224];
    int len = udp.read(buf, sizeof(buf) - 1);
    if (len > 0) {
      buf[len] = '\0';
      lastMasterRxMs = millis(); // Master is alive and reachable

      if (strncmp(buf, "HBOK", 4) == 0) {
        packetSize = udp.parsePacket();
        continue;
      }

      uint32_t seq = 0;
      uint8_t mask = 0;
      uint8_t keyIdx = 0;
      if (parseCmdPacket(buf, seq, mask, keyIdx)) {
        if (!hasLastCmdSeq || seq != lastCmdSeq) {
          hasLastCmdSeq = true;
          lastCmdSeq = seq;
          if (mask & myBoardBit) {
            enqueueIrKey(keyIdx, seq);
          }
        }
      } else {
        char otaUrl[OTA_URL_MAX_LEN];
        if (parseOtaPacket(buf, seq, mask, otaUrl, sizeof(otaUrl))) {
          // Deduplicate OTA trigger packets using seq just like CMD
          if (!hasLastOtaSeq || seq != lastOtaSeq) {
            hasLastOtaSeq = true;
            lastOtaSeq = seq;
            if (mask & myBoardBit) {
              strncpy(pendingOtaUrl, otaUrl, sizeof(pendingOtaUrl) - 1);
              pendingOtaUrl[sizeof(pendingOtaUrl) - 1] = '\0';
              // Slight stagger for Slave #3 when both slaves update simultaneously
              const bool bothTargeted = ((mask & 0x06) == 0x06);
              pendingOtaStartAt = millis() + ((bothTargeted && slaveId == 3) ? 900UL : 50UL);
              pendingOta = true;
              Serial.printf("[Slave #%u] Queued OTA seq=%lu url=%s\n",
                            static_cast<unsigned int>(slaveId),
                            static_cast<unsigned long>(seq),
                            pendingOtaUrl);
            }
          }
        } else {
          uint8_t cfgBoardId = 0;
          IrFamily cfgFamily = IR_FAMILY_FF;
          if (parseConfigPacket(buf, cfgBoardId, cfgFamily) && cfgBoardId == slaveId) {
            if (activeFamily != cfgFamily) {
              activeFamily = cfgFamily;
              saveSlaveConfigToEeprom(slaveId, activeFamily);
              Serial.printf("[SLAVE id=%u fam=%s] Updated & persisted IR family\n",
                            static_cast<unsigned int>(slaveId),
                            irFamilyToStr(activeFamily));
              // Immediately acknowledge via heartbeat so Master UI confirms sync right away
              sendHeartbeat();
            }
          }
        }
      }
    }
    packetSize = udp.parsePacket();
  }
}

static void forceCleanWifiReconnect(const char* reason) {
  Serial.printf("[Slave #%u] Reconnecting Wi-Fi (%s)...\n",
                static_cast<unsigned int>(slaveId), reason);
  wasConnected  = false;
  hasLastCmdSeq = false;
  hasLastOtaSeq = false;
  udp.stop();
  WiFi.disconnect(false);
  delay(50);
  WiFi.mode(WIFI_STA);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  WiFi.setAutoReconnect(true);
  // Alternate fast Channel-1 direct connect with full-channel scan fallback
  if ((reconnectCount % 2) == 0) {
    WiFi.begin(STAGELIGHT_AP_SSID, STAGELIGHT_AP_PASS, STAGELIGHT_AP_CHANNEL);
  } else {
    WiFi.begin(STAGELIGHT_AP_SSID, STAGELIGHT_AP_PASS);
  }
  reconnectCount++;
  const unsigned long now = millis();
  lastReconnectTry = now;
  lastMasterRxMs   = now;
}

static void maintainWiFi() {
  const bool connected = (WiFi.status() == WL_CONNECTED);
  const unsigned long now = millis();

  if (connected && !wasConnected) {
    wasConnected   = true;
    hasLastCmdSeq  = false;
    hasLastOtaSeq  = false;
    lastMasterRxMs = now;
    udp.stop();
    udp.begin(STAGELIGHT_UDP_PORT);
    Serial.printf("[SLAVE id=%u fam=%s] Connected to %s, IP=%s (FW %s)\n",
                  static_cast<unsigned int>(slaveId),
                  irFamilyToStr(activeFamily),
                  STAGELIGHT_AP_SSID,
                  WiFi.localIP().toString().c_str(),
                  SLAVE_FW_VERSION);
    sendHeartbeat();
  } else if (connected && wasConnected) {
    // Watchdog: if Master was power-cycled, ESP8266 may stay stuck on a stale
    // association without seeing Deauth. Force clean re-scan if silent > 6.5s!
    if ((now - lastMasterRxMs) >= MASTER_SILENCE_TIMEOUT_MS) {
      forceCleanWifiReconnect("Master silent >6.5s");
    }
  } else if (!connected) {
    if (wasConnected) {
      wasConnected  = false;
      hasLastCmdSeq = false;
      hasLastOtaSeq = false;
      udp.stop();
      Serial.printf("[Slave #%u] Wi-Fi disconnected, waiting to reconnect...\n",
                    static_cast<unsigned int>(slaveId));
    }
    if ((now - lastReconnectTry) >= WIFI_RECONNECT_RETRY_MS) {
      forceCleanWifiReconnect("AP retry");
    }
  }
}

// Optional Serial helper: "SETID 2/3", "SETFAM FF/F7", "ID" at 115200 baud
static void pollSerialHelper() {
  while (Serial.available() > 0) {
    char c = static_cast<char>(Serial.read());
    if (c == '\r') continue;
    if (c == '\n') {
      serialLine[serialLinePos] = '\0';
      if (strncmp(serialLine, "SETID ", 6) == 0) {
        int newId = atoi(serialLine + 6);
        if (newId == 2 || newId == 3) {
          IrFamily defFam = getDefaultBoardFamily(static_cast<uint8_t>(newId));
          saveSlaveConfigToEeprom(static_cast<uint8_t>(newId), defFam);
          Serial.printf("[Slave] Saved EEPROM ID=%d, Family=%s. Rebooting...\n",
                        newId, irFamilyToStr(defFam));
          delay(200);
          ESP.restart();
        } else {
          Serial.println("[Slave] Invalid ID. Use SETID 2 or SETID 3.");
        }
      } else if (strncmp(serialLine, "SETFAM ", 7) == 0) {
        IrFamily newFam = irFamilyFromStr(serialLine + 7);
        activeFamily = newFam;
        saveSlaveConfigToEeprom(slaveId, activeFamily);
        Serial.printf("[Slave] Saved EEPROM Family=%s.\n", irFamilyToStr(activeFamily));
        if (WiFi.status() == WL_CONNECTED) sendHeartbeat();
      } else if (strcmp(serialLine, "ID") == 0) {
        Serial.printf("[SLAVE id=%u fam=%s] FW=%s\n",
                      static_cast<unsigned int>(slaveId),
                      irFamilyToStr(activeFamily),
                      SLAVE_FW_VERSION);
      }
      serialLinePos = 0;
    } else if (serialLinePos < sizeof(serialLine) - 1) {
      serialLine[serialLinePos++] = c;
    }
  }
}

// ============================================================================
// Setup & Loop
// ============================================================================
void setup() {
  Serial.begin(115200);
  delay(100);

  loadOrInitSlaveConfig();
  myBoardBit = boardIdToBit(slaveId);

  Serial.printf("\n[StageLight] Booting NodeMCU Slave #%u | FW %s | IR Family: 0x%s\n",
                static_cast<unsigned int>(slaveId),
                SLAVE_FW_VERSION,
                irFamilyToStr(activeFamily));
  Serial.println("[StageLight] Serial helpers: 'SETID 2', 'SETID 3', 'SETFAM FF', 'SETFAM F7', 'ID'.");

  pinMode(SLAVE_IR_PIN, OUTPUT);
  digitalWrite(SLAVE_IR_PIN, LOW);
  irsend.begin();

  // Disable Wi-Fi sleep for instant UDP packet reception
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  WiFi.setAutoReconnect(true);
  WiFi.begin(STAGELIGHT_AP_SSID, STAGELIGHT_AP_PASS, STAGELIGHT_AP_CHANNEL);
  reconnectCount   = 1;
  lastReconnectTry = millis();
  lastMasterRxMs   = millis();
}

void loop() {
  pollSerialHelper();
  maintainWiFi();

  if (WiFi.status() == WL_CONNECTED) {
    handleIncomingUdp();

    if (pendingOta && static_cast<long>(millis() - pendingOtaStartAt) >= 0) {
      pendingOta = false;
      performHttpOta(pendingOtaUrl);
    }

    if (millis() - lastHbMs >= SLAVE_HB_INTERVAL_MS) {
      sendHeartbeat();
    }
  }

  updateIrQueue();
}
