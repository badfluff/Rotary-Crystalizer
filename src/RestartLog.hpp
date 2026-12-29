#pragma once

#include <Arduino.h>
#include <bathcore/restart_history.hpp>

/**
 * Remembers why the board restarted and how long it had been running.
 *
 * Every second it leaves a note in memory that survives a crash, but not a
 * power cut. For power cuts it also saves the note to flash every 10 minutes.
 */
class RestartLog {
public:
  /** Reads the notes of the previous run. Call once in setup(). */
  void begin();

  /** Call often from loop(). */
  void update();

  /** How many times the board has started, and why it did so this time. */
  uint32_t starts() const { return _history.total(); }
  const bath::Restart &latest() const { return _history.newest(0); }

  /** Three crashes within 10 minutes. */
  bool keepsCrashing() const { return _history.keeps_crashing(); }

  /** The last restarts, for the page. */
  String json() const;

private:
  static constexpr uint32_t SAVE_EVERY_S = 600;

  bath::RestartHistory _history; // doesn't change after begin()
  uint32_t _notedAt_s = 0;
  uint32_t _savedAt_s = 0;
};
