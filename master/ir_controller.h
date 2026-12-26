#ifndef STAGELIGHT_IR_CONTROLLER_H
#define STAGELIGHT_IR_CONTROLLER_H

#include <Arduino.h>
#include <IRsend.h>
#include "protocol.h"

// Non-blocking single-shot NEC IR controller.
// Sends strictly ONE clean 32-bit NEC frame (0 repeats) per command and
// enforces a non-blocking guard gap (IR_GUARD_GAP_MS) between consecutive
// transmissions so receivers wrapped directly on the IR LED never flicker.
class IrController {
public:
  static const uint8_t QUEUE_CAPACITY = 24;

  explicit IrController(uint16_t irPin)
    : _irsend(irPin),
      _head(0),
      _tail(0),
      _count(0),
      _lastSendMs(0),
      _hasSentOnce(false) {}

  void begin() {
    _irsend.begin();
    _head = 0;
    _tail = 0;
    _count = 0;
    _hasSentOnce = false;
  }

  // Enqueues a raw 32-bit NEC code. If the bus is idle and the guard gap has
  // elapsed, transmits immediately for lowest possible live-control latency.
  bool enqueueCode(uint32_t necCode) {
    if (necCode == 0) return false;

    const unsigned long now = millis();
    if (_count == 0 && (!_hasSentOnce || (now - _lastSendMs) >= IR_GUARD_GAP_MS)) {
      transmitNow(necCode, now);
      return true;
    }

    if (_count >= QUEUE_CAPACITY) {
      // Queue full: drop oldest item to keep live responsiveness
      _head = (_head + 1) % QUEUE_CAPACITY;
      _count--;
    }

    _queue[_tail] = necCode;
    _tail = (_tail + 1) % QUEUE_CAPACITY;
    _count++;
    return true;
  }

  bool enqueueKey(IrFamily family, uint8_t keyIdx) {
    if (keyIdx >= KEY_COUNT) return false;
    return enqueueCode(getIrCode(family, keyIdx));
  }

  // Call every loop() iteration — completely non-blocking.
  void update() {
    if (_count == 0) return;

    const unsigned long now = millis();
    if (_hasSentOnce && (now - _lastSendMs) < IR_GUARD_GAP_MS) {
      return;
    }

    uint32_t code = _queue[_head];
    _head = (_head + 1) % QUEUE_CAPACITY;
    _count--;
    transmitNow(code, now);
  }

  void clear() {
    _head = 0;
    _tail = 0;
    _count = 0;
  }

  uint8_t pendingCount() const {
    return _count;
  }

private:
  void transmitNow(uint32_t necCode, unsigned long now) {
    // Strictly single-shot NEC frame (0 repeats) to prevent LED floodlight flicker
    _irsend.sendNEC(necCode, IR_NEC_BITS, IR_NEC_REPEATS);
    _lastSendMs = now;
    _hasSentOnce = true;
  }

  IRsend _irsend;
  uint32_t _queue[QUEUE_CAPACITY];
  uint8_t _head;
  uint8_t _tail;
  uint8_t _count;
  unsigned long _lastSendMs;
  bool _hasSentOnce;
};

#endif // STAGELIGHT_IR_CONTROLLER_H
