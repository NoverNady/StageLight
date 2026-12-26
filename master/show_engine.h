#ifndef STAGELIGHT_SHOW_ENGINE_H
#define STAGELIGHT_SHOW_ENGINE_H

#include <Arduino.h>
#include <Preferences.h>
#include <string.h>
#include "protocol.h"
#include "ir_controller.h"
#include "udp_sync.h"

#define MAX_SHOW_CUES         100
#define CUE_LABEL_BYTES       64
#define CUES_PER_NVS_CHUNK    20
#define NVS_CHUNK_COUNT       5   // 5 * 20 = 100 cues

enum PlaybackState : uint8_t {
  PLAYBACK_IDLE    = 0,
  PLAYBACK_RUNNING = 1,
  PLAYBACK_PAUSED  = 2
};

struct ShowCue {
  uint32_t timeMs;
  uint8_t mask;               // Stage slot mask: bit0=Right, bit1=Center, bit2=Left
  uint8_t keyIdx;             // 0..23
  uint8_t reserved[2];
  char label[CUE_LABEL_BYTES];
};

struct CurtainState {
  bool power;
  int8_t colorKey;            // Last static color key (default KEY_WHITE)
  int8_t modeKey;             // Active dynamic mode key (FLASH/STROBE/FADE/SMOOTH) or -1
  uint8_t lastKey;            // Most recent key sent to this curtain
};

struct StageConfig {
  uint8_t slotToBoard[SLOT_COUNT];    // slotToBoard[SLOT_RIGHT/CENTER/LEFT] -> boardId 1..3
  IrFamily boardFamily[BOARD_COUNT];  // boardFamily[boardId - 1] -> FF/F7
  bool autoOnBeforeColor;
};

// Non-blocking onboard show timeline engine, stage state tracker, board
// identify blinker, and ESP32 NVS Flash persistence manager.
class ShowEngine {
public:
  ShowEngine(IrController& ir, UdpSyncManager& udp)
    : _ir(ir),
      _udp(udp),
      _cueCount(0),
      _playback(PLAYBACK_IDLE),
      _runStartedMillis(0),
      _baseElapsedMs(0),
      _nextCueIdx(0),
      _idActive(false),
      _idBoardId(0),
      _idStep(0),
      _idNextStepMs(0) {
    // Default mapping: Right -> Board 1, Center -> Board 2, Left -> Board 3
    _config.slotToBoard[SLOT_RIGHT]  = BOARD_ID_MASTER;
    _config.slotToBoard[SLOT_CENTER] = BOARD_ID_SLAVE_2;
    _config.slotToBoard[SLOT_LEFT]   = BOARD_ID_SLAVE_3;
    // Exact hardware defaults: Board #1 = 0xFF, Board #2 = 0xFF, Board #3 = 0xF7
    _config.boardFamily[0] = getDefaultBoardFamily(BOARD_ID_MASTER);
    _config.boardFamily[1] = getDefaultBoardFamily(BOARD_ID_SLAVE_2);
    _config.boardFamily[2] = getDefaultBoardFamily(BOARD_ID_SLAVE_3);
    _config.autoOnBeforeColor = true;

    resetCurtainStates();
  }

  void begin() {
    loadConfigFromFlash();
    loadCuesFromFlash();
    applyFamiliesToUdp(false);
  }

  // Call every loop() iteration — handles timeline firing and identify blinks.
  void update() {
    updateIdentifySequence();

    if (_playback != PLAYBACK_RUNNING) {
      return;
    }

    const uint32_t elapsed = getElapsedMs();
    while (_nextCueIdx < _cueCount && _cues[_nextCueIdx].timeMs <= elapsed) {
      // Group all cues sharing the exact same timestamp into one batch
      const uint32_t batchTime = _cues[_nextCueIdx].timeMs;
      uint16_t batchEnd = _nextCueIdx + 1;
      while (batchEnd < _cueCount && _cues[batchEnd].timeMs == batchTime) {
        batchEnd++;
      }
      fireTimestampBatch(_nextCueIdx, batchEnd, batchTime);
      _nextCueIdx = batchEnd;
    }
  }

  // --------------------------------------------------------------------------
  // Single Conversion Helper: Stage Slot Mask (R/C/L) -> Physical Board Mask
  // --------------------------------------------------------------------------
  uint8_t slotMaskToBoardMask(uint8_t slotMask) const {
    uint8_t boardMask = 0;
    for (uint8_t s = 0; s < SLOT_COUNT; s++) {
      if (slotMask & (1U << s)) {
        boardMask |= boardIdToBit(_config.slotToBoard[s]);
      }
    }
    return boardMask;
  }

  // --------------------------------------------------------------------------
  // Live & Cue Command Dispatch
  // --------------------------------------------------------------------------
  bool dispatchSlotCommand(uint8_t slotMask, uint8_t keyIdx, bool allowAutoOn = true, uint32_t cueTimeMs = 0) {
    slotMask &= 0x07;
    if (slotMask == 0 || keyIdx >= KEY_COUNT) return false;

    // Never inject Auto-ON for explicit ON/OFF or non-color/mode keys
    if (allowAutoOn &&
        _config.autoOnBeforeColor &&
        keyIdx != KEY_ON &&
        keyIdx != KEY_OFF &&
        (isColorKey(keyIdx) || isModeKey(keyIdx))) {
      uint8_t offMask = 0;
      for (uint8_t s = 0; s < SLOT_COUNT; s++) {
        if ((slotMask & (1U << s)) && !_curtains[s].power) {
          offMask |= (1U << s);
        }
      }
      if (offMask != 0) {
        // Enqueue ON first (IrController & Slaves enforce 260ms post-ON recovery gap)
        dispatchSlotCommandRaw(offMask, KEY_ON, cueTimeMs);
      }
    }

    dispatchSlotCommandRaw(slotMask, keyIdx, cueTimeMs);
    return true;
  }

  // Direct hardware dispatch to a physical board ID (used for Identify blink)
  void dispatchBoardDirect(uint8_t boardId, uint8_t keyIdx) {
    if (boardId < 1 || boardId > BOARD_COUNT || keyIdx >= KEY_COUNT) return;
    const uint8_t boardMask = boardIdToBit(boardId);
    if (boardId == BOARD_ID_MASTER) {
      _ir.enqueueKey(_config.boardFamily[0], keyIdx);
    } else {
      _udp.sendCommand(boardMask, keyIdx);
    }
  }

  // Starts a non-blocking visual flash sequence on a physical board to verify wiring
  bool triggerIdentify(uint8_t boardId) {
    if (boardId < 1 || boardId > BOARD_COUNT) return false;
    _idActive = true;
    _idBoardId = boardId;
    _idStep = 0;
    _idNextStepMs = millis();
    return true;
  }

  // --------------------------------------------------------------------------
  // Show Playback Controls
  // --------------------------------------------------------------------------
  void startShow(uint32_t fromMs = 0) {
    _baseElapsedMs = fromMs;
    _runStartedMillis = millis();
    _playback = PLAYBACK_RUNNING;
    _nextCueIdx = findFirstCueAtOrAfter(fromMs);
  }

  void pauseShow() {
    if (_playback != PLAYBACK_RUNNING) return;
    _baseElapsedMs = getElapsedMs();
    _playback = PLAYBACK_PAUSED;
  }

  void resumeShow() {
    if (_playback != PLAYBACK_PAUSED) return;
    _runStartedMillis = millis();
    _playback = PLAYBACK_RUNNING;
  }

  void stopShow(bool blackout = false) {
    _playback = PLAYBACK_IDLE;
    _baseElapsedMs = 0;
    _runStartedMillis = millis();
    _nextCueIdx = 0;
    if (blackout) {
      dispatchSlotCommand(0x07, KEY_OFF, false, 0);
    }
  }

  void seekShow(uint32_t targetMs, bool autoStart = false) {
    _baseElapsedMs = targetMs;
    _nextCueIdx = findFirstCueAtOrAfter(targetMs);
    if (autoStart || _playback == PLAYBACK_RUNNING) {
      _runStartedMillis = millis();
      _playback = PLAYBACK_RUNNING;
    } else {
      _playback = PLAYBACK_PAUSED;
    }
  }

  // --------------------------------------------------------------------------
  // Cue List Management & Flash Persistence
  // --------------------------------------------------------------------------
  void clearCues() {
    _cueCount = 0;
    _nextCueIdx = 0;
  }

  bool setCues(const ShowCue* incoming, uint16_t count, bool persist = true) {
    if (count > MAX_SHOW_CUES) count = MAX_SHOW_CUES;
    _cueCount = count;
    for (uint16_t i = 0; i < count; i++) {
      _cues[i] = incoming[i];
      _cues[i].mask &= 0x07;
      if (_cues[i].keyIdx >= KEY_COUNT) _cues[i].keyIdx = KEY_WHITE;
      _cues[i].label[CUE_LABEL_BYTES - 1] = '\0';
    }
    sortCuesStable();

    if (_playback == PLAYBACK_IDLE) {
      _nextCueIdx = 0;
    } else {
      _nextCueIdx = findFirstCueAtOrAfter(getElapsedMs());
    }

    if (persist) {
      return saveCuesToFlash();
    }
    return true;
  }

  bool saveCuesToFlash() {
    Preferences prefs;
    if (!prefs.begin("stagelight", false)) {
      return false;
    }

    prefs.putUShort("cue_cnt", _cueCount);
    for (uint8_t chunk = 0; chunk < NVS_CHUNK_COUNT; chunk++) {
      char keyName[12];
      snprintf(keyName, sizeof(keyName), "cues_%u", static_cast<unsigned int>(chunk));

      const uint16_t startIdx = static_cast<uint16_t>(chunk) * CUES_PER_NVS_CHUNK;
      if (startIdx < _cueCount) {
        uint16_t items = _cueCount - startIdx;
        if (items > CUES_PER_NVS_CHUNK) items = CUES_PER_NVS_CHUNK;
        prefs.putBytes(keyName, &_cues[startIdx], items * sizeof(ShowCue));
      } else {
        prefs.remove(keyName);
      }
    }

    prefs.end();
    return true;
  }

  bool updateConfig(const uint8_t slotToBoard[SLOT_COUNT],
                    const IrFamily families[BOARD_COUNT],
                    bool autoOnBeforeColor) {
    // Validate that slotToBoard is a valid permutation of {1, 2, 3}
    uint8_t seenMask = 0;
    for (uint8_t s = 0; s < SLOT_COUNT; s++) {
      if (slotToBoard[s] < 1 || slotToBoard[s] > BOARD_COUNT) return false;
      seenMask |= boardIdToBit(slotToBoard[s]);
    }
    if (seenMask != 0x07) return false;

    for (uint8_t s = 0; s < SLOT_COUNT; s++) {
      _config.slotToBoard[s] = slotToBoard[s];
    }
    for (uint8_t b = 0; b < BOARD_COUNT; b++) {
      _config.boardFamily[b] = families[b];
    }
    _config.autoOnBeforeColor = autoOnBeforeColor;

    applyFamiliesToUdp(true);
    return saveConfigToFlash();
  }

  // --------------------------------------------------------------------------
  // Getters
  // --------------------------------------------------------------------------
  PlaybackState getPlaybackState() const { return _playback; }

  const char* getPlaybackStateStr() const {
    switch (_playback) {
      case PLAYBACK_RUNNING: return "RUNNING";
      case PLAYBACK_PAUSED:  return "PAUSED";
      default:               return "IDLE";
    }
  }

  uint32_t getElapsedMs() const {
    if (_playback == PLAYBACK_RUNNING) {
      return _baseElapsedMs + static_cast<uint32_t>(millis() - _runStartedMillis);
    }
    if (_playback == PLAYBACK_PAUSED) {
      return _baseElapsedMs;
    }
    return 0;
  }

  int32_t getNextCueIdx() const {
    return (_nextCueIdx < _cueCount) ? static_cast<int32_t>(_nextCueIdx) : -1;
  }

  uint16_t getCueCount() const { return _cueCount; }

  uint32_t getDurationMs() const {
    return (_cueCount > 0) ? _cues[_cueCount - 1].timeMs : 0;
  }

  const ShowCue& getCue(uint16_t idx) const { return _cues[idx]; }
  const CurtainState& getCurtainState(uint8_t slot) const { return _curtains[slot]; }
  const StageConfig& getConfig() const { return _config; }

  // UTF-8 safe string copy into fixed buffer so multi-byte Arabic characters are never split
  static void copyUtf8Safe(char* dst, size_t dstSize, const char* src) {
    if (dstSize == 0) return;
    if (!src) {
      dst[0] = '\0';
      return;
    }
    size_t i = 0;
    while (src[i] != '\0' && i < dstSize - 1) {
      uint8_t c = static_cast<uint8_t>(src[i]);
      size_t charLen = 1;
      if ((c & 0xE0) == 0xC0) charLen = 2;
      else if ((c & 0xF0) == 0xE0) charLen = 3;
      else if ((c & 0xF8) == 0xF0) charLen = 4;

      if (i + charLen > dstSize - 1) break;
      for (size_t k = 0; k < charLen && src[i + k] != '\0'; k++) {
        dst[i + k] = src[i + k];
      }
      i += charLen;
    }
    dst[i] = '\0';
  }

private:
  void resetCurtainStates() {
    for (uint8_t s = 0; s < SLOT_COUNT; s++) {
      _curtains[s].power = false;
      _curtains[s].colorKey = KEY_WHITE;
      _curtains[s].modeKey = -1;
      _curtains[s].lastKey = KEY_OFF;
    }
  }

  void dispatchSlotCommandRaw(uint8_t slotMask, uint8_t keyIdx, uint32_t cueTimeMs) {
    // Convert Stage Slot Mask -> Physical Board Mask in ONE place only
    const uint8_t boardMask = slotMaskToBoardMask(slotMask);
    const IrFamily masterFam = _config.boardFamily[0];
    const uint32_t masterCode = getIrCode(masterFam, keyIdx);

    Serial.printf("[SHOW] t=%lu slotMask=%u boardMask=%u key=%u fam=%s code=0x%06lX\n",
                  static_cast<unsigned long>(cueTimeMs),
                  static_cast<unsigned int>(slotMask),
                  static_cast<unsigned int>(boardMask),
                  static_cast<unsigned int>(keyIdx),
                  irFamilyToStr(masterFam),
                  static_cast<unsigned long>(masterCode));

    // 1. Send UDP packet to slaves first (minimal skew while Master fires local IR)
    if (boardMask & 0x06) {
      _udp.sendCommand(boardMask, keyIdx);
    }

    // 2. Fire local IR on Master if Master board is targeted
    if (boardMask & boardIdToBit(BOARD_ID_MASTER)) {
      _ir.enqueueKey(masterFam, keyIdx);
    }

    // 3. Update tracked curtain state per stage slot
    for (uint8_t s = 0; s < SLOT_COUNT; s++) {
      if ((slotMask & (1U << s)) == 0) continue;
      CurtainState& st = _curtains[s];
      st.lastKey = keyIdx;
      if (keyIdx == KEY_OFF) {
        st.power = false;
        st.modeKey = -1;
      } else if (keyIdx == KEY_ON) {
        st.power = true;
      } else if (isColorKey(keyIdx)) {
        st.power = true;
        st.colorKey = static_cast<int8_t>(keyIdx);
        st.modeKey = -1;
      } else if (isModeKey(keyIdx)) {
        st.power = true;
        st.modeKey = static_cast<int8_t>(keyIdx);
      }
    }
  }

  // Combines cues at the exact same timestamp ONLY when they have the EXACT
  // same keyIdx. Distinct keys at the same timestamp (e.g. R=Red, C=White, L=Blue)
  // are dispatched separately to their respective mapped board(s).
  void fireTimestampBatch(uint16_t startIdx, uint16_t endIdx, uint32_t batchTimeMs) {
    uint8_t keyOrder[KEY_COUNT];
    uint8_t keyMasks[KEY_COUNT];
    uint8_t uniqueKeys = 0;

    for (uint16_t i = startIdx; i < endIdx; i++) {
      const uint8_t key = _cues[i].keyIdx;
      const uint8_t mask = _cues[i].mask & 0x07;
      if (mask == 0 || key >= KEY_COUNT) continue;

      bool found = false;
      for (uint8_t k = 0; k < uniqueKeys; k++) {
        if (keyOrder[k] == key) {
          keyMasks[k] |= mask;
          found = true;
          break;
        }
      }
      if (!found && uniqueKeys < KEY_COUNT) {
        keyOrder[uniqueKeys] = key;
        keyMasks[uniqueKeys] = mask;
        uniqueKeys++;
      }
    }

    // Pass 1: Fire explicit KEY_ON first if present in this timestamp batch
    for (uint8_t k = 0; k < uniqueKeys; k++) {
      if (keyOrder[k] == KEY_ON) {
        dispatchSlotCommand(keyMasks[k], KEY_ON, false, batchTimeMs);
      }
    }

    // Pass 2: Fire all other keys strictly to their own slot masks
    for (uint8_t k = 0; k < uniqueKeys; k++) {
      if (keyOrder[k] != KEY_ON) {
        dispatchSlotCommand(keyMasks[k], keyOrder[k], true, batchTimeMs);
      }
    }
  }

  uint16_t findFirstCueAtOrAfter(uint32_t targetMs) const {
    for (uint16_t i = 0; i < _cueCount; i++) {
      if (_cues[i].timeMs >= targetMs) {
        return i;
      }
    }
    return _cueCount;
  }

  // Stable insertion sort by timeMs ascending (preserves authoring order for equal timestamps)
  void sortCuesStable() {
    for (uint16_t i = 1; i < _cueCount; i++) {
      ShowCue temp = _cues[i];
      int32_t j = static_cast<int32_t>(i) - 1;
      while (j >= 0 && _cues[j].timeMs > temp.timeMs) {
        _cues[j + 1] = _cues[j];
        j--;
      }
      _cues[j + 1] = temp;
    }
  }

  void applyFamiliesToUdp(bool pushToSlaves) {
    for (uint8_t b = 1; b <= BOARD_COUNT; b++) {
      _udp.setBoardFamily(b, _config.boardFamily[b - 1], pushToSlaves);
    }
  }

  void updateIdentifySequence() {
    if (!_idActive) return;
    const unsigned long now = millis();
    if (static_cast<long>(now - _idNextStepMs) < 0) return;

    // Visual blink sequence spaced comfortably for post-ON 260ms + 160ms IR gaps
    switch (_idStep) {
      case 0:
        dispatchBoardDirect(_idBoardId, KEY_ON);
        dispatchBoardDirect(_idBoardId, KEY_WHITE);
        _idNextStepMs = now + 600;
        _idStep = 1;
        break;
      case 1:
        dispatchBoardDirect(_idBoardId, KEY_OFF);
        _idNextStepMs = now + 450;
        _idStep = 2;
        break;
      case 2:
        dispatchBoardDirect(_idBoardId, KEY_ON);
        dispatchBoardDirect(_idBoardId, KEY_WHITE);
        _idNextStepMs = now + 600;
        _idStep = 3;
        break;
      case 3:
        dispatchBoardDirect(_idBoardId, KEY_OFF);
        _idNextStepMs = now + 450;
        _idStep = 4;
        break;
      default:
        restoreBoardTrackedState(_idBoardId);
        _idActive = false;
        break;
    }
  }

  void restoreBoardTrackedState(uint8_t boardId) {
    for (uint8_t s = 0; s < SLOT_COUNT; s++) {
      if (_config.slotToBoard[s] == boardId) {
        const CurtainState& st = _curtains[s];
        if (st.power) {
          dispatchBoardDirect(boardId, KEY_ON);
          if (st.modeKey >= 0) {
            dispatchBoardDirect(boardId, static_cast<uint8_t>(st.modeKey));
          } else if (st.colorKey >= 0) {
            dispatchBoardDirect(boardId, static_cast<uint8_t>(st.colorKey));
          }
        } else {
          dispatchBoardDirect(boardId, KEY_OFF);
        }
        break;
      }
    }
  }

  bool saveConfigToFlash() {
    Preferences prefs;
    if (!prefs.begin("stagelight", false)) {
      return false;
    }
    prefs.putUChar("cfg_ver", 2);
    prefs.putBytes("slot_map", _config.slotToBoard, SLOT_COUNT);
    uint8_t fams[BOARD_COUNT];
    for (uint8_t b = 0; b < BOARD_COUNT; b++) {
      fams[b] = static_cast<uint8_t>(_config.boardFamily[b]);
    }
    prefs.putBytes("families", fams, BOARD_COUNT);
    prefs.putBool("auto_on", _config.autoOnBeforeColor);
    prefs.end();
    return true;
  }

  void loadConfigFromFlash() {
    Preferences prefs;
    if (!prefs.begin("stagelight", true)) {
      return;
    }
    const uint8_t cfgVer = prefs.getUChar("cfg_ver", 0);
    if (cfgVer == 1 || cfgVer == 2) {
      uint8_t slotMap[SLOT_COUNT] = { BOARD_ID_MASTER, BOARD_ID_SLAVE_2, BOARD_ID_SLAVE_3 };
      if (prefs.getBytes("slot_map", slotMap, SLOT_COUNT) == SLOT_COUNT) {
        uint8_t seen = 0;
        for (uint8_t s = 0; s < SLOT_COUNT; s++) {
          if (slotMap[s] >= 1 && slotMap[s] <= BOARD_COUNT) {
            seen |= boardIdToBit(slotMap[s]);
          }
        }
        if (seen == 0x07) {
          memcpy(_config.slotToBoard, slotMap, SLOT_COUNT);
        }
      }
      uint8_t fams[BOARD_COUNT] = {
        static_cast<uint8_t>(getDefaultBoardFamily(BOARD_ID_MASTER)),
        static_cast<uint8_t>(getDefaultBoardFamily(BOARD_ID_SLAVE_2)),
        static_cast<uint8_t>(getDefaultBoardFamily(BOARD_ID_SLAVE_3))
      };
      if (prefs.getBytes("families", fams, BOARD_COUNT) == BOARD_COUNT) {
        for (uint8_t b = 0; b < BOARD_COUNT; b++) {
          _config.boardFamily[b] = (fams[b] == 1) ? IR_FAMILY_F7 : IR_FAMILY_FF;
        }
      }
      _config.autoOnBeforeColor = prefs.getBool("auto_on", true);
    }
    prefs.end();
  }

  void loadCuesFromFlash() {
    Preferences prefs;
    if (!prefs.begin("stagelight", true)) {
      return;
    }
    uint16_t count = prefs.getUShort("cue_cnt", 0);
    if (count > MAX_SHOW_CUES) count = MAX_SHOW_CUES;

    uint16_t loaded = 0;
    for (uint8_t chunk = 0; chunk < NVS_CHUNK_COUNT && loaded < count; chunk++) {
      char keyName[12];
      snprintf(keyName, sizeof(keyName), "cues_%u", static_cast<unsigned int>(chunk));

      uint16_t expected = count - loaded;
      if (expected > CUES_PER_NVS_CHUNK) expected = CUES_PER_NVS_CHUNK;
      const size_t expectedBytes = expected * sizeof(ShowCue);
      const size_t readBytes = prefs.getBytes(keyName, &_cues[loaded], expectedBytes);
      if (readBytes == expectedBytes) {
        loaded += expected;
      } else {
        break;
      }
    }

    _cueCount = loaded;
    for (uint16_t i = 0; i < _cueCount; i++) {
      _cues[i].mask &= 0x07;
      if (_cues[i].keyIdx >= KEY_COUNT) _cues[i].keyIdx = KEY_WHITE;
      _cues[i].label[CUE_LABEL_BYTES - 1] = '\0';
    }
    sortCuesStable();
    prefs.end();
  }

  IrController& _ir;
  UdpSyncManager& _udp;

  ShowCue _cues[MAX_SHOW_CUES];
  uint16_t _cueCount;
  PlaybackState _playback;
  unsigned long _runStartedMillis;
  uint32_t _baseElapsedMs;
  uint16_t _nextCueIdx;

  CurtainState _curtains[SLOT_COUNT];
  StageConfig _config;

  // Non-blocking board identify sequence state
  bool _idActive;
  uint8_t _idBoardId;
  uint8_t _idStep;
  unsigned long _idNextStepMs;
};

#endif // STAGELIGHT_SHOW_ENGINE_H
