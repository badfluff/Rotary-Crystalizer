#pragma once

#include "Alerts.hpp"
#include "ControlTask.hpp"
#include "LogStore.hpp"
#include "ProbeBus.hpp"
#include "RestartLog.hpp"
#include "RunStore.hpp"
#include "SmartPlug.hpp"
#include "Updates.hpp"

/**
 * The addresses under /api, for the log server and the backup page, and the
 * page itself. Answers and requests are JSON, except for the log.
 *
 * Anyone on the Wi-Fi can look; every change needs the password, in the header
 * X-Password.
 */
void startWebApi(ControlTask &control, ProbeBus &probes, const RestartLog &restarts, LogStore &log,
                 RunStore &runs, SmartPlug &plug, Alerts &alerts, const Updates &updates,
                 const char *password);
