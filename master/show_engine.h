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
#define MAX_TRANS_STEPS       16

enum PlaybackState : uint8_t {
  PLAYBACK_IDLE    = 0,
  PLAYBACK_RUNNING = 1,
  PLAYBACK_PAUSED  = 2
};

// Legacy 72-byte v1.3 struct kept ONLY for seamless NVS migration on first boot
struct ShowCueV1 {
  uint32_t timeMs;
  uint8_t  mask;
  uint8_t  keyIdx;
  uint8_t  transition;
  uint8_t  reserved;
  char     label[CUE_LABEL_BYTES];
};

// Compact v1.4 cue struct (84 bytes, zero dynamic allocation)
struct ShowCue {
  uint32_t timeMs;
  uint8_t  mask;                         // Stage slot mask: bit0=Right, bit1=Center, bit2=Left
  uint8_t  keyIdx;                       // 0..23 or KEY_CUSTOM_CYCLE (250)
  uint8_t  transition;                   // 0=instant, 1=glide, 2=dip_dim
  int8_t   modeSpeedSteps;               // -4..+4 (0=default; for FLASH/STROBE/FADE/SMOOTH)
  uint8_t  cycleCount;                   // 0 for normal cues, 2..8 for KEY_CUSTOM_CYCLE
  uint8_t  cycleColors[MAX_CYCLE_COLORS];
  uint16_t cycleIntervalMs;              // 220..10000 (default 500)
  char     label[CUE_LABEL_BYTES];
};

struct CurtainState {
  bool power;
  int8_t colorKey;            // Last static color key (default KEY_WHITE)
  int8_t modeKey;             // Active dynamic mode key (FLASH/STROBE/FADE/SMOOTH) or -1
  uint8_t lastKey;            // Most recent key sent to this curtain
  uint8_t dimLevel;           // Tracked brightness level: 0 (min) .. dimSteps (full)
};

struct StageConfig {
  uint8_t  slotToBoard[SLOT_COUNT];   // slotToBoard[SLOT_RIGHT/CENTER/LEFT] -> boardId 1..3
  IrFamily boardFamily[BOARD_COUNT];  // boardFamily[boardId - 1] -> FF/F7
  bool     autoOnBeforeColor;
  uint16_t wakeDelayMs;               // 80..350 (default 140)
  uint8_t  dimSteps;                  // 2..6    (default 4)
  uint16_t stepDelayMs;               // 160..600 (default 220)
  bool     preDimBeforeOff;           // default true
};

struct TransitionStep {
  uint8_t  keyIdx;
  uint16_t delayAfterMs;
};

struct CurtainTransition {
  TransitionStep steps[MAX_TRANS_STEPS];
  uint8_t count;
  uint8_t index;
  unsigned long nextStepAtMs;
  uint32_t cueTimeMs;
  bool active;
};

struct CurtainCycle {
  uint8_t  colors[MAX_CYCLE_COLORS];
  uint8_t  count;
  uint8_t  index;
  uint16_t intervalMs;
  unsigned long nextTickAtMs;
  uint32_t cueTimeMs;
  bool     active;
};

// Non-blocking onboard show timeline engine, per-curtain transition & custom
// color cycle runner, stage state tracker, and ESP32 NVS Flash persistence.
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
    _config.slotToBoard[SLOT_RIGHT]  = BOARD_ID_MASTER;
    _config.slotToBoard[SLOT_CENTER] = BOARD_ID_SLAVE_2;
    _config.slotToBoard[SLOT_LEFT]   = BOARD_ID_SLAVE_3;
    _config.boardFamily[0] = getDefaultBoardFamily(BOARD_ID_MASTER);
    _config.boardFamily[1] = getDefaultBoardFamily(BOARD_ID_SLAVE_2);
    _config.boardFamily[2] = getDefaultBoardFamily(BOARD_ID_SLAVE_3);
    _config.autoOnBeforeColor = true;
    _config.wakeDelayMs       = 140;
    _config.dimSteps          = 4;
    _config.stepDelayMs       = 220;
    _config.preDimBeforeOff   = true;

    cancelAllEffects();
    resetCurtainStates();
  }

  void begin() {
    loadConfigFromFlash();
    loadCuesFromFlash();
    applyFamiliesToUdp(false);
    _ir.setPostOnGapMs(_config.wakeDelayMs);
  }

  // Call every loop() iteration — handles timeline firing, transitions, cycles & identify.
  void update() {
    updateIdentifySequence();

    if (_playback == PLAYBACK_RUNNING) {
      const uint32_t elapsed = getElapsedMs();
      while (_nextCueIdx < _cueCount && _cues[_nextCueIdx].timeMs <= elapsed) {
        const uint32_t batchTime = _cues[_nextCueIdx].timeMs;
        uint16_t batchEnd = _nextCueIdx + 1;
        while (batchEnd < _cueCount && _cues[batchEnd].timeMs == batchTime) {
          batchEnd++;
        }
        fireTimestampBatch(_nextCueIdx, batchEnd, batchTime);
        _nextCueIdx = batchEnd;
      }
    }

    updateTransitions();
    updateCycles();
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
  // Live Manual Command Dispatch (Cancels any active transition/cycle on target slots)
  // --------------------------------------------------------------------------
  bool dispatchSlotCommand(uint8_t slotMask, uint8_t keyIdx, bool allowAutoOn = true, uint32_t cueTimeMs = 0) {
    slotMask &= 0x07;
    if (slotMask == 0 || keyIdx >= KEY_COUNT) return false;

    for (uint8_t s = 0; s < SLOT_COUNT; s++) {
      if (slotMask & (1U << s)) {
        cancelSlotEffects(s);
      }
    }

    if (allowAutoOn &&
        _config.autoOnBeforeColor &&
        keyIdx != KEY_ON &&
        keyIdx != KEY_OFF &&
        (isColorKey(keyIdx) || isModeKey(keyIdx))) {
      uint8_t offMask = 0;
      uint8_t onMask = 0;
      for (uint8_t s = 0; s < SLOT_COUNT; s++) {
        if ((slotMask & (1U << s)) == 0) continue;
        if (!_curtains[s].power) offMask |= (1U << s);
        else onMask |= (1U << s);
      }
      if (offMask != 0) {
        if (onMask != 0) {
          dispatchSlotCommandRaw(onMask, keyIdx, cueTimeMs);
        }
        for (uint8_t s = 0; s < SLOT_COUNT; s++) {
          if (offMask & (1U << s)) {
            planCurtainTransition(s, keyIdx, TRANS_INSTANT, 0, cueTimeMs, true);
          }
        }
        updateTransitions();
        return true;
      }
    }

    dispatchSlotCommandRaw(slotMask, keyIdx, cueTimeMs);
    return true;
  }

  void dispatchBoardDirect(uint8_t boardId, uint8_t keyIdx) {
    if (boardId < 1 || boardId > BOARD_COUNT || keyIdx >= KEY_COUNT) return;
    const uint8_t boardMask = boardIdToBit(boardId);
    if (boardId == BOARD_ID_MASTER) {
      _ir.enqueueKey(_config.boardFamily[0], keyIdx);
    } else {
      _udp.sendCommand(boardMask, keyIdx);
    }
  }

  bool triggerIdentify(uint8_t boardId) {
    if (boardId < 1 || boardId > BOARD_COUNT) return false;
    _idActive = true;
    _idBoardId = boardId;
    _idStep = 0;
    _idNextStepMs = millis();
    return true;
  }

  void cancelTransition(uint8_t slot) {
    if (slot >= SLOT_COUNT) return;
    _trans[slot].active = false;
    _trans[slot].count  = 0;
    _trans[slot].index  = 0;
  }

  void cancelCycle(uint8_t slot) {
    if (slot >= SLOT_COUNT) return;
    _cycles[slot].active = false;
    _cycles[slot].count  = 0;
    _cycles[slot].index  = 0;
  }

  void cancelSlotEffects(uint8_t slot) {
    cancelTransition(slot);
    cancelCycle(slot);
  }

  void cancelAllEffects() {
    for (uint8_t s = 0; s < SLOT_COUNT; s++) {
      cancelSlotEffects(s);
    }
  }

  bool hasActiveTransition(uint8_t slot) const {
    return (slot < SLOT_COUNT) && _trans[slot].active;
  }

  bool hasActiveCycle(uint8_t slot) const {
    return (slot < SLOT_COUNT) && _cycles[slot].active;
  }

  // --------------------------------------------------------------------------
  // Show Playback Controls
  // --------------------------------------------------------------------------
  void startShow(uint32_t fromMs = 0) {
    cancelAllEffects();
    _baseElapsedMs = fromMs;
    _runStartedMillis = millis();
    _playback = PLAYBACK_RUNNING;
    _nextCueIdx = findFirstCueAtOrAfter(fromMs);
  }

  void pauseShow() {
    if (_playback != PLAYBACK_RUNNING) return;
    cancelAllEffects();
    _baseElapsedMs = getElapsedMs();
    _playback = PLAYBACK_PAUSED;
  }

  void resumeShow() {
    if (_playback != PLAYBACK_PAUSED) return;
    _runStartedMillis = millis();
    _playback = PLAYBACK_RUNNING;
  }

  void stopShow(bool blackout = false) {
    cancelAllEffects();
    _playback = PLAYBACK_IDLE;
    _baseElapsedMs = 0;
    _runStartedMillis = millis();
    _nextCueIdx = 0;
    if (blackout) {
      dispatchSlotCommandRaw(0x07, KEY_OFF, 0);
    }
  }

  void seekShow(uint32_t targetMs, bool autoStart = false) {
    cancelAllEffects();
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
    cancelAllEffects();
    _cueCount = 0;
    _nextCueIdx = 0;
  }

  static void sanitizeCue(ShowCue& c) {
    c.mask &= 0x07;
    if (c.keyIdx != KEY_CUSTOM_CYCLE && c.keyIdx >= KEY_COUNT) {
      c.keyIdx = KEY_WHITE;
    }
    if (c.transition > TRANS_DIP_DIM) c.transition = TRANS_INSTANT;
    if (c.modeSpeedSteps < -4) c.modeSpeedSteps = -4;
    if (c.modeSpeedSteps > 4)  c.modeSpeedSteps = 4;

    if (c.keyIdx == KEY_CUSTOM_CYCLE) {
      uint8_t valid = 0;
      const uint8_t lim = (c.cycleCount > MAX_CYCLE_COLORS) ? MAX_CYCLE_COLORS : c.cycleCount;
      for (uint8_t i = 0; i < lim; i++) {
        if (isColorKey(c.cycleColors[i])) {
          c.cycleColors[valid++] = c.cycleColors[i];
        }
      }
      c.cycleCount = valid;
      c.cycleIntervalMs = clampU16(c.cycleIntervalMs ? c.cycleIntervalMs : DEFAULT_CYCLE_INTERVAL_MS,
                                   MIN_CYCLE_INTERVAL_MS, MAX_CYCLE_INTERVAL_MS);
    } else {
      c.cycleCount = 0;
      c.cycleIntervalMs = DEFAULT_CYCLE_INTERVAL_MS;
    }
    c.label[CUE_LABEL_BYTES - 1] = '\0';
  }

  bool setCues(const ShowCue* incoming, uint16_t count, bool persist = true) {
    if (count > MAX_SHOW_CUES) count = MAX_SHOW_CUES;
    uint16_t outCount = 0;
    for (uint16_t i = 0; i < count; i++) {
      ShowCue c = incoming[i];
      sanitizeCue(c);
      if (c.mask == 0) continue;
      if (c.keyIdx == KEY_CUSTOM_CYCLE && c.cycleCount < 2) continue;
      _cues[outCount++] = c;
    }
    _cueCount = outCount;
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

    prefs.putUChar("cue_ver", 2);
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
                    bool autoOnBeforeColor,
                    uint16_t wakeDelayMs = 0,
                    uint8_t dimSteps = 0,
                    uint16_t stepDelayMs = 0,
                    int8_t preDimBeforeOff = -1) {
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

    if (wakeDelayMs > 0) _config.wakeDelayMs = clampU16(wakeDelayMs, 80, 350);
    if (dimSteps > 0)    _config.dimSteps    = clampU8(dimSteps, 2, 6);
    if (stepDelayMs > 0) _config.stepDelayMs = clampU16(stepDelayMs, 160, 600);
    if (preDimBeforeOff >= 0) _config.preDimBeforeOff = (preDimBeforeOff != 0);

    for (uint8_t s = 0; s < SLOT_COUNT; s++) {
      if (_curtains[s].dimLevel > _config.dimSteps) {
        _curtains[s].dimLevel = _config.dimSteps;
      }
    }

    _ir.setPostOnGapMs(_config.wakeDelayMs);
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

  static void copyUtf8Safe(char* dst, size_t dstSize, const char* src) {
    if (dstSize == 0) return;
    if (!src) { dst[0] = '\0'; return; }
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
  static uint16_t clampU16(uint16_t v, uint16_t lo, uint16_t hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
  }

  static uint8_t clampU8(uint8_t v, uint8_t lo, uint8_t hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
  }

  void resetCurtainStates() {
    for (uint8_t s = 0; s < SLOT_COUNT; s++) {
      _curtains[s].power    = false;
      _curtains[s].colorKey = KEY_WHITE;
      _curtains[s].modeKey  = -1;
      _curtains[s].lastKey  = KEY_OFF;
      _curtains[s].dimLevel = _config.dimSteps;
    }
  }

  void pushStep(CurtainTransition& tr, uint8_t keyIdx, uint16_t delayAfterMs) {
    if (tr.count >= MAX_TRANS_STEPS) return;
    tr.steps[tr.count].keyIdx       = keyIdx;
    tr.steps[tr.count].delayAfterMs = delayAfterMs;
    tr.count++;
  }

  void planCurtainTransition(uint8_t slot, uint8_t targetKey, uint8_t transMode,
                             int8_t modeSpeedSteps, uint32_t cueTimeMs, bool allowAutoOn) {
    if (slot >= SLOT_COUNT || targetKey >= KEY_COUNT) return;

    cancelSlotEffects(slot);
    CurtainTransition& tr = _trans[slot];
    tr.cueTimeMs    = cueTimeMs;
    tr.nextStepAtMs = millis();

    const CurtainState& st = _curtains[slot];
    const bool wasOn       = st.power;
    const uint8_t curColor = (st.colorKey >= 0) ? static_cast<uint8_t>(st.colorKey) : static_cast<uint8_t>(KEY_WHITE);
    const uint8_t dimN     = _config.dimSteps;
    const uint16_t stepMs  = _config.stepDelayMs;
    const uint16_t wakeMs  = _config.wakeDelayMs;

    // ---- Case 1: Turning OFF ----
    if (targetKey == KEY_OFF) {
      if (wasOn && (transMode == TRANS_GLIDE || transMode == TRANS_DIP_DIM || _config.preDimBeforeOff)) {
        for (uint8_t i = 0; i < dimN; i++) {
          pushStep(tr, KEY_BRIGHT_DOWN, stepMs);
        }
      }
      pushStep(tr, KEY_OFF, 0);
      tr.active = (tr.count > 0);
      return;
    }

    // ---- Case 2: Explicit ON or Brightness keys ----
    if (targetKey == KEY_ON || targetKey == KEY_BRIGHT_UP || targetKey == KEY_BRIGHT_DOWN) {
      pushStep(tr, targetKey, 0);
      tr.active = true;
      return;
    }

    // ---- Case 3: Built-in Floodlight Mode (FLASH/STROBE/FADE/SMOOTH) + Mode Speed Steps ----
    if (isModeKey(targetKey)) {
      if (!wasOn && allowAutoOn && _config.autoOnBeforeColor) {
        pushStep(tr, KEY_ON, wakeMs);
      }
      const uint16_t speedGap = (stepMs >= MIN_MODE_SPEED_STEP_MS) ? stepMs : MIN_MODE_SPEED_STEP_MS;
      const int8_t clampedSpeed = (modeSpeedSteps < -4) ? -4 : ((modeSpeedSteps > 4) ? 4 : modeSpeedSteps);
      const uint8_t pulses = static_cast<uint8_t>(clampedSpeed < 0 ? -clampedSpeed : clampedSpeed);
      pushStep(tr, targetKey, (pulses > 0) ? speedGap : 0);
      if (pulses > 0) {
        const uint8_t pulseKey = (clampedSpeed > 0) ? KEY_BRIGHT_UP : KEY_BRIGHT_DOWN;
        for (uint8_t i = 0; i < pulses; i++) {
          pushStep(tr, pulseKey, (i + 1 < pulses) ? speedGap : 0);
        }
      }
      tr.active = (tr.count > 0);
      return;
    }

    const bool isColor = isColorKey(targetKey);

    // ---- Case 4: Mode 2 — Dip-to-Dim Soft Transition ----
    if (transMode == TRANS_DIP_DIM && isColor) {
      if (wasOn) {
        for (uint8_t i = 0; i < dimN; i++) pushStep(tr, KEY_BRIGHT_DOWN, stepMs);
        if (isColorKey(curColor)) {
          const int8_t sIdx = hueWheelIndex(curColor);
          const int8_t eIdx = hueWheelIndex(targetKey);
          if (sIdx >= 0 && eIdx >= 0 && sIdx != eIdx) {
            const uint8_t cw   = static_cast<uint8_t>((eIdx - sIdx + HUE_WHEEL_LEN) % HUE_WHEEL_LEN);
            const uint8_t ccw  = static_cast<uint8_t>((sIdx - eIdx + HUE_WHEEL_LEN) % HUE_WHEEL_LEN);
            const uint8_t dist = (cw <= ccw) ? cw : ccw;
            const int8_t dir   = (cw <= ccw) ? 1 : -1;
            if (dist >= 2) {
              const uint8_t midIdx = static_cast<uint8_t>((sIdx + dir * (dist / 2) + HUE_WHEEL_LEN) % HUE_WHEEL_LEN);
              pushStep(tr, HUE_WHEEL[midIdx], stepMs);
            }
          }
        }
        pushStep(tr, targetKey, stepMs);
        for (uint8_t i = 0; i < dimN; i++) pushStep(tr, KEY_BRIGHT_UP, (i + 1 < dimN) ? stepMs : 0);
      } else {
        if (allowAutoOn && _config.autoOnBeforeColor) pushStep(tr, KEY_ON, wakeMs);
        pushStep(tr, targetKey, stepMs);
        for (uint8_t i = 0; i < dimN; i++) pushStep(tr, KEY_BRIGHT_UP, (i + 1 < dimN) ? stepMs : 0);
      }
      tr.active = (tr.count > 0);
      return;
    }

    // ---- Case 5: Mode 1 — Smooth Color Glide (15-color circular Hue Wheel) ----
    if (transMode == TRANS_GLIDE && isColor) {
      if (wasOn && isColorKey(curColor)) {
        const int8_t sIdx = hueWheelIndex(curColor);
        const int8_t eIdx = hueWheelIndex(targetKey);
        if (sIdx >= 0 && eIdx >= 0 && sIdx != eIdx) {
          const uint8_t cw   = static_cast<uint8_t>((eIdx - sIdx + HUE_WHEEL_LEN) % HUE_WHEEL_LEN);
          const uint8_t ccw  = static_cast<uint8_t>((sIdx - eIdx + HUE_WHEEL_LEN) % HUE_WHEEL_LEN);
          const uint8_t dist = (cw <= ccw) ? cw : ccw;
          const int8_t dir   = (cw <= ccw) ? 1 : -1;
          const uint8_t interCount = static_cast<uint8_t>(dist - 1);

          if (interCount <= 4) {
            for (uint8_t step = 1; step < dist; step++) {
              const uint8_t idx = static_cast<uint8_t>((sIdx + dir * step + HUE_WHEEL_LEN) % HUE_WHEEL_LEN);
              pushStep(tr, HUE_WHEEL[idx], stepMs);
            }
          } else {
            uint8_t prevOff = 0;
            for (uint8_t j = 1; j <= 4; j++) {
              uint8_t off = static_cast<uint8_t>((j * dist + 2) / 5);
              if (off <= prevOff) off = static_cast<uint8_t>(prevOff + 1);
              if (off >= dist) break;
              prevOff = off;
              const uint8_t idx = static_cast<uint8_t>((sIdx + dir * off + HUE_WHEEL_LEN) % HUE_WHEEL_LEN);
              pushStep(tr, HUE_WHEEL[idx], stepMs);
            }
          }
          pushStep(tr, targetKey, 0);
          tr.active = true;
          return;
        }
      }
      if (!wasOn && allowAutoOn && _config.autoOnBeforeColor) pushStep(tr, KEY_ON, wakeMs);
      pushStep(tr, targetKey, 0);
      tr.active = true;
      return;
    }

    // ---- Case 6: Mode 0 — Instant ----
    if (!wasOn && allowAutoOn && _config.autoOnBeforeColor && isColor) {
      pushStep(tr, KEY_ON, wakeMs);
    }
    pushStep(tr, targetKey, 0);
    tr.active = true;
  }

  // Starts a synchronized non-blocking custom multi-color cycle on slotMask
  void startCustomCycle(uint8_t slotMask, const ShowCue& cue, uint32_t batchTimeMs, uint8_t explicitOnMask) {
    if (cue.cycleCount < 2 || cue.cycleCount > MAX_CYCLE_COLORS) return;
    const uint16_t interval = clampU16(cue.cycleIntervalMs, MIN_CYCLE_INTERVAL_MS, MAX_CYCLE_INTERVAL_MS);
    const unsigned long now = millis();

    // Auto-ON ONCE for any currently-OFF curtain (never re-sent on loop iterations!)
    uint8_t needWakeMask = 0;
    for (uint8_t s = 0; s < SLOT_COUNT; s++) {
      if ((slotMask & (1U << s)) == 0) continue;
      cancelSlotEffects(s);
      if (!_curtains[s].power && _config.autoOnBeforeColor && ((explicitOnMask & (1U << s)) == 0)) {
        needWakeMask |= static_cast<uint8_t>(1U << s);
      }
    }

    if (needWakeMask != 0) {
      dispatchSlotCommandRaw(needWakeMask, KEY_ON, batchTimeMs);
    }

    // Phase-lock all curtains in this cycle cue so they step together cleanly
    const bool anyWoke = (needWakeMask != 0) || ((slotMask & explicitOnMask) != 0);
    const unsigned long firstTickAt = anyWoke ? (now + _config.wakeDelayMs) : now;

    for (uint8_t s = 0; s < SLOT_COUNT; s++) {
      if ((slotMask & (1U << s)) == 0) continue;
      CurtainCycle& cy = _cycles[s];
      memcpy(cy.colors, cue.cycleColors, cue.cycleCount);
      cy.count        = cue.cycleCount;
      cy.index        = 0;
      cy.intervalMs   = interval;
      cy.nextTickAtMs = firstTickAt;
      cy.cueTimeMs    = batchTimeMs;
      cy.active       = true;
    }
  }

  void updateTransitions() {
    const unsigned long now = millis();
    uint8_t dueKeys[SLOT_COUNT];
    uint8_t dueMasks[SLOT_COUNT];
    uint32_t dueTimes[SLOT_COUNT];
    uint8_t uniqueCount = 0;

    for (uint8_t s = 0; s < SLOT_COUNT; s++) {
      CurtainTransition& tr = _trans[s];
      if (!tr.active || tr.index >= tr.count) {
        tr.active = false;
        continue;
      }
      if (static_cast<long>(now - tr.nextStepAtMs) < 0) continue;

      const TransitionStep step = tr.steps[tr.index];
      tr.index++;
      if (tr.index >= tr.count) tr.active = false;
      else tr.nextStepAtMs = now + step.delayAfterMs;

      bool merged = false;
      for (uint8_t k = 0; k < uniqueCount; k++) {
        if (dueKeys[k] == step.keyIdx) {
          dueMasks[k] |= static_cast<uint8_t>(1U << s);
          merged = true;
          break;
        }
      }
      if (!merged && uniqueCount < SLOT_COUNT) {
        dueKeys[uniqueCount]  = step.keyIdx;
        dueMasks[uniqueCount] = static_cast<uint8_t>(1U << s);
        dueTimes[uniqueCount] = tr.cueTimeMs;
        uniqueCount++;
      }
    }

    for (uint8_t k = 0; k < uniqueCount; k++) {
      dispatchSlotCommandRaw(dueMasks[k], dueKeys[k], dueTimes[k]);
    }
  }

  void updateCycles() {
    const unsigned long now = millis();
    uint8_t dueKeys[SLOT_COUNT];
    uint8_t dueMasks[SLOT_COUNT];
    uint32_t dueTimes[SLOT_COUNT];
    uint8_t uniqueCount = 0;

    for (uint8_t s = 0; s < SLOT_COUNT; s++) {
      CurtainCycle& cy = _cycles[s];
      if (!cy.active || cy.count < 2) {
        cy.active = false;
        continue;
      }
      if (static_cast<long>(now - cy.nextTickAtMs) < 0) continue;

      const uint8_t colorKey = cy.colors[cy.index];
      cy.index = static_cast<uint8_t>((cy.index + 1) % cy.count);
      cy.nextTickAtMs = now + cy.intervalMs;

      bool merged = false;
      for (uint8_t k = 0; k < uniqueCount; k++) {
        if (dueKeys[k] == colorKey) {
          dueMasks[k] |= static_cast<uint8_t>(1U << s);
          merged = true;
          break;
        }
      }
      if (!merged && uniqueCount < SLOT_COUNT) {
        dueKeys[uniqueCount]  = colorKey;
        dueMasks[uniqueCount] = static_cast<uint8_t>(1U << s);
        dueTimes[uniqueCount] = cy.cueTimeMs;
        uniqueCount++;
      }
    }

    for (uint8_t k = 0; k < uniqueCount; k++) {
      dispatchSlotCommandRaw(dueMasks[k], dueKeys[k], dueTimes[k]);
    }
  }

  void dispatchSlotCommandRaw(uint8_t slotMask, uint8_t keyIdx, uint32_t cueTimeMs) {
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

    if (boardMask & 0x06) {
      _udp.sendCommand(boardMask, keyIdx);
    }
    if (boardMask & boardIdToBit(BOARD_ID_MASTER)) {
      _ir.enqueueKey(masterFam, keyIdx);
    }

    for (uint8_t s = 0; s < SLOT_COUNT; s++) {
      if ((slotMask & (1U << s)) == 0) continue;
      CurtainState& st = _curtains[s];
      st.lastKey = keyIdx;
      if (keyIdx == KEY_OFF) {
        st.power   = false;
        st.modeKey = -1;
      } else if (keyIdx == KEY_ON) {
        st.power = true;
      } else if (keyIdx == KEY_BRIGHT_DOWN) {
        if (st.modeKey < 0 && st.dimLevel > 0) st.dimLevel--;
      } else if (keyIdx == KEY_BRIGHT_UP) {
        if (st.modeKey < 0 && st.dimLevel < _config.dimSteps) st.dimLevel++;
      } else if (isColorKey(keyIdx)) {
        st.power    = true;
        st.colorKey = static_cast<int8_t>(keyIdx);
        st.modeKey  = -1;
      } else if (isModeKey(keyIdx)) {
        st.power   = true;
        st.modeKey = static_cast<int8_t>(keyIdx);
      }
    }
  }

  void fireTimestampBatch(uint16_t startIdx, uint16_t endIdx, uint32_t batchTimeMs) {
    uint8_t onMask = 0;
    for (uint16_t i = startIdx; i < endIdx; i++) {
      if (_cues[i].keyIdx == KEY_ON) {
        onMask |= (_cues[i].mask & 0x07);
      }
    }
    if (onMask != 0) {
      for (uint8_t s = 0; s < SLOT_COUNT; s++) {
        if (onMask & (1U << s)) cancelSlotEffects(s);
      }
      dispatchSlotCommandRaw(onMask, KEY_ON, batchTimeMs);
    }

    for (uint16_t i = startIdx; i < endIdx; i++) {
      const ShowCue& c = _cues[i];
      const uint8_t mask = c.mask & 0x07;
      if (mask == 0 || c.keyIdx == KEY_ON) continue;

      if (c.keyIdx == KEY_CUSTOM_CYCLE) {
        startCustomCycle(mask, c, batchTimeMs, onMask);
        continue;
      }

      if (c.keyIdx >= KEY_COUNT) continue;
      for (uint8_t s = 0; s < SLOT_COUNT; s++) {
        if ((mask & (1U << s)) == 0) continue;
        planCurtainTransition(s, c.keyIdx, c.transition, c.modeSpeedSteps, batchTimeMs, true);
        if ((onMask & (1U << s)) && _trans[s].active) {
          _trans[s].nextStepAtMs = millis() + _config.wakeDelayMs;
        }
      }
    }
  }

  uint16_t findFirstCueAtOrAfter(uint32_t targetMs) const {
    for (uint16_t i = 0; i < _cueCount; i++) {
      if (_cues[i].timeMs >= targetMs) return i;
    }
    return _cueCount;
  }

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

    switch (_idStep) {
      case 0:
        dispatchBoardDirect(_idBoardId, KEY_ON);
        dispatchBoardDirect(_idBoardId, KEY_WHITE);
        _idNextStepMs = now + 500;
        _idStep = 1;
        break;
      case 1:
        dispatchBoardDirect(_idBoardId, KEY_OFF);
        _idNextStepMs = now + 400;
        _idStep = 2;
        break;
      case 2:
        dispatchBoardDirect(_idBoardId, KEY_ON);
        dispatchBoardDirect(_idBoardId, KEY_WHITE);
        _idNextStepMs = now + 500;
        _idStep = 3;
        break;
      case 3:
        dispatchBoardDirect(_idBoardId, KEY_OFF);
        _idNextStepMs = now + 400;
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
          if (st.modeKey >= 0) dispatchBoardDirect(boardId, static_cast<uint8_t>(st.modeKey));
          else if (st.colorKey >= 0) dispatchBoardDirect(boardId, static_cast<uint8_t>(st.colorKey));
        } else {
          dispatchBoardDirect(boardId, KEY_OFF);
        }
        break;
      }
    }
  }

  bool saveConfigToFlash() {
    Preferences prefs;
    if (!prefs.begin("stagelight", false)) return false;
    prefs.putUChar("cfg_ver", 3);
    prefs.putBytes("slot_map", _config.slotToBoard, SLOT_COUNT);
    uint8_t fams[BOARD_COUNT];
    for (uint8_t b = 0; b < BOARD_COUNT; b++) fams[b] = static_cast<uint8_t>(_config.boardFamily[b]);
    prefs.putBytes("families", fams, BOARD_COUNT);
    prefs.putBool("auto_on", _config.autoOnBeforeColor);
    prefs.putUShort("wake_ms", _config.wakeDelayMs);
    prefs.putUChar("dim_st", _config.dimSteps);
    prefs.putUShort("step_ms", _config.stepDelayMs);
    prefs.putBool("pre_dim", _config.preDimBeforeOff);
    prefs.end();
    return true;
  }

  void loadConfigFromFlash() {
    Preferences prefs;
    if (!prefs.begin("stagelight", true)) return;
    const uint8_t cfgVer = prefs.getUChar("cfg_ver", 0);
    if (cfgVer >= 1 && cfgVer <= 3) {
      uint8_t slotMap[SLOT_COUNT] = { BOARD_ID_MASTER, BOARD_ID_SLAVE_2, BOARD_ID_SLAVE_3 };
      if (prefs.getBytes("slot_map", slotMap, SLOT_COUNT) == SLOT_COUNT) {
        uint8_t seen = 0;
        for (uint8_t s = 0; s < SLOT_COUNT; s++) {
          if (slotMap[s] >= 1 && slotMap[s] <= BOARD_COUNT) seen |= boardIdToBit(slotMap[s]);
        }
        if (seen == 0x07) memcpy(_config.slotToBoard, slotMap, SLOT_COUNT);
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
      if (cfgVer >= 3) {
        _config.wakeDelayMs     = clampU16(prefs.getUShort("wake_ms", 140), 80, 350);
        _config.dimSteps        = clampU8(prefs.getUChar("dim_st", 4), 2, 6);
        _config.stepDelayMs     = clampU16(prefs.getUShort("step_ms", 220), 160, 600);
        _config.preDimBeforeOff = prefs.getBool("pre_dim", true);
      }
    }
    prefs.end();
    for (uint8_t s = 0; s < SLOT_COUNT; s++) _curtains[s].dimLevel = _config.dimSteps;
  }

  void loadCuesFromFlash() {
    Preferences prefs;
    if (!prefs.begin("stagelight", true)) return;
    uint16_t count = prefs.getUShort("cue_cnt", 0);
    if (count > MAX_SHOW_CUES) count = MAX_SHOW_CUES;
    const uint8_t cueVer = prefs.getUChar("cue_ver", 1);

    uint16_t loaded = 0;
    for (uint8_t chunk = 0; chunk < NVS_CHUNK_COUNT && loaded < count; chunk++) {
      char keyName[12];
      snprintf(keyName, sizeof(keyName), "cues_%u", static_cast<unsigned int>(chunk));

      uint16_t expected = count - loaded;
      if (expected > CUES_PER_NVS_CHUNK) expected = CUES_PER_NVS_CHUNK;

      if (cueVer >= 2) {
        const size_t expectedBytes = expected * sizeof(ShowCue);
        if (prefs.getBytes(keyName, &_cues[loaded], expectedBytes) == expectedBytes) {
          loaded += expected;
        } else {
          break;
        }
      } else {
        // Seamless migration from v1.3 72-byte cues
        ShowCueV1 legacyBuf[CUES_PER_NVS_CHUNK];
        const size_t expectedBytes = expected * sizeof(ShowCueV1);
        if (prefs.getBytes(keyName, legacyBuf, expectedBytes) == expectedBytes) {
          for (uint16_t j = 0; j < expected; j++) {
            ShowCue& dst = _cues[loaded + j];
            memset(&dst, 0, sizeof(ShowCue));
            dst.timeMs          = legacyBuf[j].timeMs;
            dst.mask            = legacyBuf[j].mask;
            dst.keyIdx          = legacyBuf[j].keyIdx;
            dst.transition      = legacyBuf[j].transition;
            dst.modeSpeedSteps  = 0;
            dst.cycleCount      = 0;
            dst.cycleIntervalMs = DEFAULT_CYCLE_INTERVAL_MS;
            memcpy(dst.label, legacyBuf[j].label, CUE_LABEL_BYTES);
          }
          loaded += expected;
        } else {
          break;
        }
      }
    }

    _cueCount = loaded;
    for (uint16_t i = 0; i < _cueCount; i++) sanitizeCue(_cues[i]);
    sortCuesStable();
    prefs.end();
  }

  IrController&   _ir;
  UdpSyncManager& _udp;

  ShowCue       _cues[MAX_SHOW_CUES];
  uint16_t      _cueCount;
  PlaybackState _playback;
  unsigned long _runStartedMillis;
  uint32_t      _baseElapsedMs;
  uint16_t      _nextCueIdx;

  CurtainState      _curtains[SLOT_COUNT];
  CurtainTransition _trans[SLOT_COUNT];
  CurtainCycle      _cycles[SLOT_COUNT];
  StageConfig       _config;

  bool          _idActive;
  uint8_t       _idBoardId;
  uint8_t       _idStep;
  unsigned long _idNextStepMs;
};

#endif // STAGELIGHT_SHOW_ENGINE_H
