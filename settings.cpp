#include "settings.h"

#include <LittleFS.h>

#include "logic.h"

namespace {
const char *PATH = "/settings.json";
const char *TMP = "/settings.tmp";
const int VERSION = 1;
const uint32_t SAVE_AFTER_MS = 1500;

bool dirty = false;
uint32_t dirty_at = 0;

template <typename T>
bool range(JsonObjectConst in, const char *key, T &out, long lo, long hi, String &err) {
  JsonVariantConst v = in[key];
  if (v.isNull()) return true;
  if (!v.is<long>() || v.as<long>() < lo || v.as<long>() > hi) {
    err = String(key) + " must be a whole number from " + lo + " to " + hi;
    return false;
  }
  out = (T)v.as<long>();
  return true;
}

bool text(JsonObjectConst in, const char *key, String &out, size_t max, String &err) {
  JsonVariantConst v = in[key];
  if (v.isNull()) return true;
  if (!v.is<const char *>() || strlen(v.as<const char *>()) > max) {
    err = String(key) + " must be text of at most " + max + " characters";
    return false;
  }
  out = v.as<const char *>();
  return true;
}

bool flag(JsonObjectConst in, const char *key, bool &out, String &err) {
  JsonVariantConst v = in[key];
  if (v.isNull()) return true;
  if (!v.is<bool>()) {
    err = String(key) + " must be true or false";
    return false;
  }
  out = v.as<bool>();
  return true;
}

bool validHostname(const String &h) {
  if (h.length() == 0 || h.length() > 32) return false;
  for (size_t i = 0; i < h.length(); i++) {
    char c = h[i];
    if (!(isalnum((unsigned char)c) || (c == '-' && i != 0 && i != h.length() - 1))) return false;
  }
  return true;
}
}  // namespace

const char *modeName(Mode m) {
  switch (m) {
    case Mode::NONE: return "none";
    case Mode::HERMES: return "hermes";
    case Mode::RIGCTL: return "rigctl";
    case Mode::MANUAL: return "manual";
  }
  return "none";
}

bool parseMode(const char *s, Mode &out) {
  if (!s) return false;
  const Mode all[] = {Mode::NONE, Mode::HERMES, Mode::RIGCTL, Mode::MANUAL};
  for (Mode m : all) {
    if (strcmp(s, modeName(m)) == 0) {
      out = m;
      return true;
    }
  }
  return false;
}

namespace settings {

Settings cur;

void toJson(JsonObject o) {
  o["version"] = VERSION;
  o["wifi_ssid"] = cur.wifi_ssid;
  o["wifi_password_set"] = cur.wifi_password.length() > 0;
  o["hostname"] = cur.hostname;
  o["admin_password_set"] = cur.admin_password.length() > 0;
  o["mode"] = modeName(cur.mode);
  o["hybrid"] = cur.hybrid;
  o["manual_band"] = cur.manual_band;
  o["rigctl_host"] = cur.rigctl_host;
  o["rigctl_port"] = cur.rigctl_port;
  o["rigctl_timeout_ms"] = cur.rigctl_timeout_ms;
  o["rigctl_gap_ms"] = cur.rigctl_gap_ms;
  o["rigctl_slow_ms"] = cur.rigctl_slow_ms;
  o["debounce_ms"] = cur.debounce_ms;
  o["tx_to_rx_delay_ms"] = cur.tx_to_rx_delay_ms;
  o["tx_limit_s"] = cur.tx_limit_s;
  o["tx_block_s"] = cur.tx_block_s;
}

bool fromJson(JsonObjectConst in, Settings &out, String &err) {
  Settings s = out;
  JsonVariantConst m = in["mode"];
  if (!m.isNull() && !parseMode(m.as<const char *>(), s.mode)) {
    err = "mode must be none, hermes, rigctl or manual";
    return false;
  }
  if (!text(in, "wifi_ssid", s.wifi_ssid, 32, err)) return false;
  if (!text(in, "wifi_password", s.wifi_password, 63, err)) return false;
  if (s.wifi_password.length() > 0 && s.wifi_password.length() < 8) {
    err = "wifi_password must be at least 8 characters (or empty for an open network)";
    return false;
  }
  if (!text(in, "hostname", s.hostname, 32, err)) return false;
  if (!validHostname(s.hostname)) {
    err = "hostname may use only letters, digits and inner hyphens (1-32)";
    return false;
  }
  if (!text(in, "admin_password", s.admin_password, 64, err)) return false;
  if (!flag(in, "hybrid", s.hybrid, err)) return false;
  if (!range(in, "manual_band", s.manual_band, 0, 160, err)) return false;
  if (s.manual_band != 0 && logic::bandForMeters(s.manual_band).meters == 0) {
    err = "manual_band must be one of the amp's bands (160, 80, 60, 40, 30, 20, 17, 15, 12, 11, 10, 6) or 0";
    return false;
  }
  if (!text(in, "rigctl_host", s.rigctl_host, 63, err)) return false;
  s.rigctl_host.trim();
  if (!range(in, "rigctl_port", s.rigctl_port, 1, 65535, err)) return false;
  if (!range(in, "rigctl_timeout_ms", s.rigctl_timeout_ms, 50, 10000, err)) return false;
  if (!range(in, "rigctl_gap_ms", s.rigctl_gap_ms, 0, 1000, err)) return false;
  if (!range(in, "rigctl_slow_ms", s.rigctl_slow_ms, 50, 10000, err)) return false;
  if (!range(in, "debounce_ms", s.debounce_ms, 0, 500, err)) return false;
  if (!range(in, "tx_to_rx_delay_ms", s.tx_to_rx_delay_ms, 0, 2000, err)) return false;
  if (!range(in, "tx_limit_s", s.tx_limit_s, 0, 3600, err)) return false;
  if (!range(in, "tx_block_s", s.tx_block_s, 0, 3600, err)) return false;
  out = s;
  return true;
}

void begin() {
  if (!LittleFS.begin()) {
    Serial.println(F("settings: LittleFS mount failed, formatting"));
    LittleFS.format();
    LittleFS.begin();
  }
  // A save interrupted after writing the temporary file but before the rename: the old file is still whole.
  if (LittleFS.exists(TMP)) LittleFS.remove(TMP);
  File f = LittleFS.open(PATH, "r");
  if (!f) {
    Serial.println(F("settings: none saved, using defaults"));
    return;
  }
  JsonDocument doc;
  DeserializationError e = deserializeJson(doc, f);
  f.close();
  if (e || !doc.is<JsonObject>()) {
    Serial.printf("settings: %s unreadable (%s), using defaults\n", PATH, e.c_str());
    return;
  }
  // Fields are applied one by one, so one bad value (say, from a newer firmware) doesn't lose the rest.
  JsonObjectConst in = doc.as<JsonObjectConst>();
  Settings s;
  for (JsonPairConst kv : in) {
    JsonDocument one;
    one[kv.key()] = kv.value();
    String err;
    if (strcmp(kv.key().c_str(), "version") != 0 && !fromJson(one.as<JsonObjectConst>(), s, err)) {
      Serial.printf("settings: ignoring %s\n", err.c_str());
    }
  }
  // The passwords are stored (they aren't sent to the browser).
  if (in["wifi_password"].is<const char *>()) s.wifi_password = in["wifi_password"].as<const char *>();
  if (in["admin_password"].is<const char *>()) s.admin_password = in["admin_password"].as<const char *>();
  cur = s;
  Serial.printf("settings: loaded (mode %s)\n", modeName(cur.mode));
}

bool save() {
  dirty = false;
  JsonDocument doc;
  toJson(doc.to<JsonObject>());
  doc.remove("wifi_password_set");
  doc.remove("admin_password_set");
  doc["wifi_password"] = cur.wifi_password;
  doc["admin_password"] = cur.admin_password;
  File f = LittleFS.open(TMP, "w");
  if (!f) return false;
  size_t n = serializeJson(doc, f);
  f.close();
  if (n == 0 || !LittleFS.rename(TMP, PATH)) {
    LittleFS.remove(TMP);
    Serial.println(F("settings: save failed"));
    return false;
  }
  return true;
}

void markDirty() {
  dirty = true;
  dirty_at = millis();
}

void loop() {
  if (dirty && millis() - dirty_at >= SAVE_AFTER_MS) save();
}

void erase() {
  LittleFS.remove(PATH);
  LittleFS.remove(TMP);
}

}  // namespace settings
