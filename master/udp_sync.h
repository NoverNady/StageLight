#ifndef STAGELIGHT_UDP_SYNC_H
#define STAGELIGHT_UDP_SYNC_H

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <string.h>
#include "protocol.h"

struct SlaveNodeInfo {
  IPAddress ip;
  bool hasIp;
  unsigned long lastHeartbeatMs;
  bool wasOnline;
  char fwVersion[FW_VERSION_MAX_LEN];
  int8_t reportedFamily;        // -1 = unknown/not reported, 0 = FF, 1 = F7
  char otaState[OTA_STATE_MAX_LEN];
  char otaDetail[OTA_DETAIL_MAX_LEN];
  unsigned long otaUpdatedMs;
  bool otaPendingReboot;
  unsigned long otaRebootAtMs;
};

// Manages Master-to-Slave UDP command fanout, heartbeat + version + family
// self-healing sync, unicast IP caching (with broadcast fallback), and OTA status.
class UdpSyncManager {
public:
  UdpSyncManager()
    : _seq(0),
      _otaSeq(0),
      _broadcastIp(192, 168, 4, 255) {
    for (uint8_t i = 0; i < BOARD_COUNT; i++) {
      const uint8_t boardId = i + 1;
      _slaves[i].ip = IPAddress(0, 0, 0, 0);
      _slaves[i].hasIp = false;
      _slaves[i].lastHeartbeatMs = 0;
      _slaves[i].wasOnline = false;
      strncpy(_slaves[i].fwVersion, (i == 0) ? MASTER_FW_VERSION : "?", FW_VERSION_MAX_LEN - 1);
      _slaves[i].fwVersion[FW_VERSION_MAX_LEN - 1] = '\0';
      _boardFamilies[i] = getDefaultBoardFamily(boardId);
      _slaves[i].reportedFamily = (i == 0) ? static_cast<int8_t>(_boardFamilies[0]) : -1;
      strncpy(_slaves[i].otaState, "IDLE", OTA_STATE_MAX_LEN - 1);
      _slaves[i].otaState[OTA_STATE_MAX_LEN - 1] = '\0';
      _slaves[i].otaDetail[0] = '\0';
      _slaves[i].otaUpdatedMs = 0;
      _slaves[i].otaPendingReboot = false;
      _slaves[i].otaRebootAtMs = 0;
    }
  }

  bool begin(uint16_t port = STAGELIGHT_UDP_PORT) {
    return _udp.begin(port) != 0;
  }

  void setBoardFamily(uint8_t boardId, IrFamily family, bool pushToSlave = true) {
    if (boardId < 1 || boardId > BOARD_COUNT) return;
    _boardFamilies[boardId - 1] = family;
    if (boardId == BOARD_ID_MASTER) {
      _slaves[0].reportedFamily = static_cast<int8_t>(family);
    } else if (pushToSlave) {
      pushFamilyConfig(boardId);
    }
  }

  IrFamily getBoardFamily(uint8_t boardId) const {
    if (boardId < 1 || boardId > BOARD_COUNT) return IR_FAMILY_FF;
    return _boardFamilies[boardId - 1];
  }

  // Returns -1 if unknown/unreported, 0 for FF, 1 for F7
  int8_t getBoardReportedFamily(uint8_t boardId) const {
    if (boardId == BOARD_ID_MASTER) return static_cast<int8_t>(_boardFamilies[0]);
    if (boardId < 2 || boardId > BOARD_COUNT) return -1;
    return _slaves[boardId - 1].reportedFamily;
  }

  const char* getBoardReportedFamilyStr(uint8_t boardId) const {
    int8_t rf = getBoardReportedFamily(boardId);
    if (rf == 0) return "FF";
    if (rf == 1) return "F7";
    return "";
  }

  bool isBoardFamilySynced(uint8_t boardId) const {
    if (boardId == BOARD_ID_MASTER) return true;
    if (boardId < 2 || boardId > BOARD_COUNT) return false;
    const int8_t rf = _slaves[boardId - 1].reportedFamily;
    return (rf >= 0) && (rf == static_cast<int8_t>(_boardFamilies[boardId - 1]));
  }

  // Processes one received UDP packet payload (also directly unit-testable!).
  void processPacketPayload(const char* buf, const IPAddress& remoteIp, unsigned long now) {
    uint8_t boardId = 0;
    char ver[FW_VERSION_MAX_LEN] = { 0 };
    int8_t reportedFam = -1;

    if (parseHeartbeatPacket(buf, boardId, ver, sizeof(ver), &reportedFam) &&
        boardId >= 2 && boardId <= BOARD_COUNT) {
      SlaveNodeInfo& node = _slaves[boardId - 1];
      const bool newlyOnline = !isBoardOnline(boardId);
      const bool ipChanged = !node.hasIp || (node.ip != remoteIp);
      node.ip = remoteIp;
      node.hasIp = true;
      node.lastHeartbeatMs = now;
      node.wasOnline = true;
      node.reportedFamily = reportedFam;

      if (ver[0] != '\0') {
        strncpy(node.fwVersion, ver, FW_VERSION_MAX_LEN - 1);
        node.fwVersion[FW_VERSION_MAX_LEN - 1] = '\0';
      }

      // If this slave was rebooting from OTA and is now back online, mark DONE
      if (node.otaPendingReboot && (now - node.otaRebootAtMs) >= 2500UL) {
        node.otaPendingReboot = false;
        setBoardOtaStatus(boardId, "DONE", "تم التحديث وإعادة الاتصال");
      }

      // Acknowledge heartbeat so Slave's dead-link watchdog knows Master is alive
      sendUdpPacket(remoteIp, "HBOK");

      // Self-healing remote family sync:
      // Compare slave's reported family on EVERY heartbeat against expected config.
      // Re-push CFG immediately whenever missing (-1) or mismatched, or on reconnect.
      const int8_t expectedFam = static_cast<int8_t>(_boardFamilies[boardId - 1]);
      if (reportedFam != expectedFam || newlyOnline || ipChanged) {
        if (reportedFam != expectedFam) {
          Serial.printf("[SYNC] Board #%u family mismatch (reported=%d, expected=%d) -> pushing CFG\n",
                        static_cast<unsigned int>(boardId),
                        static_cast<int>(reportedFam),
                        static_cast<int>(expectedFam));
        }
        pushFamilyConfig(boardId);
      }
      return;
    }

    char otaState[OTA_STATE_MAX_LEN] = { 0 };
    char otaDetail[OTA_DETAIL_MAX_LEN] = { 0 };
    if (parseOtaStatusPacket(buf, boardId, otaState, sizeof(otaState),
                             otaDetail, sizeof(otaDetail)) &&
        boardId >= 2 && boardId <= BOARD_COUNT) {
      SlaveNodeInfo& node = _slaves[boardId - 1];
      node.ip = remoteIp;
      node.hasIp = true;
      node.lastHeartbeatMs = now;
      node.wasOnline = true;
      setBoardOtaStatus(boardId, otaState, otaDetail);
      if (strcmp(otaState, "REBOOTING") == 0) {
        node.otaPendingReboot = true;
        node.otaRebootAtMs = now;
      } else if (strcmp(otaState, "ERROR") == 0) {
        node.otaPendingReboot = false;
      }
    }
  }

  // Call every loop() iteration to process incoming slave heartbeats & OTA statuses.
  void update() {
    int packetSize = _udp.parsePacket();
    while (packetSize > 0) {
      char buf[160];
      int len = _udp.read(buf, sizeof(buf) - 1);
      if (len > 0) {
        buf[len] = '\0';
        processPacketPayload(buf, _udp.remoteIP(), millis());
      }
      packetSize = _udp.parsePacket();
    }
  }

  // Sends CMD:<seq>:<boardMask>:<keyIdx> to all targeted slave boards.
  uint32_t sendCommand(uint8_t boardMask, uint8_t keyIdx) {
    const uint8_t slaveMask = boardMask & 0x06; // Bits 1 & 2 (Boards 2 & 3)
    if (slaveMask == 0 || keyIdx >= KEY_COUNT) {
      return _seq;
    }

    _seq++;
    if (_seq == 0) _seq = 1;

    char packet[40];
    snprintf(packet, sizeof(packet), "CMD:%lu:%u:%u",
             static_cast<unsigned long>(_seq),
             static_cast<unsigned int>(boardMask),
             static_cast<unsigned int>(keyIdx));

    dispatchToSlaves(slaveMask, packet);
    return _seq;
  }

  // Sends OTA:<seq>:<slaveMask>:<url> to targeted slaves with deduplicated sequence.
  uint32_t sendOtaCommand(uint8_t slaveMask, const char* url) {
    slaveMask &= 0x06;
    if (slaveMask == 0 || !url || url[0] == '\0') return _otaSeq;

    _otaSeq++;
    if (_otaSeq == 0) _otaSeq = 1;

    for (uint8_t boardId = 2; boardId <= BOARD_COUNT; boardId++) {
      if (slaveMask & boardIdToBit(boardId)) {
        _slaves[boardId - 1].otaPendingReboot = false;
        setBoardOtaStatus(boardId, "TRIGGERED", "بانتظار استجابة اللوحة...");
      }
    }

    char packet[OTA_URL_MAX_LEN + 32];
    snprintf(packet, sizeof(packet), "OTA:%lu:%u:%s",
             static_cast<unsigned long>(_otaSeq),
             static_cast<unsigned int>(slaveMask),
             url);

    dispatchToSlaves(slaveMask, packet);
    return _otaSeq;
  }

  // Sends CFG:<boardId>:<familyIdx> to a specific slave (or broadcast fallback).
  void pushFamilyConfig(uint8_t boardId) {
    if (boardId < 2 || boardId > BOARD_COUNT) return;
    char packet[24];
    snprintf(packet, sizeof(packet), "CFG:%u:%u",
             static_cast<unsigned int>(boardId),
             static_cast<unsigned int>(_boardFamilies[boardId - 1]));

    const SlaveNodeInfo& node = _slaves[boardId - 1];
    if (node.hasIp && isBoardOnline(boardId)) {
      sendUdpPacket(node.ip, packet);
    } else {
      sendUdpPacket(_broadcastIp, packet);
    }
  }

  void pushAllSlaveConfigs() {
    for (uint8_t boardId = 2; boardId <= BOARD_COUNT; boardId++) {
      pushFamilyConfig(boardId);
    }
  }

  void setBoardOtaStatus(uint8_t boardId, const char* state, const char* detail) {
    if (boardId < 1 || boardId > BOARD_COUNT) return;
    SlaveNodeInfo& node = _slaves[boardId - 1];
    strncpy(node.otaState, state ? state : "IDLE", OTA_STATE_MAX_LEN - 1);
    node.otaState[OTA_STATE_MAX_LEN - 1] = '\0';
    strncpy(node.otaDetail, detail ? detail : "", OTA_DETAIL_MAX_LEN - 1);
    node.otaDetail[OTA_DETAIL_MAX_LEN - 1] = '\0';
    node.otaUpdatedMs = millis();
  }

  bool isBoardOnline(uint8_t boardId) const {
    if (boardId == BOARD_ID_MASTER) return true;
    if (boardId < 2 || boardId > BOARD_COUNT) return false;

    const SlaveNodeInfo& node = _slaves[boardId - 1];
    if (!node.hasIp || !node.wasOnline) return false;
    return (millis() - node.lastHeartbeatMs) <= SLAVE_OFFLINE_TIMEOUT_MS;
  }

  unsigned long getLastHeartbeatMs(uint8_t boardId) const {
    if (boardId == BOARD_ID_MASTER) return millis();
    if (boardId < 2 || boardId > BOARD_COUNT) return 0;
    return _slaves[boardId - 1].lastHeartbeatMs;
  }

  unsigned long getLastSeenAgoMs(uint8_t boardId) const {
    if (boardId == BOARD_ID_MASTER) return 0;
    if (boardId < 2 || boardId > BOARD_COUNT) return 999999UL;
    const SlaveNodeInfo& node = _slaves[boardId - 1];
    if (!node.hasIp || !node.wasOnline) return 999999UL;
    return millis() - node.lastHeartbeatMs;
  }

  String getBoardIpString(uint8_t boardId) const {
    if (boardId == BOARD_ID_MASTER) return WiFi.softAPIP().toString();
    if (boardId < 2 || boardId > BOARD_COUNT) return "";
    const SlaveNodeInfo& node = _slaves[boardId - 1];
    if (!node.hasIp) return "";
    return node.ip.toString();
  }

  const char* getBoardVersion(uint8_t boardId) const {
    if (boardId == BOARD_ID_MASTER) return MASTER_FW_VERSION;
    if (boardId < 2 || boardId > BOARD_COUNT) return "?";
    return _slaves[boardId - 1].fwVersion;
  }

  const char* getBoardOtaState(uint8_t boardId) const {
    if (boardId < 1 || boardId > BOARD_COUNT) return "IDLE";
    return _slaves[boardId - 1].otaState;
  }

  const char* getBoardOtaDetail(uint8_t boardId) const {
    if (boardId < 1 || boardId > BOARD_COUNT) return "";
    return _slaves[boardId - 1].otaDetail;
  }

private:
  void dispatchToSlaves(uint8_t slaveMask, const char* packet) {
    bool needBroadcast = false;
    for (uint8_t boardId = 2; boardId <= BOARD_COUNT; boardId++) {
      if ((slaveMask & boardIdToBit(boardId)) == 0) continue;

      const SlaveNodeInfo& node = _slaves[boardId - 1];
      if (node.hasIp && isBoardOnline(boardId)) {
        sendUdpPacket(node.ip, packet);
      } else {
        needBroadcast = true;
      }
    }

    if (needBroadcast) {
      sendUdpPacket(_broadcastIp, packet);
    }
  }

  void sendUdpPacket(const IPAddress& targetIp, const char* payload) {
    _udp.beginPacket(targetIp, STAGELIGHT_UDP_PORT);
    _udp.write(reinterpret_cast<const uint8_t*>(payload), strlen(payload));
    _udp.endPacket();
  }

  WiFiUDP _udp;
  uint32_t _seq;
  uint32_t _otaSeq;
  IPAddress _broadcastIp;
  SlaveNodeInfo _slaves[BOARD_COUNT];
  IrFamily _boardFamilies[BOARD_COUNT];
};

#endif // STAGELIGHT_UDP_SYNC_H
