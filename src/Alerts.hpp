#pragma once

#include <Arduino.h>
#include <bathcore/alerts.hpp>

#include <functional>
#include <mutex>

#include "ControlTask.hpp"

/**
 * Sends messages to a phone through ntfy.sh, a free service that passes on
 * whatever is posted to a channel. The channel's name works like a password.
 *
 * Everything happens in a task of its own. Without internet the messages wait.
 */
class Alerts {
public:
  struct State {
    bool configured;
    int waiting;
    String problem; // empty if the last one was sent
  };

  /** Without a channel nothing is sent. The two functions are called once per second. */
  void begin(const char *channel, std::function<ControlTask::Status()> status,
             std::function<bool()> platePower);

  void add(const char *title, const std::string &text, bool urgent = true);
  State state();

private:
  void loop();
  bool send(const bath::Alert &alert, String &problem);

  String _channel;
  std::function<ControlTask::Status()> _status;
  std::function<bool()> _platePower;
  bath::AlertWatch _watch; // used by the task only

  std::mutex _mutex; // guards what follows
  bath::AlertQueue _queue;
  String _problem;
};
