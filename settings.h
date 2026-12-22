// The user's settings: one versioned JSON file on LittleFS (/settings.json), written atomically (a temporary file
// renamed over the old one, so a power cut mid-save leaves the previous settings, never a broken file). Nothing
// user-specific is compiled into the firmware.
#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>

enum class Mode : uint8_t { NONE, HERMES, RIGCTL, MANUAL };

const char *modeName(Mode m);
bool parseMode(const char *s, Mode &out);

struct Settings {
  // Network
  String wifi_ssid;
  String wifi_password;
  String hostname = "xpa125b";
  String admin_password;  // empty: no login needed for changes

  // Operation (also saved when changed from the main page, so they survive a reboot)
  Mode mode = Mode::NONE;
  bool hybrid = false;       // rigctl: PTT from the TX line, frequency and mode from rigctl
  uint8_t manual_band = 0;   // manual mode's band in meters (0: none)

  // rigctl
  String rigctl_host;
  uint16_t rigctl_port = 4532;
  uint16_t rigctl_timeout_ms = 500;  // no reply for this long: reconnect (and unkey, if rigctl keyed the amp)
  uint16_t rigctl_gap_ms = 50;       // least time between PTT polls (0: poll again as soon as each reply arrives)
  uint16_t rigctl_slow_ms = 250;     // how often frequency and mode are read

  // PTT
  uint16_t debounce_ms = 20;
  uint16_t tx_to_rx_delay_ms = 0;
  uint16_t tx_limit_s = 300;  // 0: no limit
  uint16_t tx_block_s = 60;
};

namespace settings {

extern Settings cur;

// Mounts LittleFS and loads the settings (defaults for anything missing or invalid).
void begin();
// Saves now. False if the filesystem refused.
bool save();
// Saves after changes have stopped for a moment (call from the loop), sparing the flash a write per click.
void markDirty();
void loop();

// The settings as JSON. The WiFi and admin passwords are never included, only whether they're set.
void toJson(JsonObject o);
// Applies the keys present in `in` to `s`, validating each. False with `err` set on the first invalid value (then `s`
// is unchanged). Passwords: absent or null keeps the current one; a string replaces it.
bool fromJson(JsonObjectConst in, Settings &s, String &err);

// Deletes the settings file (factory reset at the next boot).
void erase();

}  // namespace settings
