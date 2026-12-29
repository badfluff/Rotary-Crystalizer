#pragma once

#include "ControlTask.hpp"
#include "ProbeBus.hpp"

/** Serves the page and passes its commands on to the control task. */
void startWebPage(ControlTask &control, ProbeBus &probes);

/** Sends the latest state to every open page and logger. */
void broadcastState();
