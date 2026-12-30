#pragma once

#include "ControlTask.hpp"
#include "LogStore.hpp"
#include "ProbeBus.hpp"
#include "RestartLog.hpp"

/**
 * The addresses under /api, for the log server and the backup page, and the
 * page itself. Answers and requests are JSON, except for the log.
 *
 * Anyone on the Wi-Fi can look; every change needs the password, in the header
 * X-Password.
 */
void startWebApi(ControlTask &control, ProbeBus &probes, const RestartLog &restarts, LogStore &log,
                 const char *password);
