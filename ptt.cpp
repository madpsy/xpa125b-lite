#include "ptt.h"

#include <core_esp8266_waveform.h>  // setTimer1Callback

namespace ptt {
namespace {

constexpr uint8_t OUT_PIN = D1;   // GPIO5: the amp's PTT
constexpr uint8_t LINE_PIN = D3;  // GPIO0: the radio's TX line, active low (also the boot-mode pin)
constexpr uint32_t OUT_MASK = 1u << OUT_PIN;
constexpr uint32_t LINE_MASK = 1u << LINE_PIN;
constexpr uint32_t CY_PER_US = F_CPU / 1000000u;
constexpr uint32_t TIMER_IDLE_CY = 10000u * CY_PER_US;  // the timer1 callback's period while nothing is pending

// Context: the TX line interrupt (level 1), the loop or a network callback (both under noInterrupts() when they
// touch this), and the timer1 callback, which is an NMI: it preempts everything, even noInterrupts(). So the NMI only
// ever touches the rel_* release state, out_on and the output register, and the others disarm before they look.
//
// The TX line: keying is immediate (the first edge). A release is acted on only once the line has stayed released for
// the debounce time, timed by timer1 (the NMI re-reads the line when it's due and unkeys if it's still released): a
// bounce or a glitch, even mid-over, can't make the amp chatter, and a release can't be missed or wait on the loop.
// A key-on edge is never acted on late (that would switch the amp's relays with RF present).

volatile bool out_on = false;
volatile Source keyed_by = Source::LINE;
volatile uint32_t debounce_cy = 20000u * CY_PER_US;
volatile uint32_t delay_cy = 0;
volatile uint16_t debounce_ms = 20;
volatile uint16_t delay_ms = 0;
volatile logic::Refusal line_refusal = logic::Refusal::MODE;
volatile logic::Refusal rig_refusal = logic::Refusal::MODE;

// The pending release (shared with the NMI).
volatile bool rel_armed = false;
volatile uint32_t rel_at_cy = 0;
volatile bool rel_check_line = false;  // release only if the TX line is still released when due
volatile uint16_t rel_wait_ms = 0;     // the hold applied (debounce + TX->RX delay), for the event
volatile Source rel_src = Source::LINE;
volatile bool rel_fired = false;
volatile uint32_t rel_fired_cy = 0;  // cycles late (from due to written)
volatile uint32_t rel_fired_ms = 0;
volatile uint16_t rel_fired_wait_ms = 0;
volatile Source rel_fired_src = Source::LINE;

constexpr uint8_t RING = 32;
Event ring[RING];
volatile uint8_t head = 0;
volatile uint8_t tail = 0;
volatile uint32_t dropped = 0;

inline uint32_t IRAM_ATTR cycles() { return ESP.getCycleCount(); }
inline bool IRAM_ATTR lineKeyedSrc(Source s) { return s == Source::LINE || s == Source::RESYNC; }
inline bool IRAM_ATTR lineAsserted() { return !(GPI & LINE_MASK); }

void IRAM_ATTR push(uint32_t switch_cy, bool on, Source src, Result result, logic::Refusal refusal = logic::Refusal::NONE,
                    uint32_t stale_us = 0, uint32_t rtt_us = 0, uint16_t dly = 0) {
  const uint8_t next = (uint8_t)((head + 1) % RING);
  if (next == tail) {
    dropped = dropped + 1;
    return;
  }
  Event &e = ring[head];
  e.ms = millis();
  e.switch_cy = switch_cy;
  e.stale_us = stale_us;
  e.rtt_us = rtt_us;
  e.delay_ms = dly;
  e.on = on;
  e.src = src;
  e.result = result;
  e.refusal = refusal;
  head = next;
}

// Cancels a pending release. True if it was cancelled with the output still on; false if there was none or the NMI
// got there first (the output is then off).
bool IRAM_ATTR disarm() {
  if (!rel_armed) return false;
  rel_armed = false;  // from here the NMI won't fire
  return out_on;      // the NMI clears out_on when it fires
}

// Arms (or re-arms) the release. Interrupts off, or the TX line interrupt.
void IRAM_ATTR arm(Source src, uint32_t due_cy, bool check_line, uint16_t wait_ms) {
  rel_armed = false;  // the NMI leaves it alone while it's rewritten
  if (!out_on) return;  // (the NMI released it a moment ago)
  rel_src = src;
  rel_at_cy = due_cy;
  rel_check_line = check_line;
  rel_wait_ms = wait_ms;
  rel_armed = true;  // last: the NMI acts from here
}

void IRAM_ATTR switchOff(Source src, uint32_t t0, uint32_t stale_us, uint32_t rtt_us) {
  GPOC = OUT_MASK;
  const uint32_t t1 = cycles();
  out_on = false;
  push(t1 - t0, false, src, Result::SWITCHED, logic::Refusal::NONE, stale_us, rtt_us);
}

// Key-down request. Interrupts must be off (or this is the TX line interrupt).
void IRAM_ATTR keyOn(Source src, uint32_t t0, logic::Refusal refusal, uint32_t stale_us, uint32_t rtt_us) {
  // Refused first: a refused source never keeps the amp keyed either (it doesn't cancel a pending release).
  if (refusal != logic::Refusal::NONE) {
    if (out_on && !rel_armed) return;  // already keyed (by what may): nothing to refuse
    // (the line in a mode that doesn't use it isn't worth listing every over)
    if (!(src == Source::LINE && refusal == logic::Refusal::MODE)) {
      push(cycles() - t0, true, src, Result::REFUSED, refusal, stale_us, rtt_us);
    }
    return;
  }
  if (disarm()) {  // a release was pending: it's cancelled, the amp stays keyed (no chatter)
    keyed_by = src;
    push(cycles() - t0, true, src, Result::HELD, logic::Refusal::NONE, stale_us, rtt_us);
    return;
  }
  if (out_on) return;
  GPOS = OUT_MASK;
  const uint32_t t1 = cycles();
  out_on = true;
  keyed_by = src;
  push(t1 - t0, true, src, Result::SWITCHED, logic::Refusal::NONE, stale_us, rtt_us);
}

void IRAM_ATTR onLine() {
  const uint32_t t0 = cycles();
  if (lineAsserted()) {
    keyOn(Source::LINE, t0, line_refusal, 0, 0);
    return;
  }
  // Released: if the line keyed the amp, release once it has stayed released for the debounce time (and the TX->RX
  // delay). Every release edge re-arms, so the last one always counts.
  if (!out_on || !lineKeyedSrc(keyed_by)) return;
  const uint32_t wait = debounce_cy + delay_cy;
  if (wait == 0) {
    rel_armed = false;
    switchOff(Source::LINE, t0, 0, 0);
    return;
  }
  arm(Source::LINE, t0 + wait, true, (uint16_t)(debounce_ms + delay_ms));
}

// The NMI: on every timer1 interrupt (the band voltage PWM's too). Returns cycles until it next wants to run.
uint32_t IRAM_ATTR onTimer1() {
  if (!rel_armed) return TIMER_IDLE_CY;
  const int32_t left = (int32_t)(rel_at_cy - cycles());
  if (left > 0) return (uint32_t)left < TIMER_IDLE_CY ? (uint32_t)left : TIMER_IDLE_CY;
  rel_armed = false;
  // Keyed again, and keying still allowed: stays on (its edge is handled too). Refused now: released all the same.
  if (rel_check_line && lineAsserted() && line_refusal == logic::Refusal::NONE) return TIMER_IDLE_CY;
  GPOC = OUT_MASK;
  const uint32_t t1 = cycles();
  out_on = false;
  rel_fired_cy = t1 - rel_at_cy;
  rel_fired_ms = millis();
  rel_fired_wait_ms = rel_wait_ms;
  rel_fired_src = rel_src;
  rel_fired = true;
  return TIMER_IDLE_CY;
}

}  // namespace

const char *sourceName(Source s) {
  switch (s) {
    case Source::LINE: return "line";
    case Source::RIGCTL: return "rigctl";
    case Source::FAILSAFE: return "failsafe";
    case Source::LIMIT: return "limit";
    case Source::CONTROL: return "control";
    case Source::RESYNC: return "resync";
    case Source::BAND: return "band change";
  }
  return "?";
}

void begin() {
  GPOC = OUT_MASK;
  pinMode(OUT_PIN, OUTPUT);
  GPOC = OUT_MASK;
  pinMode(LINE_PIN, INPUT_PULLUP);
  // A line already asserted at boot doesn't key the amp: that needs a fresh edge.
  setTimer1Callback(onTimer1);
  attachInterrupt(digitalPinToInterrupt(LINE_PIN), onLine, CHANGE);
}

static volatile bool gate_line = false;
static volatile bool gate_rig = false;

void setGate(bool line_ok, bool rig_ok, bool band_known, bool locked, bool updating) {
  logic::Gate g{line_ok, band_known, locked, updating};
  const logic::Refusal l = logic::refuse(g);
  g.mode_allows = rig_ok;
  const logic::Refusal r = logic::refuse(g);
  line_refusal = l;
  rig_refusal = r;
  gate_line = line_ok;
  gate_rig = rig_ok;
}

void setTiming(uint16_t debounce, uint16_t tx_to_rx) {
  noInterrupts();
  debounce_cy = (uint32_t)debounce * 1000u * CY_PER_US;
  delay_cy = (uint32_t)tx_to_rx * 1000u * CY_PER_US;
  debounce_ms = debounce;
  delay_ms = tx_to_rx;
  interrupts();
}

void fromRigctl(bool on, uint32_t trigger_cy, uint32_t stale_us, uint32_t rtt_us) {
  noInterrupts();
  if (on) {
    keyOn(Source::RIGCTL, trigger_cy, rig_refusal, stale_us, rtt_us);
  } else if (out_on && keyed_by == Source::RIGCTL && !rel_armed) {
    if (delay_cy == 0) {
      switchOff(Source::RIGCTL, trigger_cy, stale_us, rtt_us);
    } else {
      arm(Source::RIGCTL, trigger_cy + delay_cy, false, delay_ms);
    }
  }
  interrupts();
}

void forceOff(Source why) {
  noInterrupts();
  disarm();
  if (out_on) switchOff(why, cycles(), 0, 0);
  interrupts();
}

void holdOff(logic::Refusal why) {
  line_refusal = why;
  rig_refusal = why;
}

bool output() { return out_on; }
bool releasePending() { return rel_armed; }
bool line() { return lineAsserted(); }
Source keyedBy() { return keyed_by; }

void loop(bool rig_alive) {
  // A release done by the NMI: listed here (the NMI doesn't touch the list).
  if (rel_fired) {
    noInterrupts();
    rel_fired = false;
    const uint8_t before = head;
    push(rel_fired_cy, false, rel_fired_src, Result::SWITCHED, logic::Refusal::NONE, 0, 0, rel_fired_wait_ms);
    if (head != before) ring[before].ms = rel_fired_ms;
    interrupts();
  }

  // Backstops: none of these should ever act, but none of them depend on the interrupt or the NMI having worked.
  noInterrupts();
  const uint32_t now = cycles();
  // A release overdue (the NMI should have done it by now): done here.
  if (rel_armed && (int32_t)(now - rel_at_cy) > (int32_t)(5000u * CY_PER_US)) {
    const bool check = rel_check_line;
    const Source src = rel_src;
    if (disarm() && !(check && lineAsserted() && line_refusal == logic::Refusal::NONE)) switchOff(src, now, 0, 0);
  }
  // Keyed by the TX line, the line released, no release pending: its edge was missed; release as if it had come now.
  if (out_on && lineKeyedSrc(keyed_by) && !rel_armed && !lineAsserted()) {
    const uint32_t wait = debounce_cy + delay_cy;
    if (wait == 0) {
      switchOff(Source::RESYNC, now, 0, 0);
    } else {
      arm(Source::RESYNC, now + wait, true, (uint16_t)(debounce_ms + delay_ms));
    }
  }
  // Keyed by a source the current mode doesn't use, or by rigctl with its link down: off.
  if (out_on && ((lineKeyedSrc(keyed_by) && !gate_line) || (keyed_by == Source::RIGCTL && (!gate_rig || !rig_alive)))) {
    disarm();
    if (out_on) switchOff(Source::FAILSAFE, now, 0, 0);
  }
  // The pin and the record agree (nothing else drives D1): never high unrecorded.
  if ((GPO & OUT_MASK) && !out_on) GPOC = OUT_MASK;
  interrupts();
}

bool nextEvent(Event &e) {
  noInterrupts();
  if (tail == head) {
    interrupts();
    return false;
  }
  e = ring[tail];
  tail = (uint8_t)((tail + 1) % RING);
  interrupts();
  return true;
}

uint32_t droppedEvents() { return dropped; }

float cyclesToUs(uint32_t cy) { return (float)cy / (float)CY_PER_US; }

float isrEntryEstimateUs() {
  // The Xtensa's level-1 vector, the SDK's GPIO dispatch and the core's interrupt_handler (it scans the pins): taken
  // as about 230 cycles. Not measured here: a scope on D3 and D1 gives the true figure.
  return 230.0f / (float)CY_PER_US;
}

}  // namespace ptt
