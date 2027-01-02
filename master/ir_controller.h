#ifndef STAGELIGHT_IR_CONTROLLER_H
#define STAGELIGHT_IR_CONTROLLER_H

#include <Arduino.h>
#include <IRsend.h>
#include "protocol.h"

// Non-blocking single-shot NEC IR controller.
// - On ESP32: uses hardware LEDC PWM for an exact, crystal-locked 38,000 Hz
//   carrier (33% duty) so ESP32 Core 3.x's slower digitalWrite() HAL never
//   drifts the carrier frequency out of the floodlight receiver's 38kHz filter.
// - Keeps IR pin strictly LOW at boot and after every frame.
// - Measures recovery cooldown strictly AFTER the 67.5ms NEC frame completes:
//   * 160ms guard gap after normal commands
//   * configurable post-ON wake-up gap (default 140ms) after KEY_ON
class IrController {
public:
  static const uint8_t  QUEUE_CAPACITY     = 24;
  static const uint32_t IR_CARRIER_HZ      = 38000UL;
  static const uint8_t  IR_LEDC_RES_BITS   = 8;
  static const uint8_t  IR_LEDC_DUTY_ON    = 85;  // ~33% duty cycle
  static const uint8_t  IR_LEDC_CHANNEL_V2 = 0;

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
      _requiredGapMs(IR_GUARD_GAP_MS),
      _postOnGapMs(IR_POST_ON_GAP_MS),
      _hasSentOnce(false) {}

  void setPostOnGapMs(uint16_t ms) {
    if (ms < 80) ms = 80;
    if (ms > 350) ms = 350;
    _postOnGapMs = ms;
  }

  void begin() {
#if defined(ESP32)
  #if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
    ledcAttach(static_cast<uint8_t>(_irPin), IR_CARRIER_HZ, IR_LEDC_RES_BITS);
    ledcWrite(static_cast<uint8_t>(_irPin), 0);
  #else
    ledcSetup(IR_LEDC_CHANNEL_V2, IR_CARRIER_HZ, IR_LEDC_RES_BITS);
    ledcAttachPin(static_cast<uint8_t>(_irPin), IR_LEDC_CHANNEL_V2);
    ledcWrite(IR_LEDC_CHANNEL_V2, 0);
  #endif
#else
    pinMode(_irPin, OUTPUT);
    digitalWrite(_irPin, LOW);
    _irsend.begin();
#endif
    _head = 0;
    _tail = 0;
    _count = 0;
    _lastSendEndMs = 0;
    _requiredGapMs = IR_GUARD_GAP_MS;
    _hasSentOnce = false;
  }

  bool enqueueKey(IrFamily family, uint8_t keyIdx) {
    if (keyIdx >= KEY_COUNT) return false;
    return enqueueCode(getIrCode(family, keyIdx), keyIdx);
  }

  // Transmits immediately when bus is idle & cooldown elapsed; otherwise queues.
  bool enqueueCode(uint32_t necCode, uint8_t keyIdx = KEY_WHITE) {
    if (necCode == 0) return false;

    const unsigned long now = millis();
    if (_count == 0 && (!_hasSentOnce || (now - _lastSendEndMs) >= _requiredGapMs)) {
      transmitNow(necCode, keyIdx);
      return true;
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
#if defined(ESP32)
  inline void carrierOn() {
  #if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
    ledcWrite(static_cast<uint8_t>(_irPin), IR_LEDC_DUTY_ON);
  #else
    ledcWrite(IR_LEDC_CHANNEL_V2, IR_LEDC_DUTY_ON);
  #endif
  }

  inline void carrierOff() {
  #if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
    ledcWrite(static_cast<uint8_t>(_irPin), 0);
  #else
    ledcWrite(IR_LEDC_CHANNEL_V2, 0);
  #endif
  }

  void sendNecHardware(uint32_t necCode) {
    // Standard 32-bit NEC frame (MSB first, single-shot, 0 repeats)
    carrierOn();  delayMicroseconds(9000);
    carrierOff(); delayMicroseconds(4500);
    for (int8_t bit = 31; bit >= 0; bit--) {
      carrierOn();  delayMicroseconds(560);
      carrierOff(); delayMicroseconds(((necCode >> bit) & 1UL) ? 1690 : 560);
    }
    carrierOn();  delayMicroseconds(560);
    carrierOff();
  }
#endif

  void transmitNow(uint32_t necCode, uint8_t keyIdx) {
#if defined(ESP32)
    sendNecHardware(necCode);
#else
    // Strictly single-shot NEC frame (0 repeats) to prevent floodlight flicker
    _irsend.sendNEC(necCode, IR_NEC_BITS, IR_NEC_REPEATS);
    digitalWrite(_irPin, LOW);
#endif
    // CRITICAL: Capture timestamp AFTER the ~67.5ms NEC frame completes!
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
  unsigned long _requiredGapMs;
  unsigned long _postOnGapMs;
  bool _hasSentOnce;
};

#endif // STAGELIGHT_IR_CONTROLLER_H
