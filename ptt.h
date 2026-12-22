// The amp's PTT output (D1) and the radio's TX line (D3), as fast as the chip allows.
//
// The TX line's edge interrupt drives the output itself, writing the GPIO set/clear registers directly: a few
// microseconds from input edge to output, with nothing of the loop, WiFi or the web server in the path. It decides
// only from flags the loop keeps up to date (line keying allowed in this mode, band known, not locked out), so nothing
// slow runs in the interrupt. A TX->RX delay, if set, is timed by timer1 (shared with the band voltage PWM through the
// core's timer1 callback), so it's exact too. rigctl keys the output through the same gate from the loop.
//
// Every transition (and every refused or ignored one) is recorded with how long the output took to change.
#pragma once

#include <Arduino.h>

#include "logic.h"

namespace ptt {

enum class Source : uint8_t {
  LINE,      // the radio's TX line (D3)
  RIGCTL,    // a rigctl PTT poll
  FAILSAFE,  // rigctl link lost or silent while it had the amp keyed
  LIMIT,     // the TX time limit
  CONTROL,   // a mode or settings change, a firmware update
  RESYNC,    // a TX line release found by the loop's backstop (its edge was missed)
  BAND,      // the band changed while keyed (never left keyed on the wrong band)
};
const char *sourceName(Source s);

enum class Result : uint8_t {
  SWITCHED,  // the output changed
  REFUSED,   // keying refused (see refusal)
  BOUNCE,    // (unused)
  HELD,      // keyed again while a release was pending (a bounce, a glitch, or inside the TX->RX delay): the
             // release was cancelled, the output stayed on
};

struct Event {
  uint32_t ms;         // millis() when it happened
  uint32_t switch_cy;  // CPU cycles from the trigger (edge, reply, delay due) to the output written
  uint32_t stale_us;   // rigctl: time since the previous PTT reply (how old the radio's state could have been)
  uint32_t rtt_us;     // rigctl: this PTT poll's round trip
  uint16_t delay_ms;   // the hold applied before this release (TX line: debounce + TX->RX delay; rigctl: the delay)
  bool on;
  Source src;
  Result result;
  logic::Refusal refusal;
};

void begin();

// The loop's view of what's allowed; call whenever any of it may have changed (cheap).
// line: the TX line keys the amp in this mode. rig: rigctl PTT keys the amp in this mode.
void setGate(bool line, bool rig, bool band_known, bool locked, bool updating);
void setTiming(uint16_t debounce_ms, uint16_t tx_to_rx_delay_ms);

// rigctl's PTT answer changed. trigger_cy: the cycle count when the reply arrived.
void fromRigctl(bool on, uint32_t trigger_cy, uint32_t stale_us, uint32_t rtt_us);
// Unkey now, whatever keyed it, with no TX->RX delay (fail-safe, limit, mode change).
void forceOff(Source why);
// Refuse keying from now on (until the next setGate): before a band or mode change.
void holdOff(logic::Refusal why);

bool output();         // the amp is keyed
bool releasePending(); // keyed, waiting out the TX->RX delay
bool line();           // the TX line is asserted (low) right now
Source keyedBy();      // what keyed it (valid while output())

// Call from the loop: lists releases the timer did, and backstops (none should ever act): a release overdue or whose
// edge was missed is done; the amp is unkeyed if what keyed it no longer may (the mode changed, or rigctl's link is
// down: rig_alive false).
void loop(bool rig_alive);

// Takes the next recorded event, if any.
bool nextEvent(Event &e);
uint32_t droppedEvents();

// Cycles to microseconds for this CPU clock.
float cyclesToUs(uint32_t cy);
// The time from the edge to the interrupt handler running, which the handler can't measure itself (the chip's
// interrupt entry and the core's dispatch). An estimate for the CPU clock, shown as such.
float isrEntryEstimateUs();

}  // namespace ptt
