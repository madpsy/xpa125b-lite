#include "app.h"

#include <ESP8266WiFi.h>
#include <ESP8266mDNS.h>
#include <SoftwareSerial.h>

#include "logic.h"
#include "rigctl.h"
#include "web.h"

namespace app {
namespace {

constexpr uint8_t BAND_PIN = D2;        // XPA125B band voltage (PWM through the controller's RC filter)
constexpr uint8_t HERMES_RX_PIN = D6;   // from the Hermes-Lite's UART TX
constexpr uint8_t HERMES_TX_PIN = D7;
constexpr uint32_t PWM_HZ = 30000;
constexpr uint32_t WIFI_FALLBACK_MS = 20000;  // no WiFi this long after boot: start the setup access point
constexpr uint32_t AP_IDLE_OFF_MS = 120000;   // WiFi back and nobody on the setup AP this long: stop it
constexpr uint32_t BAND_SETTLE_MS = 100;      // keying refused this long after a band change (RC filter, amp relays)
const char *AP_SSID = "xpa125b-setup";

SoftwareSerial hermes;
bool hermes_on = false;
logic::FaParser fa;
uint32_t hermes_last_ms = 0;

logic::TxGuard guard;
bool updating = false;
uint32_t restart_at = 0;  // 0: no restart due; keying is held off while one is

uint8_t band = 0;         // applied band (meters, 0: none)
uint32_t band_settle_until = 0;  // millis(); 0: settled
uint8_t band_wanted = 0;  // what the frequency or manual choice says (applied once unkeyed)
uint32_t hz = 0;          // last frequency seen (Hermes or rigctl)

bool ap_on = false;
uint32_t ap_idle_since = 0;
bool mdns_on = false;

// Latency statistics per source and direction.
logic::Stat st_line_on, st_line_off, st_rig_on, st_rig_off, st_rig_detect;

constexpr uint8_t HISTORY = 24;
ptt::Event history[HISTORY];
uint8_t history_n = 0;
uint8_t history_head = 0;

bool lineKeys(Mode m, bool hybrid) { return m == Mode::HERMES || m == Mode::MANUAL || (m == Mode::RIGCTL && hybrid); }
bool rigKeys(Mode m, bool hybrid) { return m == Mode::RIGCTL && !hybrid; }

void updateGate();

// The amp follows the radio's band. Keying is refused first; if the amp is keyed it's unkeyed (an over on the wrong
// band's filter is the worse harm than its relays switching once); then the band voltage changes, and keying stays
// refused while it settles.
void applyBand() {
  if (band_wanted == band) return;
  ptt::holdOff(logic::Refusal::BAND);
  // Unknown (no frequency, the link lost) isn't a different band: an over in progress carries on on the band it has,
  // new keying is refused, and the band voltage goes once the amp lets go (this is called again from the loop).
  if (band_wanted == 0 && ptt::output()) return;
  if (ptt::output()) {
    ptt::forceOff(ptt::Source::BAND);
    Serial.printf("band change %u -> %u m while keyed: unkeyed\n", band, band_wanted);
  }
  band = band_wanted;
  analogWrite(BAND_PIN, logic::bandForMeters(band).pwm);
  band_settle_until = millis() + BAND_SETTLE_MS;
  if (band_settle_until == 0) band_settle_until = 1;
  Serial.printf("band %u m\n", band);
  updateGate();
}

void setFrequency(uint32_t f) {
  hz = f;
  band_wanted = logic::bandForHz(f).meters;
  applyBand();
}

void updateGate() {
  const Settings &s = settings::cur;
  // The band counts as known only when the amp is on the band the radio is on (none waiting to be applied).
  if (band_settle_until && (int32_t)(millis() - band_settle_until) >= 0) band_settle_until = 0;
  ptt::setGate(lineKeys(s.mode, s.hybrid), rigKeys(s.mode, s.hybrid), band != 0 && band == band_wanted && !band_settle_until,
               guard.locked(millis()), updating || restart_at != 0);
}

void startHermes(bool on) {
  if (on == hermes_on) return;
  hermes_on = on;
  if (on) {
    hermes.begin(9600, SWSERIAL_8N1, HERMES_RX_PIN, HERMES_TX_PIN);
  } else {
    hermes.end();
  }
}

void configureRigctl() {
  const Settings &s = settings::cur;
  rigctl::Config c;
  c.host = s.rigctl_host;
  c.port = s.rigctl_port;
  c.timeout_ms = s.rigctl_timeout_ms;
  c.gap_ms = s.rigctl_gap_ms;
  c.slow_ms = s.rigctl_slow_ms;
  c.poll_ptt = !s.hybrid;
  rigctl::configure(s.mode == Mode::RIGCTL, c);
}

// The mode (or hybrid) changed: unkey, forget the band unless it's still valid, and set up the sources.
void enterMode() {
  const Settings &s = settings::cur;
  ptt::holdOff(logic::Refusal::MODE);  // nothing keys under the old mode from here
  ptt::forceOff(ptt::Source::CONTROL);
  hz = 0;
  band_wanted = s.mode == Mode::MANUAL ? s.manual_band : 0;
  applyBand();
  startHermes(s.mode == Mode::HERMES);
  configureRigctl();
  updateGate();
  Serial.printf("mode %s%s\n", modeName(s.mode), s.mode == Mode::RIGCTL && s.hybrid ? " (hybrid)" : "");
}

void applyTiming() {
  const Settings &s = settings::cur;
  ptt::setTiming(s.debounce_ms, s.tx_to_rx_delay_ms);
  guard.configure(s.tx_limit_s, s.tx_block_s);
}

void onRigFreq(uint32_t f) { setFrequency(f); }

void onRigLost(const char *why) {
  // Fail-safe: rigctl can't say the radio stopped, so the amp doesn't stay keyed on its word.
  if (ptt::output() && ptt::keyedBy() == ptt::Source::RIGCTL) {
    ptt::forceOff(ptt::Source::FAILSAFE);
    Serial.printf("rigctl %s: unkeyed\n", why);
  }
  // Nor can it say where the radio is: the band is unknown (TX refused) until the frequency is read again. (In hybrid
  // an over keyed by the TX line carries on; the band isn't changed while it's keyed.)
  if (settings::cur.mode == Mode::RIGCTL) {
    hz = 0;
    band_wanted = 0;
    applyBand();
    updateGate();
  }
}

void wifiBegin() {
  const Settings &s = settings::cur;
  WiFi.persistent(false);  // the settings file is the one place WiFi is kept
  WiFi.hostname(s.hostname);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);  // modem sleep adds up to 100 ms to every rigctl round trip
  WiFi.setAutoReconnect(true);
  if (s.wifi_ssid.length() == 0) {
    WiFi.mode(WIFI_AP);
  } else {
    WiFi.mode(WIFI_STA);
    WiFi.begin(s.wifi_ssid, s.wifi_password);
  }
}

void apStart() {
  if (ap_on) return;
  WiFi.mode(settings::cur.wifi_ssid.length() ? WIFI_AP_STA : WIFI_AP);
  WiFi.softAP(AP_SSID);
  ap_on = true;
  ap_idle_since = millis();
  Serial.printf("setup access point %s at %s\n", AP_SSID, WiFi.softAPIP().toString().c_str());
}

void apStop() {
  if (!ap_on) return;
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  ap_on = false;
  Serial.println(F("setup access point off"));
}

void wifiLoop() {
  const uint32_t now = millis();
  const bool sta = WiFi.status() == WL_CONNECTED;
  if (settings::cur.wifi_ssid.length() == 0) {
    apStart();
  } else if (!sta && !ap_on && now > WIFI_FALLBACK_MS) {
    apStart();
  } else if (sta && ap_on) {
    if (WiFi.softAPgetStationNum() > 0) ap_idle_since = now;
    if (now - ap_idle_since > AP_IDLE_OFF_MS) apStop();
  }
  if (!mdns_on && (sta || ap_on)) {
    mdns_on = MDNS.begin(settings::cur.hostname.c_str());
    if (mdns_on) MDNS.addService("http", "tcp", 80);
  }
  if (mdns_on) MDNS.update();
}

void addHistory(const ptt::Event &e) {
  history[history_head] = e;
  history_head = (uint8_t)((history_head + 1) % HISTORY);
  if (history_n < HISTORY) history_n++;
}

void record(const ptt::Event &e) {
  if (e.result == ptt::Result::SWITCHED) {
    const float us = ptt::cyclesToUs(e.switch_cy);
    if (e.src == ptt::Source::LINE) (e.on ? st_line_on : st_line_off).add(us);
    if (e.src == ptt::Source::RIGCTL) {
      (e.on ? st_rig_on : st_rig_off).add(us);
      st_rig_detect.add((float)e.stale_us + (float)e.rtt_us / 2.0f);
    }
  }
  addHistory(e);
  web::event(e);
}

// USB serial (115200): a line of settings JSON is applied and saved as the settings page does (first-time setup
// without joining the setup access point); "status" prints the live status.
String serial_line;

void serialCommand(const String &line) {
  if (line == "status") {
    JsonDocument doc;
    statusJson(doc.to<JsonObject>());
    serializeJson(doc, Serial);
    Serial.println();
    return;
  }
  if (!line.startsWith("{")) {
    Serial.println(F("send a line of settings JSON, or: status"));
    return;
  }
  JsonDocument doc;
  if (deserializeJson(doc, line) || !doc.is<JsonObject>()) {
    Serial.println(F("settings: not a JSON object"));
    return;
  }
  const Settings before = settings::cur;
  Settings next = before;
  String err;
  if (!settings::fromJson(doc.as<JsonObjectConst>(), next, err)) {
    Serial.printf("settings: %s\n", err.c_str());
    return;
  }
  settings::cur = next;
  if (!settings::save()) {
    settings::cur = before;
    Serial.println(F("settings: save failed"));
    return;
  }
  Serial.println(F("settings: saved"));
  settingsChanged(before);
}

void serialLoop() {
  while (Serial.available()) {
    const char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      if (serial_line.length()) serialCommand(serial_line);
      serial_line = "";
    } else if (serial_line.length() < 768) {
      serial_line += c;
    }
  }
}

void statJson(JsonObject o, const logic::Stat &s) {
  o["n"] = s.n;
  o["min"] = s.min_us;
  o["avg"] = s.avg();
  o["max"] = s.max_us;
}

}  // namespace

void setup() {
  Serial.begin(115200);
  Serial.println(F("\nxpa125b-lite"));
  ptt::begin();  // the amp unkeyed first of all
  analogWriteRange(255);
  analogWriteFreq(PWM_HZ);
  analogWrite(BAND_PIN, 0);
  settings::begin();
  applyTiming();
  rigctl::onFreq(onRigFreq);
  rigctl::onLost(onRigLost);
  enterMode();
  wifiBegin();
  web::begin();
}

void loop() {
  const uint32_t now = millis();
  ptt::loop(rigctl::status().connected);

  if (hermes_on) {
    uint32_t f;
    while (hermes.available()) {
      if (fa.feed((char)hermes.read(), f)) {
        hermes_last_ms = now;
        if (f != hz) setFrequency(f);
      }
    }
  }
  rigctl::loop();

  if (guard.update(now, ptt::output())) {
    ptt::forceOff(ptt::Source::LIMIT);
    if (settings::cur.mode == Mode::RIGCTL) rigctl::requestUnkey();
    Serial.println(F("TX time limit: unkeyed, locked out"));
  }
  applyBand();  // a band change held while keyed
  updateGate();

  ptt::Event e;
  while (ptt::nextEvent(e)) record(e);

  wifiLoop();
  serialLoop();
  settings::loop();
  web::loop();
  if (restart_at && (int32_t)(now - restart_at) >= 0) {
    ptt::forceOff(ptt::Source::CONTROL);
    analogWrite(BAND_PIN, 0);
    ESP.restart();
  }
}

void statusJson(JsonObject o) {
  const Settings &s = settings::cur;
  const rigctl::Status &r = rigctl::status();
  const uint32_t now = millis();
  o["up"] = now / 1000;
  o["mode"] = modeName(s.mode);
  o["hybrid"] = s.hybrid;
  o["manual_band"] = s.manual_band;
  o["band"] = band;
  o["band_wanted"] = band_wanted;
  o["hz"] = hz;
  o["out"] = ptt::output();
  o["line"] = ptt::line();
  o["by"] = ptt::sourceName(ptt::keyedBy());
  o["releasing"] = ptt::releasePending();
  o["tx_ms"] = guard.keyedMs(now);
  o["lock_ms"] = guard.lockRemainingMs(now);
  o["limit_s"] = s.tx_limit_s;
  o["delay_ms"] = s.tx_to_rx_delay_ms;
  o["debounce_ms"] = s.debounce_ms;
  o["isr_est_us"] = ptt::isrEntryEstimateUs();
  o["cpu_mhz"] = ESP.getCpuFreqMHz();
  o["updating"] = updating;
  o["dropped"] = ptt::droppedEvents();
  o["heap"] = ESP.getFreeHeap();

  JsonObject rj = o["rig"].to<JsonObject>();
  rj["on"] = r.enabled;
  rj["conn"] = r.connected;
  rj["host"] = s.rigctl_host;
  rj["port"] = s.rigctl_port;
  rj["ptt"] = r.ptt_known ? (r.ptt ? 1 : 0) : -1;
  rj["mode"] = r.mode;
  rj["pb"] = r.passband;
  rj["rtt"] = r.rtt_us;
  rj["rtt_avg"] = r.rtt_avg_us;
  rj["int"] = r.ptt_interval_us;
  rj["pps"] = r.polls_per_s;
  rj["age"] = r.last_reply_ms ? (int32_t)(now - r.last_reply_ms) : -1;
  rj["timeouts"] = r.timeouts;
  rj["errors"] = r.errors;
  rj["connects"] = r.connects;
  rj["err"] = r.last_error;

  JsonObject hj = o["hermes"].to<JsonObject>();
  hj["on"] = hermes_on;
  hj["frames"] = fa.frames();
  hj["errors"] = fa.errors();
  hj["age"] = hermes_last_ms ? (int32_t)(now - hermes_last_ms) : -1;

  JsonObject wj = o["wifi"].to<JsonObject>();
  wj["ssid"] = s.wifi_ssid;
  wj["conn"] = WiFi.status() == WL_CONNECTED;
  wj["rssi"] = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;
  wj["ip"] = WiFi.localIP().toString();
  wj["ap"] = ap_on;
  wj["ap_ssid"] = AP_SSID;
  wj["ap_ip"] = WiFi.softAPIP().toString();
  wj["host"] = s.hostname;

  JsonObject sj = o["stats"].to<JsonObject>();
  statJson(sj["line_on"].to<JsonObject>(), st_line_on);
  statJson(sj["line_off"].to<JsonObject>(), st_line_off);
  statJson(sj["rig_on"].to<JsonObject>(), st_rig_on);
  statJson(sj["rig_off"].to<JsonObject>(), st_rig_off);
  statJson(sj["rig_detect"].to<JsonObject>(), st_rig_detect);
}

void eventJson(const ptt::Event &e, JsonObject o) {
  o["t"] = e.ms;
  o["on"] = e.on;
  o["src"] = ptt::sourceName(e.src);
  static const char *const RESULTS[] = {"switched", "refused", "bounce", "held"};
  o["res"] = RESULTS[(uint8_t)e.result];
  if (e.result == ptt::Result::REFUSED) o["why"] = logic::refusalName(e.refusal);
  o["sw"] = ptt::cyclesToUs(e.switch_cy);
  if (e.src == ptt::Source::RIGCTL) {
    o["stale"] = e.stale_us;
    o["rtt"] = e.rtt_us;
  }
  if (e.delay_ms) o["dly"] = e.delay_ms;
}

void historyJson(JsonArray a) {
  const uint8_t start = (uint8_t)((history_head + HISTORY - history_n) % HISTORY);
  for (uint8_t i = 0; i < history_n; i++) eventJson(history[(start + i) % HISTORY], a.add<JsonObject>());
}

bool setMode(Mode m, String &) {
  if (m == settings::cur.mode) return true;
  settings::cur.mode = m;
  settings::markDirty();
  enterMode();
  return true;
}

bool setHybrid(bool on, String &) {
  if (on == settings::cur.hybrid) return true;
  settings::cur.hybrid = on;
  settings::markDirty();
  if (settings::cur.mode == Mode::RIGCTL) enterMode();
  return true;
}

bool setManualBand(int meters, String &err) {
  if (meters != 0 && logic::bandForMeters(meters).meters == 0) {
    err = "not one of the amp's bands";
    return false;
  }
  settings::cur.manual_band = (uint8_t)meters;
  settings::markDirty();
  if (settings::cur.mode == Mode::MANUAL) {
    band_wanted = (uint8_t)meters;
    applyBand();
    updateGate();
  }
  return true;
}

void settingsChanged(const Settings &before) {
  const Settings &s = settings::cur;
  applyTiming();
  if (s.mode != before.mode || s.hybrid != before.hybrid || (s.mode == Mode::MANUAL && s.manual_band != before.manual_band)) {
    enterMode();
  } else {
    configureRigctl();
  }
  if (s.wifi_ssid != before.wifi_ssid || s.wifi_password != before.wifi_password || s.hostname != before.hostname) {
    restartSoon();  // a clean start on the new network (the page says so)
  }
  updateGate();
}

void resetStats() {
  st_line_on.reset();
  st_line_off.reset();
  st_rig_on.reset();
  st_rig_off.reset();
  st_rig_detect.reset();
  history_n = 0;
}

void clearLockout() {
  guard.clearLock();
  updateGate();
}

void beginUpdate() {
  updating = true;
  ptt::holdOff(logic::Refusal::BUSY);
  ptt::forceOff(ptt::Source::CONTROL);
  updateGate();
}

void endUpdate() {
  updating = false;
  updateGate();
}

void restartSoon() {
  ptt::holdOff(logic::Refusal::BUSY);
  ptt::forceOff(ptt::Source::CONTROL);  // unkeyed now, and held off until the restart
  restart_at = millis() + 1000;
  if (restart_at == 0) restart_at = 1;
  updateGate();
}

}  // namespace app
