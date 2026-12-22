// A Hamlib rigctld client (hl2trx's CAT port, rigctld itself, ...) on one persistent, non-blocking TCP connection.
//
// PTT comes first: with PTT polling on, "t" is sent again the moment each reply arrives (one question in flight,
// replies framed by the question so nothing can be misread), with frequency and mode slipped in every slow_ms. A
// change of PTT keys the amp from the network callback, without waiting for the loop.
#pragma once

#include <Arduino.h>

namespace rigctl {

struct Status {
  bool enabled = false;
  bool connected = false;
  bool ptt_known = false;
  bool ptt = false;            // the radio's PTT as last read
  uint32_t hz = 0;             // frequency as last read (0: unknown)
  char mode[16] = {};          // rig mode as last read
  int32_t passband = 0;
  uint32_t rtt_us = 0;         // last round trip
  float rtt_avg_us = 0;        // smoothed round trip
  uint32_t ptt_interval_us = 0;  // time between the last two PTT replies
  float polls_per_s = 0;       // PTT replies per second, last second
  uint32_t last_reply_ms = 0;  // millis() of the last reply of any kind
  uint32_t timeouts = 0;
  uint32_t errors = 0;         // error replies (RPRT -n) and unparsable ones
  uint32_t connects = 0;
  String last_error;
};

struct Config {
  String host;
  uint16_t port = 4532;
  uint16_t timeout_ms = 500;
  uint16_t gap_ms = 0;
  uint16_t slow_ms = 250;
  bool poll_ptt = true;  // false in hybrid mode: PTT comes from the TX line
};

// Starts (or restarts, if the host or port changed) or stops the client.
void configure(bool enabled, const Config &c);
void loop();

// Asks the radio to stop transmitting ("T 0"), ahead of anything else queued (the TX time limit).
void requestUnkey();

const Status &status();

// Called from the network callback: a new frequency (Hz) or mode.
void onFreq(void (*fn)(uint32_t hz));
void onMode(void (*fn)(const char *mode));
// The link was lost or went silent (fail-safe: unkey if rigctl keyed the amp).
void onLost(void (*fn)(const char *why));

}  // namespace rigctl
