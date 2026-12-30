#ifndef STAGELIGHT_PROTOCOL_H
#define STAGELIGHT_PROTOCOL_H

#include <Arduino.h>
#include <stdint.h>
#include <string.h>

// ============================================================================
// Firmware Versioning
// ============================================================================
#define FW_VERSION                "1.4.1"
#define MASTER_FW_VERSION         FW_VERSION
#define SLAVE_FW_VERSION          FW_VERSION
#define FW_VERSION_MAX_LEN        16
#define OTA_URL_MAX_LEN           160
#define OTA_STATE_MAX_LEN         16
#define OTA_DETAIL_MAX_LEN        64
#define ESP_IMAGE_MAGIC_BYTE      0xE9

// ============================================================================
// Network & Hardware Constants
// ============================================================================
#define STAGELIGHT_AP_SSID        "StageLight"
#define STAGELIGHT_AP_PASS        "12345678"
#define STAGELIGHT_AP_CHANNEL     1
#define STAGELIGHT_MASTER_IP_STR  "192.168.4.1"
#define STAGELIGHT_UDP_PORT       4210

#define BOARD_COUNT               3
#define SLOT_COUNT                3
#define BOARD_ID_MASTER           1
#define BOARD_ID_SLAVE_2          2
#define BOARD_ID_SLAVE_3          3

// Heartbeat & IR timing constants
// NOTE: An NEC 32-bit frame takes ~67.5ms to transmit; cooldowns are measured
// strictly AFTER irsend.sendNEC() finishes so receivers have full recovery time.
#define SLAVE_HB_INTERVAL_MS      1500UL
#define SLAVE_OFFLINE_TIMEOUT_MS  6000UL
#define IR_GUARD_GAP_MS           160UL  // Recovery gap after normal IR commands
#define IR_POST_ON_GAP_MS         140UL  // Tighter post-ON wake-up gap to minimize Red flash
#define IR_NEC_BITS               32
#define IR_NEC_REPEATS            0

// Per-cue lighting transition modes
enum TransitionMode : uint8_t {
  TRANS_INSTANT = 0,  // فوري
  TRANS_GLIDE   = 1,  // تدرج ألوان ناعم
  TRANS_DIP_DIM = 2   // تعتيم وتغيير ناعم
};

// Stage slot indices & bitmasks (Right / Center / Left)
enum StageSlot : uint8_t {
  SLOT_RIGHT  = 0,
  SLOT_CENTER = 1,
  SLOT_LEFT   = 2
};

// ============================================================================
// IR Remote Families & 24-Key Indices (0..23)
// ============================================================================
enum IrFamily : uint8_t {
  IR_FAMILY_FF = 0,  // Remote 1 (0xFF prefix)
  IR_FAMILY_F7 = 1   // Remote 2 (0xF7 prefix)
};

// Exact physical hardware defaults:
//   Master (Board #1) -> Remote 1 (0xFF)
//   Slave  (Board #2) -> Remote 1 (0xFF)
//   Slave  (Board #3) -> Remote 2 (0xF7)
inline IrFamily getDefaultBoardFamily(uint8_t boardId) {
  return (boardId == BOARD_ID_SLAVE_3) ? IR_FAMILY_F7 : IR_FAMILY_FF;
}

enum IrKeyIndex : uint8_t {
  KEY_BRIGHT_UP    = 0,
  KEY_BRIGHT_DOWN  = 1,
  KEY_OFF          = 2,
  KEY_ON           = 3,
  KEY_RED          = 4,
  KEY_GREEN        = 5,
  KEY_BLUE         = 6,
  KEY_WHITE        = 7,
  KEY_RED_ORANGE   = 8,
  KEY_LIGHT_GREEN  = 9,
  KEY_DARK_BLUE    = 10,
  KEY_FLASH        = 11,
  KEY_ORANGE       = 12,
  KEY_CYAN         = 13,
  KEY_PURPLE       = 14,
  KEY_STROBE       = 15,
  KEY_LIGHT_ORANGE = 16,
  KEY_TEAL         = 17,
  KEY_VIOLET       = 18,
  KEY_FADE         = 19,
  KEY_YELLOW       = 20,
  KEY_DARK_CYAN    = 21,
  KEY_PINK         = 22,
  KEY_SMOOTH       = 23,
  KEY_COUNT        = 24
};

// Special Timeline action ID & Custom Multi-Color Cycle limits
#define KEY_CUSTOM_CYCLE          250
#define MAX_CYCLE_COLORS          8
#define MIN_CYCLE_INTERVAL_MS     220U
#define MAX_CYCLE_INTERVAL_MS     10000U
#define DEFAULT_CYCLE_INTERVAL_MS 500U
#define MIN_MODE_SPEED_STEP_MS    180U

// Verified 24-Key NEC 32-bit IR Code Tables (Single Source of Truth: indices 0..23)
// Family A (0xFF — Remote 1)
static const uint32_t IR_TABLE_FF[KEY_COUNT] PROGMEM = {
  0xFF906FUL, // 0:  Bright+
  0xFFB847UL, // 1:  Bright-
  0xFFF807UL, // 2:  OFF
  0xFFB04FUL, // 3:  ON
  0xFF9867UL, // 4:  Red
  0xFFD827UL, // 5:  Green
  0xFF8877UL, // 6:  Blue
  0xFFA857UL, // 7:  White
  0xFFE817UL, // 8:  Red-Orange
  0xFF48B7UL, // 9:  LightGreen
  0xFF6897UL, // 10: DarkBlue
  0xFFB24DUL, // 11: FLASH
  0xFF02FDUL, // 12: Orange
  0xFF32CDUL, // 13: Cyan
  0xFF20DFUL, // 14: Purple
  0xFF00FFUL, // 15: STROBE
  0xFF50AFUL, // 16: LightOrange
  0xFF7887UL, // 17: Teal
  0xFF708FUL, // 18: Violet
  0xFF58A7UL, // 19: FADE
  0xFF38C7UL, // 20: Yellow
  0xFF28D7UL, // 21: DarkCyan
  0xFFF00FUL, // 22: Pink
  0xFF30CFUL  // 23: SMOOTH
};

// Family B (0xF7 — Remote 2)
static const uint32_t IR_TABLE_F7[KEY_COUNT] PROGMEM = {
  0xF700FFUL, // 0:  Bright+
  0xF7807FUL, // 1:  Bright-
  0xF740BFUL, // 2:  OFF
  0xF7C03FUL, // 3:  ON
  0xF720DFUL, // 4:  Red
  0xF7A05FUL, // 5:  Green
  0xF7609FUL, // 6:  Blue
  0xF7E01FUL, // 7:  White
  0xF710EFUL, // 8:  Red-Orange
  0xF7906FUL, // 9:  LightGreen
  0xF750AFUL, // 10: DarkBlue
  0xF7D02FUL, // 11: FLASH
  0xF730CFUL, // 12: Orange
  0xF7B04FUL, // 13: Cyan
  0xF7708FUL, // 14: Purple
  0xF7F00FUL, // 15: STROBE
  0xF708F7UL, // 16: LightOrange
  0xF78877UL, // 17: Teal
  0xF748B7UL, // 18: Violet
  0xF7C837UL, // 19: FADE
  0xF728D7UL, // 20: Yellow
  0xF7A857UL, // 21: DarkCyan
  0xF76897UL, // 22: Pink
  0xF7E817UL  // 23: SMOOTH
};

inline uint32_t getIrCode(IrFamily family, uint8_t keyIdx) {
  if (keyIdx >= KEY_COUNT) return 0;
  if (family == IR_FAMILY_F7) {
    return pgm_read_dword(&IR_TABLE_F7[keyIdx]);
  }
  return pgm_read_dword(&IR_TABLE_FF[keyIdx]);
}

inline const char* irFamilyToStr(IrFamily family) {
  return (family == IR_FAMILY_F7) ? "F7" : "FF";
}

inline IrFamily irFamilyFromStr(const char* str) {
  if (str && (str[0] == 'F' || str[0] == 'f') && str[1] == '7') {
    return IR_FAMILY_F7;
  }
  return IR_FAMILY_FF;
}

inline bool isColorKey(uint8_t keyIdx) {
  switch (keyIdx) {
    case KEY_RED:
    case KEY_GREEN:
    case KEY_BLUE:
    case KEY_WHITE:
    case KEY_RED_ORANGE:
    case KEY_LIGHT_GREEN:
    case KEY_DARK_BLUE:
    case KEY_ORANGE:
    case KEY_CYAN:
    case KEY_PURPLE:
    case KEY_LIGHT_ORANGE:
    case KEY_TEAL:
    case KEY_VIOLET:
    case KEY_YELLOW:
    case KEY_DARK_CYAN:
    case KEY_PINK:
      return true;
    default:
      return false;
  }
}

inline bool isModeKey(uint8_t keyIdx) {
  return (keyIdx == KEY_FLASH ||
          keyIdx == KEY_STROBE ||
          keyIdx == KEY_FADE ||
          keyIdx == KEY_SMOOTH);
}

// 15-color circular Hue Wheel (exact 0..23 protocol key indices)
static const uint8_t HUE_WHEEL_LEN = 15;
static const uint8_t HUE_WHEEL[HUE_WHEEL_LEN] = {
  KEY_RED,          // 4
  KEY_RED_ORANGE,   // 8
  KEY_ORANGE,       // 12
  KEY_LIGHT_ORANGE, // 16
  KEY_YELLOW,       // 20
  KEY_LIGHT_GREEN,  // 9
  KEY_GREEN,        // 5
  KEY_TEAL,         // 17
  KEY_CYAN,         // 13
  KEY_DARK_CYAN,    // 21
  KEY_BLUE,         // 6
  KEY_DARK_BLUE,    // 10
  KEY_PURPLE,       // 14
  KEY_VIOLET,       // 18
  KEY_PINK          // 22
};

inline int8_t hueWheelIndex(uint8_t keyIdx) {
  for (uint8_t i = 0; i < HUE_WHEEL_LEN; i++) {
    if (HUE_WHEEL[i] == keyIdx) return static_cast<int8_t>(i);
  }
  return -1;
}

inline uint8_t boardIdToBit(uint8_t boardId) {
  if (boardId < 1 || boardId > BOARD_COUNT) return 0;
  return static_cast<uint8_t>(1U << (boardId - 1));
}

// ============================================================================
// UDP Packet Formats (Port 4210)
//   Slave  -> Master:  HB:<boardId>[:<version>[:<familyIdx>]]
//   Master -> Slave:   CMD:<seq>:<boardMask>:<keyIdx>
//   Master -> Slave:   CFG:<boardId>:<familyIdx>          (0=FF, 1=F7)
//   Master -> Slave:   OTA:<seq>:<boardMask>:<url>
//   Slave  -> Master:  OTAST:<boardId>:<state>:<detail>
// ============================================================================
inline bool parseCmdPacket(const char* packet, uint32_t& outSeq, uint8_t& outMask, uint8_t& outKeyIdx) {
  if (!packet || strncmp(packet, "CMD:", 4) != 0) return false;
  unsigned long seqVal = 0;
  unsigned int maskVal = 0;
  unsigned int keyVal = 0;
  if (sscanf(packet + 4, "%lu:%u:%u", &seqVal, &maskVal, &keyVal) != 3) {
    return false;
  }
  if (maskVal > 0x07 || keyVal >= KEY_COUNT) return false;
  outSeq = static_cast<uint32_t>(seqVal);
  outMask = static_cast<uint8_t>(maskVal);
  outKeyIdx = static_cast<uint8_t>(keyVal);
  return true;
}

// Backward-compatible heartbeat parser:
// Accepts "HB:<id>", "HB:<id>:<version>", and "HB:<id>:<version>:<familyIdx>".
// outFamilyIdx is set to 0 (FF), 1 (F7), or -1 if omitted/invalid.
inline bool parseHeartbeatPacket(const char* packet,
                                 uint8_t& outBoardId,
                                 char* outVersion = nullptr,
                                 size_t versionBufSize = 0,
                                 int8_t* outFamilyIdx = nullptr) {
  if (!packet || strncmp(packet, "HB:", 3) != 0) return false;
  const char* p = packet + 3;
  char* endPtr = nullptr;
  unsigned long idVal = strtoul(p, &endPtr, 10);
  if (endPtr == p || idVal < 1 || idVal > BOARD_COUNT) return false;

  outBoardId = static_cast<uint8_t>(idVal);
  if (outVersion && versionBufSize > 0) outVersion[0] = '\0';
  if (outFamilyIdx) *outFamilyIdx = -1;

  if (*endPtr == ':' && endPtr[1] != '\0') {
    const char* verStart = endPtr + 1;
    const char* nextColon = strchr(verStart, ':');
    size_t verLen = nextColon ? static_cast<size_t>(nextColon - verStart) : strlen(verStart);

    if (outVersion && versionBufSize > 0) {
      if (verLen >= versionBufSize) verLen = versionBufSize - 1;
      memcpy(outVersion, verStart, verLen);
      outVersion[verLen] = '\0';
      size_t len = strlen(outVersion);
      while (len > 0 && (outVersion[len - 1] == '\r' || outVersion[len - 1] == '\n' || outVersion[len - 1] == ' ')) {
        outVersion[--len] = '\0';
      }
    }

    if (nextColon && nextColon[1] != '\0' && outFamilyIdx) {
      char* famEnd = nullptr;
      unsigned long famVal = strtoul(nextColon + 1, &famEnd, 10);
      if (famEnd != (nextColon + 1) && famVal <= 1) {
        *outFamilyIdx = static_cast<int8_t>(famVal);
      }
    }
  }
  return true;
}

inline bool parseConfigPacket(const char* packet, uint8_t& outBoardId, IrFamily& outFamily) {
  if (!packet || strncmp(packet, "CFG:", 4) != 0) return false;
  unsigned int idVal = 0;
  unsigned int famVal = 0;
  if (sscanf(packet + 4, "%u:%u", &idVal, &famVal) != 2) return false;
  if (idVal < 1 || idVal > BOARD_COUNT || famVal > 1) return false;
  outBoardId = static_cast<uint8_t>(idVal);
  outFamily = (famVal == 1) ? IR_FAMILY_F7 : IR_FAMILY_FF;
  return true;
}

// Parses "OTA:<seq>:<mask>:<url>" preserving colons inside http:// URLs
inline bool parseOtaPacket(const char* packet,
                           uint32_t& outSeq,
                           uint8_t& outMask,
                           char* outUrl,
                           size_t urlBufSize) {
  if (!packet || strncmp(packet, "OTA:", 4) != 0 || !outUrl || urlBufSize < 8) return false;
  const char* p = packet + 4;
  char* end1 = nullptr;
  unsigned long seqVal = strtoul(p, &end1, 10);
  if (end1 == p || *end1 != ':') return false;

  char* end2 = nullptr;
  unsigned long maskVal = strtoul(end1 + 1, &end2, 10);
  if (end2 == (end1 + 1) || *end2 != ':' || maskVal > 0x07) return false;

  const char* urlStart = end2 + 1;
  if (strncmp(urlStart, "http://", 7) != 0 && strncmp(urlStart, "https://", 8) != 0) {
    return false;
  }

  outSeq = static_cast<uint32_t>(seqVal);
  outMask = static_cast<uint8_t>(maskVal);
  strncpy(outUrl, urlStart, urlBufSize - 1);
  outUrl[urlBufSize - 1] = '\0';
  size_t len = strlen(outUrl);
  while (len > 0 && (outUrl[len - 1] == '\r' || outUrl[len - 1] == '\n' || outUrl[len - 1] == ' ')) {
    outUrl[--len] = '\0';
  }
  return outUrl[0] != '\0';
}

// Parses "OTAST:<boardId>:<state>:<detail>"
inline bool parseOtaStatusPacket(const char* packet,
                                 uint8_t& outBoardId,
                                 char* outState,
                                 size_t stateBufSize,
                                 char* outDetail,
                                 size_t detailBufSize) {
  if (!packet || strncmp(packet, "OTAST:", 6) != 0) return false;
  const char* p = packet + 6;
  char* end1 = nullptr;
  unsigned long idVal = strtoul(p, &end1, 10);
  if (end1 == p || *end1 != ':' || idVal < 1 || idVal > BOARD_COUNT) return false;

  const char* stateStart = end1 + 1;
  const char* colon2 = strchr(stateStart, ':');
  if (!colon2 || colon2 == stateStart) return false;

  outBoardId = static_cast<uint8_t>(idVal);

  if (outState && stateBufSize > 0) {
    size_t sLen = static_cast<size_t>(colon2 - stateStart);
    if (sLen >= stateBufSize) sLen = stateBufSize - 1;
    memcpy(outState, stateStart, sLen);
    outState[sLen] = '\0';
  }

  if (outDetail && detailBufSize > 0) {
    strncpy(outDetail, colon2 + 1, detailBufSize - 1);
    outDetail[detailBufSize - 1] = '\0';
    size_t dLen = strlen(outDetail);
    while (dLen > 0 && (outDetail[dLen - 1] == '\r' || outDetail[dLen - 1] == '\n')) {
      outDetail[--dLen] = '\0';
    }
  }
  return true;
}

// Simple semantic version comparison: returns >0 if remote > current, 0 if equal, <0 if older
inline int compareSemVer(const char* remote, const char* current) {
  if (!remote || !current) return 0;
  if (remote[0] == 'v' || remote[0] == 'V') remote++;
  if (current[0] == 'v' || current[0] == 'V') current++;

  int rMaj = 0, rMin = 0, rPat = 0;
  int cMaj = 0, cMin = 0, cPat = 0;
  sscanf(remote, "%d.%d.%d", &rMaj, &rMin, &rPat);
  sscanf(current, "%d.%d.%d", &cMaj, &cMin, &cPat);

  if (rMaj != cMaj) return (rMaj > cMaj) ? 1 : -1;
  if (rMin != cMin) return (rMin > cMin) ? 1 : -1;
  if (rPat != cPat) return (rPat > cPat) ? 1 : -1;
  return 0;
}

#endif // STAGELIGHT_PROTOCOL_H
