#pragma once

#include "ControlTask.hpp"
#include "LogStore.hpp"
#include "ProbeBus.hpp"
#include "RestartLog.hpp"

/**
 * Serves the page and passes its commands on to the control task. Anyone on the
 * Wi-Fi can look; every change needs the password, in the header X-Password.
 */
void startWebPage(ControlTask &control, ProbeBus &probes, const RestartLog &restarts,
                  LogStore &log, const char *password);

/** Sends the latest state to every open page and logger. */
void broadcastState();
