/// @file Arduino.h
/// @brief Minimal Arduino stub for native testing
#pragma once

#include <cstdint>

static constexpr uint8_t LOW = 0;
static constexpr uint8_t HIGH = 1;
static constexpr uint8_t INPUT_PULLUP = 0x02;
static constexpr uint8_t OUTPUT = 0x03;
static constexpr uint8_t OUTPUT_OPEN_DRAIN = 0x13;

extern uint32_t gMillis;
extern uint32_t gMicros;

inline uint32_t millis() { return gMillis; }
inline uint32_t micros() { return gMicros; }
inline void delay(uint32_t ms) { gMillis += ms; gMicros += ms * 1000U; }
inline void delayMicroseconds(uint32_t us) { gMicros += us; }
inline void yield() {}
struct ArduinoStubPin {
  uint8_t mode = INPUT_PULLUP;
  uint8_t level = HIGH;
  bool heldLow = false;
  uint32_t lowReadsRemaining = 0;
};
inline ArduinoStubPin arduinoStubPins[64];
inline uint32_t arduinoStubActiveHighWrites = 0;
inline void resetArduinoStubPins() {
  for (auto& pin : arduinoStubPins) pin = ArduinoStubPin{};
  arduinoStubActiveHighWrites = 0;
}
inline void pinMode(int pin, uint8_t mode) {
  arduinoStubPins[pin].mode = mode;
}
inline void digitalWrite(int pin, uint8_t value) {
  auto& state = arduinoStubPins[pin];
  state.level = value;
  if (value == HIGH && state.mode == OUTPUT) ++arduinoStubActiveHighWrites;
}
inline int digitalRead(int pin) {
  auto& state = arduinoStubPins[pin];
  if (state.heldLow) return LOW;
  if (state.lowReadsRemaining > 0) {
    --state.lowReadsRemaining;
    return LOW;
  }
  return state.level;
}
