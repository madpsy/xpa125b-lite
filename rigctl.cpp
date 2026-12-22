#include "rigctl.h"

#include <ESP8266WiFi.h>
#include <ESPAsyncTCP.h>

#include "logic.h"
#include "ptt.h"

namespace rigctl {
namespace {

constexpr uint32_t RETRY_MIN_MS = 1000;   // after a failure, doubling to
constexpr uint32_t RETRY_MAX_MS = 10000;
constexpr uint32_t CONNECT_TIMEOUT_MS = 3000;
constexpr uint8_t MAX_ORPHANS = 8;
// An abandoned connection attempt: lwIP still holds the client until the attempt ends (the library keeps a pending
// attempt to itself, so it can't be cancelled), so it isn't deleted here but left to its own callbacks, which free it.
void *const ORPHAN = reinterpret_cast<void *>(1);

Config cfg;
Status st;
AsyncClient *client = nullptr;
bool connecting = false;
uint32_t connect_started_ms = 0;
uint32_t retry_at_ms = 0;
uint32_t retry_ms = RETRY_MIN_MS;
uint32_t connected_ms = 0;
uint8_t orphans = 0;
uint32_t orphaned_ms = 0;  // when the last attempt was abandoned

logic::RigReply reply;
bool in_flight = false;
uint32_t sent_us = 0;
uint32_t last_ptt_sent_us = 0;
uint32_t last_ptt_reply_us = 0;
uint32_t last_slow_us = 0;
uint8_t slow_step = 0;  // 0: frequency due next, 1: mode due next
bool ptt_turn = false;  // a PTT poll goes next (after each frequency and mode, so they can't crowd it out)
bool unkey_wanted = false;

uint32_t window_start_ms = 0;
uint32_t window_polls = 0;

void (*freq_cb)(uint32_t) = nullptr;
void (*mode_cb)(const char *) = nullptr;
void (*lost_cb)(const char *) = nullptr;

void lost(const char *why) {
  st.last_error = why;
  st.ptt_known = false;
  // Forget the radio's frequency and mode: they're read and reported again once it's back (the controller makes the
  // band unknown meanwhile, as the radio may have moved).
  st.hz = 0;
  st.mode[0] = '\0';
  if (lost_cb) lost_cb(why);
}

void onDisconnect(void *arg, AsyncClient *c);

void scheduleRetry() {
  retry_at_ms = millis() + retry_ms;
  retry_ms = retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : retry_ms * 2;
}

void drop(const char *why) {
  in_flight = false;
  unkey_wanted = false;  // (not carried into a later over)
  const bool was_connecting = connecting;
  connecting = false;
  st.connected = false;
  scheduleRetry();
  if (!client) return;
  AsyncClient *c = client;
  client = nullptr;  // from here its callbacks treat it as a stranger
  lost(why);
  if (was_connecting) {
    c->onDisconnect(onDisconnect, ORPHAN);  // freed by its own callbacks when the attempt ends
    orphans++;
    orphaned_ms = millis();
  } else {
    c->close(true);  // calls onDisconnect, which frees it
  }
}

bool sendCmd(logic::RigReply::Cmd cmd, const char *text) {
  if (!client || !client->canSend() || client->space() < strlen(text)) return false;
  reply.begin(cmd);
  client->write(text, strlen(text));
  sent_us = micros();
  in_flight = true;
  return true;
}

void sendNext() {
  if (!st.connected || in_flight) return;
  const uint32_t now = micros();
  if (unkey_wanted) {
    if (sendCmd(logic::RigReply::SET_PTT, "T 0\n")) unkey_wanted = false;
    return;
  }
  if (slow_step == 1) {
    if (sendCmd(logic::RigReply::MODE, "m\n")) {
      slow_step = 0;
      last_slow_us = now;
      ptt_turn = cfg.poll_ptt;
    }
    return;
  }
  if (ptt_turn) {
    if (sendCmd(logic::RigReply::PTT, "t\n")) {
      last_ptt_sent_us = now;
      ptt_turn = false;
    }
    return;
  }
  if (now - last_slow_us >= (uint32_t)cfg.slow_ms * 1000u) {
    if (sendCmd(logic::RigReply::FREQ, "f\n")) slow_step = 1;
    return;
  }
  if (cfg.poll_ptt && now - last_ptt_sent_us >= (uint32_t)cfg.gap_ms * 1000u) {
    if (sendCmd(logic::RigReply::PTT, "t\n")) last_ptt_sent_us = now;
  }
}

void handleReply(logic::RigReply::Status s, uint32_t rx_cy, uint32_t rx_us) {
  in_flight = false;
  st.last_reply_ms = millis();
  const uint32_t rtt = rx_us - sent_us;
  st.rtt_us = rtt;
  st.rtt_avg_us = st.rtt_avg_us == 0 ? (float)rtt : st.rtt_avg_us * 0.9f + (float)rtt * 0.1f;
  if (s != logic::RigReply::DONE) {
    st.errors++;
    st.last_error = String("'") + (char)reply.cmd() + "' answered RPRT " + reply.rprt;
    // PTT unreadable: rigctl can't say the radio stopped, so an amp it keyed doesn't stay keyed on its last word.
    if (reply.cmd() == logic::RigReply::PTT) {
      const String why = st.last_error;
      lost(why.c_str());
    }
    return;
  }
  switch (reply.cmd()) {
    case logic::RigReply::PTT: {
      const uint32_t stale = last_ptt_reply_us ? rx_us - last_ptt_reply_us : 0;
      st.ptt_interval_us = stale;
      last_ptt_reply_us = rx_us;
      window_polls++;
      if (!st.ptt_known) {
        // The first answer after (re)connecting is only a baseline: an over already in progress isn't keyed into
        // half way (the amp's relays would switch with RF present).
        // Letting go is always safe, though: a baseline of RX still unkeys an amp rigctl had keyed.
        st.ptt_known = true;
        st.ptt = reply.ptt;
        if (!reply.ptt) ptt::fromRigctl(false, rx_cy, stale, rtt);
      } else if (reply.ptt != st.ptt) {
        st.ptt = reply.ptt;
        ptt::fromRigctl(reply.ptt, rx_cy, stale, rtt);
      }
      break;
    }
    case logic::RigReply::FREQ:
      if (reply.hz != 0 && reply.hz != st.hz) {
        st.hz = reply.hz;
        if (freq_cb) freq_cb(reply.hz);
      }
      break;
    case logic::RigReply::MODE:
      if (strcmp(reply.mode, st.mode) != 0) {
        strlcpy(st.mode, reply.mode, sizeof(st.mode));
        if (mode_cb) mode_cb(st.mode);
      }
      st.passband = reply.passband;
      break;
    default:
      break;
  }
}

void onData(void *, AsyncClient *c, void *data, size_t len) {
  const uint32_t rx_cy = ESP.getCycleCount();
  const uint32_t rx_us = micros();
  if (c != client) return;
  const char *p = static_cast<const char *>(data);
  for (size_t i = 0; i < len; i++) {
    if (!in_flight) {
      st.errors++;  // nothing was asked: out of step
      drop("unexpected data");
      return;
    }
    const logic::RigReply::Status s = reply.feed(p[i]);
    if (s == logic::RigReply::TOO_LONG) {
      st.errors++;
      drop("reply too long");
      return;
    }
    if (s != logic::RigReply::PENDING) handleReply(s, rx_cy, rx_us);
  }
  sendNext();  // straight away: the next PTT poll goes out in this same callback
}

void onConnect(void *, AsyncClient *c) {
  if (c != client) {  // an abandoned attempt got through after all
    c->close(true);   // (onDisconnect frees it)
    return;
  }
  c->setNoDelay(true);
  connecting = false;
  st.connected = true;
  connected_ms = millis();
  retry_ms = RETRY_MIN_MS;
  st.connects++;
  st.ptt_known = false;
  st.last_error = "";
  in_flight = false;
  unkey_wanted = false;
  slow_step = 0;
  ptt_turn = false;
  last_slow_us = micros() - (uint32_t)cfg.slow_ms * 1000u;  // frequency and mode first
  last_ptt_reply_us = 0;
  sendNext();
}

void onDisconnect(void *arg, AsyncClient *c) {
  if (arg == ORPHAN && orphans) orphans--;
  if (c == client) {
    client = nullptr;
    if (st.connected || connecting) lost(connecting ? "connect failed" : "disconnected");
    st.connected = false;
    connecting = false;
    in_flight = false;
    unkey_wanted = false;
    scheduleRetry();
  }
  delete c;  // (the library allows it here)
}

void onError(void *, AsyncClient *c, int8_t err) {
  if (c == client) st.last_error = String("TCP error ") + c->errorToString(err);
}

void connect() {
  AsyncClient *c = new AsyncClient();
  c->onConnect(onConnect);
  c->onData(onData);
  c->onDisconnect(onDisconnect);
  c->onError(onError);
  client = c;
  connecting = true;
  connect_started_ms = millis();
  IPAddress ip;
  const bool ok = ip.fromString(cfg.host) ? c->connect(ip, cfg.port) : c->connect(cfg.host.c_str(), cfg.port);
  if (!ok && client == c) {
    // Refused at once: no attempt is pending, so nothing holds it.
    client = nullptr;
    connecting = false;
    st.last_error = "connect failed";
    delete c;
    scheduleRetry();
  }
}

}  // namespace

void configure(bool enabled, const Config &c) {
  const bool restart = c.host != cfg.host || c.port != cfg.port || enabled != st.enabled;
  cfg = c;
  st.enabled = enabled && cfg.host.length() > 0;
  if (restart || !st.enabled) {
    drop("reconfigured");
    retry_ms = RETRY_MIN_MS;
    retry_at_ms = millis();
  }
  // Whatever changed (hybrid on or off, timings), the controller starts afresh from this client: the frequency and mode
  // are read again at once and reported even if unchanged (the controller forgot its band when the mode changed), and
  // the next PTT answer is only a baseline (unpolled in hybrid, the last one is stale: an over in progress isn't keyed
  // into half way).
  st.hz = 0;
  st.mode[0] = '\0';
  st.ptt_known = false;
  slow_step = 0;
  ptt_turn = false;
  last_slow_us = micros() - (uint32_t)cfg.slow_ms * 1000u;
}

void loop() {
  const uint32_t now = millis();
  if (now - window_start_ms >= 1000) {
    st.polls_per_s = (float)window_polls * 1000.0f / (float)(now - window_start_ms);
    window_polls = 0;
    window_start_ms = now;
  }
  if (!st.enabled) return;
  if (!client) {
    // (an abandoned attempt that never reports back would hold the count up for good: long after, it's let go)
    if (orphans >= MAX_ORPHANS && now - orphaned_ms > 300000) orphans = 0;
    // Not while WiFi is down (an attempt then leaks inside the library), nor with too many abandoned ones pending.
    if ((int32_t)(now - retry_at_ms) >= 0 && WiFi.status() == WL_CONNECTED && orphans < MAX_ORPHANS) connect();
    return;
  }
  if (connecting) {
    if (now - connect_started_ms > CONNECT_TIMEOUT_MS) drop("connect timed out");
    return;
  }
  if (in_flight && micros() - sent_us > (uint32_t)cfg.timeout_ms * 1000u) {
    st.timeouts++;
    drop("no reply (timeout)");
    return;
  }
  // rigctl keyed the amp, and its PTT hasn't been read for longer than the timeout: it can't be trusted to say when the
  // radio stops, so the link is reset (unkeying the amp).
  if (cfg.poll_ptt && ptt::output() && ptt::keyedBy() == ptt::Source::RIGCTL &&
      micros() - last_ptt_reply_us > (uint32_t)cfg.timeout_ms * 1000u) {
    st.timeouts++;
    drop("PTT not read in time");
    return;
  }
  // However it came about (a question that couldn't be sent, say), a link with nothing heard for longer than any
  // question could take is treated as lost.
  const uint32_t heard = st.last_reply_ms && (int32_t)(st.last_reply_ms - connected_ms) > 0 ? st.last_reply_ms : connected_ms;
  if (now - heard > (uint32_t)cfg.timeout_ms + cfg.slow_ms + cfg.gap_ms + 200u) {
    st.timeouts++;
    drop("silent");
    return;
  }
  sendNext();
}

void requestUnkey() { unkey_wanted = st.connected; }

const Status &status() { return st; }

void onFreq(void (*fn)(uint32_t)) { freq_cb = fn; }
void onMode(void (*fn)(const char *)) { mode_cb = fn; }
void onLost(void (*fn)(const char *)) { lost_cb = fn; }

}  // namespace rigctl
