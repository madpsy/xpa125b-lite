// The controller: modes, band, the TX time limit, WiFi, and the latency figures the web page shows.
#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>

#include "ptt.h"
#include "settings.h"

namespace app {

void setup();
void loop();

// The live status, as the web page and /api/state show it.
void statusJson(JsonObject o);
// The recent transitions, oldest first.
void historyJson(JsonArray a);
void eventJson(const ptt::Event &e, JsonObject o);

// Changes from the main page (saved, so they survive a reboot). False with err set if refused.
bool setMode(Mode m, String &err);
bool setHybrid(bool on, String &err);
bool setManualBand(int meters, String &err);
// After the settings page saved new settings.
void settingsChanged(const Settings &before);

void resetStats();
void clearLockout();

// A firmware update: the amp is unkeyed and held off until it ends (failed) or the board restarts.
void beginUpdate();
void endUpdate();
void restartSoon();

}  // namespace app
