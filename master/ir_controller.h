#ifndef STAGELIGHT_IR_CONTROLLER_H
#define STAGELIGHT_IR_CONTROLLER_H

#include <Arduino.h>
#include <IRsend.h>
#include "protocol.h"

// Non-blocking single-shot NEC IR controller.
// - Drives IR pin LOW at boot so NPN transistor never saturates floodlight receiver.
// - Defers transmission out of HTTP/UDP handlers (~12ms settle) so Wi-Fi TX
//   interrupts finish before bit-banging the 67.5ms NEC frame.
// - Measures recovery cooldown strictly AFTER irsend.sendNEC() completes:
//   * 160ms guard gap after normal commands
//   * configurable post-ON wake-up gap (default 140ms) after KEY_ON
class IrController {
public:
  static const uint8_t  QUEUE_CAPACITY     = 24;
  static const uint16_t WIFI_SETTLE_GAP_MS = 12;

  struct QueueItem {
    uint32_t code;
    uint8_t  keyIdx;
  };

  explicit IrController(uint16_t irPin)
    : _irPin(irPin),
      _irsend(irPin),
      _head(0),
      _tail(0),
      _count(0),
      _lastSendEndMs(0),
      _settleUntilMs(0),
      _requiredGapMs(IR_GUARD_GAP_MS),
      _postOnGapMs(IR_POST_ON_GAP_MS),
      _hasSentOnce(false) {}

  void setPostOnGapMs(uint16_t ms) {
    if (ms < 80) ms = 80;
    if (ms > 350) ms = 350;
    _postOnGapMs = ms;
  }

  void begin() {
    pinMode(_irPin, OUTPUT);
    digitalWrite(_irPin, LOW);
    _irsend.begin();
    _head = 0;
    _tail = 0;
    _count = 0;
    _lastSendEndMs = 0;
    _settleUntilMs = 0;
    _requiredGapMs = IR_GUARD_GAP_MS;
    _hasSentOnce = false;
  }

  bool enqueueKey(IrFamily family, uint8_t keyIdx) {
    if (keyIdx >= KEY_COUNT) return false;
    return enqueueCode(getIrCode(family, keyIdx), keyIdx);
  }

  // Always enqueues non-blockingly so HTTP/UDP packets flush before IR bit-banging.
  bool enqueueCode(uint32_t necCode, uint8_t keyIdx = KEY_WHITE) {
    if (necCode == 0) return false;

    const unsigned long now = millis();
    if (_count == 0) {
      _settleUntilMs = now + WIFI_SETTLE_GAP_MS;
    }

    if (_count >= QUEUE_CAPACITY) {
      _head = (_head + 1) % QUEUE_CAPACITY;
      _count--;
    }

    _queue[_tail].code   = necCode;
    _queue[_tail].keyIdx = keyIdx;
    _tail = (_tail + 1) % QUEUE_CAPACITY;
    _count++;
    return true;
  }

  // Call every loop() iteration — completely non-blocking.
  void update() {
    if (_count == 0) return;

    const unsigned long now = millis();
    if (static_cast<long>(now - _settleUntilMs) < 0) {
      return;
    }
    if (_hasSentOnce && (now - _lastSendEndMs) < _requiredGapMs) {
      return;
    }

    const QueueItem item = _queue[_head];
    _head = (_head + 1) % QUEUE_CAPACITY;
    _count--;
    transmitNow(item.code, item.keyIdx);
  }

  void clear() {
    _head = 0;
    _tail = 0;
    _count = 0;
  }

  uint8_t pendingCount() const {
    return _count;
  }

  unsigned long getRequiredGapMs() const {
    return _requiredGapMs;
  }

private:
  void transmitNow(uint32_t necCode, uint8_t keyIdx) {
    // Strictly single-shot NEC frame (0 repeats) to prevent floodlight flicker
    _irsend.sendNEC(necCode, IR_NEC_BITS, IR_NEC_REPEATS);
    digitalWrite(_irPin, LOW); // Guarantee LED stays strictly OFF after frame
    // CRITICAL: Capture timestamp AFTER sendNEC() (~67.5ms) completes!
    _lastSendEndMs = millis();
    _requiredGapMs = (keyIdx == KEY_ON) ? _postOnGapMs : IR_GUARD_GAP_MS;
    _hasSentOnce   = true;
  }

  uint16_t _irPin;
  IRsend _irsend;
  QueueItem _queue[QUEUE_CAPACITY];
  uint8_t _head;
  uint8_t _tail;
  uint8_t _count;
  unsigned long _lastSendEndMs;
  unsigned long _settleUntilMs;
  unsigned long _requiredGapMs;
  unsigned long _postOnGapMs;
  bool _hasSentOnce;
};

#endif // STAGELIGHT_IR_CONTROLLER_H
