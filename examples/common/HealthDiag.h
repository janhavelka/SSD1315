/**
 * @file HealthDiag.h
 * @brief Verbose health diagnostic helpers for SSD1315 examples.
 *
 * Provides detailed logging of driver health state, counters, and
 * state transitions for debugging and monitoring.
 *
 * NOT part of the library API. Example-only.
 */

#pragma once

#include <Arduino.h>

#include "ssd1315/SSD1315.h"
#include "ssd1315/Status.h"
#include "examples/common/Log.h"

namespace diag {

/**
 * @brief Convert DriverState enum to human-readable string.
 */
inline const char* stateToString(SSD1315::DriverState state) {
  switch (state) {
    case SSD1315::DriverState::UNINIT:   return "UNINIT";
    case SSD1315::DriverState::READY:    return "READY";
    case SSD1315::DriverState::DEGRADED: return "DEGRADED";
    case SSD1315::DriverState::OFFLINE:  return "OFFLINE";
    default:                              return "UNKNOWN";
  }
}

/**
 * @brief Get state color indicator for terminal output.
 * @return ANSI color code string (green/yellow/red/gray)
 */
inline const char* stateColor(SSD1315::DriverState state) {
  switch (state) {
    case SSD1315::DriverState::READY:    return LOG_COLOR_GREEN;
    case SSD1315::DriverState::DEGRADED: return LOG_COLOR_YELLOW;
    case SSD1315::DriverState::OFFLINE:  return LOG_COLOR_RED;
    case SSD1315::DriverState::UNINIT:   return LOG_COLOR_GRAY;
    default:                              return LOG_COLOR_RESET;
  }
}

/// Reset ANSI color
inline const char* colorReset() { return LOG_COLOR_RESET; }

inline const char* boolColor(bool value) {
  return value ? LOG_COLOR_GREEN : LOG_COLOR_RED;
}

inline const char* successRateColor(float pct) {
  if (pct >= 99.9f) return LOG_COLOR_GREEN;
  if (pct >= 80.0f) return LOG_COLOR_YELLOW;
  return LOG_COLOR_RED;
}

inline const char* failureCountColor(uint32_t failures) {
  if (failures == 0U) return LOG_COLOR_GREEN;
  if (failures < 3U) return LOG_COLOR_YELLOW;
  return LOG_COLOR_RED;
}

inline const char* successCountColor(uint32_t successes) {
  return (successes > 0U) ? LOG_COLOR_GREEN : LOG_COLOR_GRAY;
}

inline const char* totalFailureColor(uint32_t failures) {
  return (failures == 0U) ? LOG_COLOR_GREEN : LOG_COLOR_RED;
}

/**
 * @brief Print a compact one-line health summary.
 */
inline void printHealthOneLine(SSD1315::SSD1315& display) {
  SSD1315::DriverState st = display.state();
  LOGI("Health: state=%s%s%s online=%s%s%s controlDirty=%s%s%s consecFail=%s%u%s ok=%s%lu%s fail=%s%lu%s",
       stateColor(st), stateToString(st), colorReset(),
       boolColor(display.isOnline()), display.isOnline() ? "true" : "false", colorReset(),
       boolColor(!display.controlStateDirty()),
       display.controlStateDirty() ? "true" : "false", colorReset(),
       failureCountColor(display.consecutiveFailures()), display.consecutiveFailures(), colorReset(),
       successCountColor(display.totalSuccess()), (unsigned long)display.totalSuccess(), colorReset(),
       totalFailureColor(display.totalFailures()), (unsigned long)display.totalFailures(), colorReset());
}

/**
 * @brief Print detailed verbose health diagnostics.
 */
inline void printHealthVerbose(SSD1315::SSD1315& display) {
  SSD1315::DriverState st = display.state();
  SSD1315::Status lastErr = display.lastError();
  uint32_t now = millis();

  const bool online = display.isOnline();
  const uint32_t totalSuccess = display.totalSuccess();
  const uint32_t totalFailures = display.totalFailures();
  const uint64_t total = static_cast<uint64_t>(totalSuccess) + totalFailures;
  const float successRate = (total > 0) ? (100.0f * totalSuccess / total) : 0.0f;

  LOG_SERIAL.println();
  LOGI("=== Driver Health ===");
  LOGI("  State: %s%s%s", stateColor(st), stateToString(st), colorReset());
  LOGI("  Online: %s%s%s", boolColor(online), online ? "true" : "false", colorReset());
  LOGI("  Control state dirty: %s%s%s",
       boolColor(!display.controlStateDirty()),
       display.controlStateDirty() ? "true" : "false",
       colorReset());
  if (display.controlStateDirty()) {
    SSD1315::Status controlErr = display.controlStateError();
    LOGI("  Control state error: %s%s%s detail=%ld msg=%s",
         LOG_COLOR_RED,
         SSD1315::toString(controlErr.code),
         colorReset(),
         (long)controlErr.detail,
         controlErr.msg ? controlErr.msg : "(null)");
  }
  LOGI("  Consecutive failures: %s%u%s",
       failureCountColor(display.consecutiveFailures()),
       display.consecutiveFailures(),
       colorReset());
  LOGI("  Total success: %s%lu%s",
       successCountColor(totalSuccess),
       (unsigned long)totalSuccess,
       colorReset());
  LOGI("  Total failures: %s%lu%s",
       totalFailureColor(totalFailures),
       (unsigned long)totalFailures,
       colorReset());
  LOGI("  Success rate: %s%.1f%%%s", successRateColor(successRate), successRate, colorReset());

  LOGI("=== Timestamps ===");
  
  uint32_t lastOk = display.lastOkMs();
  uint32_t lastFail = display.lastErrorMs();
  
  if (lastOk > 0) {
    LOGI("  Last success: %lu ms ago (at %lu ms)",
         (unsigned long)(now - lastOk), (unsigned long)lastOk);
  } else {
    LOGI("  Last success: never");
  }
  
  if (lastFail > 0) {
    LOGI("  Last failure: %lu ms ago (at %lu ms)",
         (unsigned long)(now - lastFail), (unsigned long)lastFail);
  } else {
    LOGI("  Last failure: never");
  }
  LOGI("=== Last Error ===");
  
  if (lastErr.ok()) {
    LOGI("  Last error: %snone%s", LOG_COLOR_GREEN, colorReset());
  } else {
    LOGI("  Code: %s%s%s", LOG_COLOR_RED, SSD1315::toString(lastErr.code), colorReset());
    LOGI("  Detail: %ld", (long)lastErr.detail);
    LOGI("  Message: %s", lastErr.msg ? lastErr.msg : "(null)");
  }
  LOG_SERIAL.println();
}

/**
 * @brief Print health changes with before/after comparison.
 */
struct HealthSnapshot {
  SSD1315::DriverState state;
  uint8_t consecutiveFailures;
  uint32_t totalSuccess;
  uint32_t totalFailures;
  
  void capture(SSD1315::SSD1315& display) {
    state = display.state();
    consecutiveFailures = display.consecutiveFailures();
    totalSuccess = display.totalSuccess();
    totalFailures = display.totalFailures();
  }
};

/**
 * @brief Compare two snapshots and print differences.
 */
inline void printHealthDiff(const HealthSnapshot& before, const HealthSnapshot& after) {
  bool changed = false;
  
  if (before.state != after.state) {
    LOGI("  State: %s%s%s -> %s%s%s",
         stateColor(before.state), stateToString(before.state), colorReset(),
         stateColor(after.state), stateToString(after.state), colorReset());
    changed = true;
  }
  
  if (before.consecutiveFailures != after.consecutiveFailures) {
    const bool improved = after.consecutiveFailures < before.consecutiveFailures;
    const char* color = improved ? LOG_COLOR_GREEN : LOG_COLOR_RED;
    LOGI("  ConsecFail: %s%u -> %u%s",
         color,
         before.consecutiveFailures,
         after.consecutiveFailures,
         colorReset());
    changed = true;
  }
  
  if (before.totalSuccess != after.totalSuccess) {
    LOGI("  TotalOK: %lu -> %s%lu (+%lu)%s",
         (unsigned long)before.totalSuccess,
         LOG_COLOR_GREEN,
         (unsigned long)after.totalSuccess,
         (unsigned long)(after.totalSuccess - before.totalSuccess),
         colorReset());
    changed = true;
  }
  
  if (before.totalFailures != after.totalFailures) {
    LOGI("  TotalFail: %lu -> %s%lu (+%lu)%s",
         (unsigned long)before.totalFailures,
         LOG_COLOR_RED,
         (unsigned long)after.totalFailures,
         (unsigned long)(after.totalFailures - before.totalFailures),
         colorReset());
    changed = true;
  }
  
  if (!changed) {
    LOGI("  (no changes)");
  }
}

/**
 * @brief Continuously monitor health with periodic logging.
 * Call from loop() for real-time monitoring.
 */
class HealthMonitor {
public:
  /**
   * @brief Initialize monitor with logging interval.
   * @param intervalMs Periodic report interval in ms (0 = state transitions only)
   */
  void begin(uint32_t intervalMs = 1000) {
    _intervalMs = intervalMs;
    _lastLogMs = 0;
    _lastState = SSD1315::DriverState::UNINIT;
  }
  
  /**
   * @brief Check and optionally log health changes.
   * @param display Display instance to monitor
   * @param forceLog If true, always log even if no change
   */
  void tick(SSD1315::SSD1315& display, bool forceLog = false) {
    const uint32_t now = millis();
    const SSD1315::DriverState currentState = display.state();
    if (currentState != _lastState) {
      LOGI("[HEALTH] State transition: %s%s%s -> %s%s%s",
           stateColor(_lastState), stateToString(_lastState), colorReset(),
           stateColor(currentState), stateToString(currentState), colorReset());
      _lastState = currentState;
    }

    // State changes must not postpone periodic reports.
    if (forceLog || (_intervalMs > 0 && now - _lastLogMs >= _intervalMs)) {
      printHealthOneLine(display);
      _lastLogMs = now;
    }
  }
  
private:
  uint32_t _intervalMs = 1000;
  uint32_t _lastLogMs = 0;
  SSD1315::DriverState _lastState = SSD1315::DriverState::UNINIT;
};

}  // namespace diag
