// Copy this file to Secrets.hpp and fill in your own values. Git ignores Secrets.hpp.
#pragma once

static const char *WIFI_SSID_STR = "your-ssid";
static const char *WIFI_PASSWORD_STR = "your-password";

// The page asks for this before it changes anything. At least 8 characters.
#define COMMAND_PASSWORD "choose-a-password"

// Alerts for your phone: install the ntfy app and subscribe to this channel. Anyone who knows the name
// can read and write there, so make up a long random one, only letters and digits. "" for no alerts.
#define NTFY_CHANNEL ""
