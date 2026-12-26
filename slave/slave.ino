/*
 * ============================================================================
 * StageLight — Shadow Theater 3-Curtain RGB Lighting Controller
 * SLAVE FIRMWARE (NodeMCU V3 / ESP-12E / ESP8266) — With Dual-Mode OTA Support
 * ============================================================================
 * UNIFIED OTA SLAVE_ID SAFETY:
 *   - On first boot of a brand-new board, `DEFAULT_SLAVE_ID` (2 or 3) is saved
 *     into EEPROM with magic header 0x534C + XOR checksum.
 *   - On all future OTA updates using ONE unified `slave.bin`, each NodeMCU
 *     keeps its persisted EEPROM ID intact!
 *   - Need to change a board's ID later? Open Serial Monitor (115200) and send:
 *       SETID 2   or   SETID 3   (reboots with new persisted ID)
 *
 * IR Emitter:    D2 (GPIO 4) driving 2N2222 NPN low-side switch -> IR LED
 * Wi-Fi STA:     Connects to Master SoftAP "StageLight" / "12345678"
 * UDP Sync Port: 4210
 *   - Sends HB:<id>:<version> to 192.168.4.1:4210 every 2000ms
 *   - Receives CMD:<seq>:<mask>:<keyIdx> (deduplicated by seq)
 *   - Receives CFG:<boardId>:<familyIdx> (dynamic 0xFF / 0xF7 override)
 *   - Receives OTA:<seq>:<mask>:<url>    (deduplicated by seq, pulls .bin over HTTP)
 *   - Sends OTAST:<id>:<state>:<detail>  (DOWNLOADING / FLASHING / REBOOTING / ERROR)
 *
 * Required Arduino Libraries:
 *   1. IRremoteESP8266 (by David Conran / Crankshaft)
 *   (EEPROM, ESP8266WiFi, WiFiUdp, ESP8266HTTPClient, Updater are built-in!)
 * ============================================================================
 */

// ==================== FIRST-FLASH DEFAULT CONFIGURATION ====================
#define DEFAULT_SLAVE_ID       3 // Used ONLY if EEPROM is uninitialized (2 or 3)
#define DEFAULT_REMOTE_FAMILY  IR_FAMILY_F7   // IR_FAMILY_FF (0xFF) or IR_FAMILY_F7 (0xF7)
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

// EEPROM layout for persistent Slave ID across unified OTA flashes
static const uint16_t EEPROM_MAGIC   = 0x534C; // "SL"
static const uint8_t  EEPROM_VERSION = 1;
static const size_t   EEPROM_SIZE    = 16;

struct SlaveIdRecord {
  uint16_t magic;
  uint8_t  version;
  uint8_t  slaveId;
  uint8_t  checksum;
};

static const uint16_t SLAVE_IR_PIN = D2; // GPIO 4 on NodeMCU V3
static const uint8_t  IR_QUEUE_CAP = 24;
static const IPAddress MASTER_IP(192, 168, 4, 1);

IRsend  irsend(SLAVE_IR_PIN);
WiFiUDP udp;

// Active board identity loaded from EEPROM in setup()
static uint8_t  slaveId      = DEFAULT_SLAVE_ID;
static uint8_t  myBoardBit   = static_cast<uint8_t>(1U << (DEFAULT_SLAVE_ID - 1));
static IrFamily activeFamily = DEFAULT_REMOTE_FAMILY;

// Separate sequence deduplication for CMD and OTA packets
static bool     hasLastCmdSeq = false;
static uint32_t lastCmdSeq    = 0;
static bool     hasLastOtaSeq = false;
static uint32_t lastOtaSeq    = 0;

// Pending OTA trigger (handled cleanly in loop() outside UDP drain)
static bool          pendingOta        = false;
static char          pendingOtaUrl[OTA_URL_MAX_LEN] = { 0 };
static unsigned long pendingOtaStartAt = 0;

// Non-blocking IR transmit ring buffer (enforces 55ms guard gap, 0 repeats)
static uint32_t      irQueue[IR_QUEUE_CAP];
static uint8_t       irHead        = 0;
static uint8_t       irTail        = 0;
static uint8_t       irCount       = 0;
static unsigned long irLastSendMs  = 0;
static bool          irHasSentOnce = false;

// Heartbeat & Wi-Fi reconnection tracking
static unsigned long lastHbMs         = 0;
static bool          wasConnected     = false;
static unsigned long lastReconnectTry = 0;

// Serial CLI buffer for optional "SETID 2/3" helper
static char   serialLine[32];
static size_t serialLinePos = 0;

// ============================================================================
// EEPROM Persistent Slave ID
// ============================================================================
static uint8_t computeRecordChecksum(uint16_t magic, uint8_t ver, uint8_t id) {
  return static_cast<uint8_t>(((magic >> 8) & 0xFF) ^ (magic & 0xFF) ^ ver ^ id);
}

static void saveSlaveIdToEeprom(uint8_t id) {
  if (id < 2 || id > 3) return;
  SlaveIdRecord rec;
  rec.magic    = EEPROM_MAGIC;
  rec.version  = EEPROM_VERSION;
  rec.slaveId  = id;
  rec.checksum = computeRecordChecksum(rec.magic, rec.version, rec.slaveId);
  EEPROM.put(0, rec);
  EEPROM.commit();
}

static uint8_t loadOrInitSlaveId() {
  EEPROM.begin(EEPROM_SIZE);
  SlaveIdRecord rec;
  EEPROM.get(0, rec);

  const uint8_t expected = computeRecordChecksum(rec.magic, rec.version, rec.slaveId);
  if (rec.magic == EEPROM_MAGIC &&
      rec.version == EEPROM_VERSION &&
      (rec.slaveId == 2 || rec.slaveId == 3) &&
      rec.checksum == expected) {
    return rec.slaveId;
  }

  saveSlaveIdToEeprom(DEFAULT_SLAVE_ID);
  return DEFAULT_SLAVE_ID;
}

// ============================================================================
// Non-blocking Single-Shot NEC IR Transmission
// ============================================================================
static void transmitIrNow(uint32_t code, unsigned long now) {
  // Single clean NEC frame (0 repeats) to eliminate floodlight flicker
  irsend.sendNEC(code, IR_NEC_BITS, IR_NEC_REPEATS);
  irLastSendMs = now;
  irHasSentOnce = true;
}

static void enqueueIrKey(uint8_t keyIdx) {
  const uint32_t code = getIrCode(activeFamily, keyIdx);
  if (code == 0) return;

  const unsigned long now = millis();
  if (irCount == 0 && (!irHasSentOnce || (now - irLastSendMs) >= IR_GUARD_GAP_MS)) {
    transmitIrNow(code, now);
    return;
  }

  if (irCount >= IR_QUEUE_CAP) {
    irHead = (irHead + 1) % IR_QUEUE_CAP;
    irCount--;
  }

  irQueue[irTail] = code;
  irTail = (irTail + 1) % IR_QUEUE_CAP;
  irCount++;
}

static void updateIrQueue() {
  if (irCount == 0) return;
  const unsigned long now = millis();
  if (irHasSentOnce && (now - irLastSendMs) < IR_GUARD_GAP_MS) {
    return;
  }

  const uint32_t code = irQueue[irHead];
  irHead = (irHead + 1) % IR_QUEUE_CAP;
  irCount--;
  transmitIrNow(code, now);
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
  char pkt[32];
  snprintf(pkt, sizeof(pkt), "HB:%u:%s", static_cast<unsigned int>(slaveId), SLAVE_FW_VERSION);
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

      uint32_t seq = 0;
      uint8_t mask = 0;
      uint8_t keyIdx = 0;
      if (parseCmdPacket(buf, seq, mask, keyIdx)) {
        if (!hasLastCmdSeq || seq != lastCmdSeq) {
          hasLastCmdSeq = true;
          lastCmdSeq = seq;
          if (mask & myBoardBit) {
            enqueueIrKey(keyIdx);
            Serial.printf("[Slave #%u] CMD seq=%lu key=%u fam=%s\n",
                          static_cast<unsigned int>(slaveId),
                          static_cast<unsigned long>(seq),
                          static_cast<unsigned int>(keyIdx),
                          irFamilyToStr(activeFamily));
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
              Serial.printf("[Slave #%u] Updated IR family -> %s\n",
                            static_cast<unsigned int>(slaveId),
                            irFamilyToStr(activeFamily));
            }
          }
        }
      }
    }
    packetSize = udp.parsePacket();
  }
}

static void maintainWiFi() {
  const bool connected = (WiFi.status() == WL_CONNECTED);

  if (connected && !wasConnected) {
    wasConnected = true;
    udp.begin(STAGELIGHT_UDP_PORT);
    Serial.printf("[Slave #%u] Connected to %s, IP=%s (FW %s)\n",
                  static_cast<unsigned int>(slaveId),
                  STAGELIGHT_AP_SSID,
                  WiFi.localIP().toString().c_str(),
                  SLAVE_FW_VERSION);
    sendHeartbeat();
  } else if (!connected) {
    if (wasConnected) {
      wasConnected = false;
      Serial.printf("[Slave #%u] Wi-Fi disconnected, reconnecting...\n",
                    static_cast<unsigned int>(slaveId));
    }
    const unsigned long now = millis();
    if (now - lastReconnectTry >= 5000UL) {
      lastReconnectTry = now;
      WiFi.reconnect();
    }
  }
}

// Optional Serial helper: send "SETID 2" or "SETID 3" or "ID" at 115200 baud
static void pollSerialHelper() {
  while (Serial.available() > 0) {
    char c = static_cast<char>(Serial.read());
    if (c == '\r') continue;
    if (c == '\n') {
      serialLine[serialLinePos] = '\0';
      if (strncmp(serialLine, "SETID ", 6) == 0) {
        int newId = atoi(serialLine + 6);
        if (newId == 2 || newId == 3) {
          saveSlaveIdToEeprom(static_cast<uint8_t>(newId));
          Serial.printf("[Slave] Saved new EEPROM ID = %d. Rebooting...\n", newId);
          delay(200);
          ESP.restart();
        } else {
          Serial.println("[Slave] Invalid ID. Use SETID 2 or SETID 3.");
        }
      } else if (strcmp(serialLine, "ID") == 0) {
        Serial.printf("[Slave] Active EEPROM ID = %u | FW = %s\n",
                      static_cast<unsigned int>(slaveId), SLAVE_FW_VERSION);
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

  slaveId    = loadOrInitSlaveId();
  myBoardBit = boardIdToBit(slaveId);

  Serial.printf("\n[StageLight] Booting NodeMCU Slave #%u | FW %s | Default IR: %s\n",
                static_cast<unsigned int>(slaveId),
                SLAVE_FW_VERSION,
                irFamilyToStr(activeFamily));
  Serial.println("[StageLight] Tip: Send 'SETID 2' or 'SETID 3' via Serial to reassign EEPROM ID.");

  irsend.begin();

  // Disable Wi-Fi sleep for instant UDP packet reception
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  WiFi.setAutoReconnect(true);
  WiFi.begin(STAGELIGHT_AP_SSID, STAGELIGHT_AP_PASS, STAGELIGHT_AP_CHANNEL);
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
