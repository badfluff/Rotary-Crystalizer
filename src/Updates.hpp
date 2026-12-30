#pragma once

#include <Arduino.h>
#include <bathcore/update_trial.hpp>

#include <atomic>

/**
 * Takes new firmware or a new page from PlatformIO over Wi-Fi, with the command
 * password. The flash has room for two versions. If the new one doesn't work,
 * the board goes back to the previous one.
 */
class Updates {
public:
  /** Call once in setup(). */
  void begin(const char *password);

  /**
   * Call often from loop(). During an upload it returns only at the end.
   * @param allowed false during a run, then uploads get no answer
   * @param works   is everything fine? Decides whether new firmware may stay
   */
  void update(bool wifi, bool allowed, bool works);

  /** An upload is being received, so no run may start. */
  bool busy() const { return _busy; }

  /** Identifies the firmware: the start of the checksum of the built file. */
  const char *version() const { return _version; }
  bool onTrial() const { return _onTrial; }
  /** The last update didn't work, and this is the version before it. */
  bool wentBack() const { return _wentBack; }

private:
  void judge(bool works);

  std::atomic<bool> _busy{false};
  std::atomic<bool> _onTrial{false};
  bool _wentBack = false;
  bool _listening = false;
  char _version[9] = "";
  bath::UpdateTrial _trial;
};
