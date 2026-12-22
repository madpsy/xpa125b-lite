// Runs the real ptt.cpp on the host against a simulated chip (test/fake/): the TX line, the output pin, the cycle
// counter, timer1's callback and the loop, driven a microsecond at a time. Checks debounce and that the PTT can't stick:
// scenarios, then a randomised run with the safety rules checked at every step. Run test/run.sh.
#include <stdio.h>
#include <stdlib.h>

#include "../ptt.h"

namespace fake {
uint32_t gpo = 0;
uint32_t gpi = 1;  // the TX line idle (high, pulled up)
uint32_t cycles = 0;
uint64_t us_total = 0;
void (*line_isr)() = nullptr;
uint32_t (*timer_cb)() = nullptr;
SetReg gpos;
ClrReg gpoc;
}  // namespace fake
FakeEsp ESP;

static int failures = 0, checks = 0;
#define CHECK(cond)                                                                    \
  do {                                                                                 \
    checks++;                                                                          \
    if (!(cond)) {                                                                     \
      failures++;                                                                      \
      fprintf(stderr, "%s:%d: CHECK(%s) failed at t=%llu us\n", __FILE__, __LINE__, #cond, \
              (unsigned long long)fake::us_total);                                     \
    }                                                                                  \
  } while (0)

constexpr uint32_t OUT = 1u << 5;
constexpr uint32_t LINE = 1u << 0;
constexpr uint32_t CY_PER_US = 160;

struct Sim {
  bool timer_on = true;   // timer1's NMI runs
  bool loop_on = true;    // the loop runs (every loop_us)
  bool isr_on = true;     // the TX line interrupt runs on an edge
  bool rig_alive = true;
  uint32_t loop_us = 1000;
  uint64_t late_keying = 0;  // times the output rose other than on an edge or rigctl's word

  bool out() const { return fake::gpo & OUT; }
  bool asserted() const { return !(fake::gpi & LINE); }

  void step(uint64_t us) {
    for (uint64_t i = 0; i < us; i++) {
      const bool before = out();
      fake::us_total++;
      fake::cycles += CY_PER_US;
      if (timer_on && fake::timer_cb) fake::timer_cb();
      if (loop_on && fake::us_total % loop_us == 0) ptt::loop(rig_alive);
      if (!before && out()) late_keying++;
    }
  }
  void line(bool a) {
    if (a) fake::gpi &= ~LINE; else fake::gpi |= LINE;
    if (isr_on) fake::line_isr();
  }
};

static int drain(int *switched = nullptr, int *held = nullptr) {
  ptt::Event e;
  int n = 0, sw = 0, h = 0;
  while (ptt::nextEvent(e)) {
    n++;
    if (e.result == ptt::Result::SWITCHED) sw++;
    if (e.result == ptt::Result::HELD) h++;
  }
  if (switched) *switched = sw;
  if (held) *held = h;
  return n;
}

// Back to a known state between scenarios.
static void reset(Sim &s, uint16_t debounce, uint16_t delay, bool line_ok = true, bool rig_ok = false) {
  s = Sim();
  fake::gpi |= LINE;
  ptt::forceOff(ptt::Source::CONTROL);
  ptt::setTiming(debounce, delay);
  ptt::setGate(line_ok, rig_ok, true, false, false);
  s.step(10000);
  drain();
}

static void scenarios() {
  Sim s;

  // Clean over: keyed on the edge, released 20 ms after the line lets go.
  reset(s, 20, 0);
  s.line(true);
  CHECK(s.out());
  s.step(500000);
  CHECK(s.out());
  s.line(false);
  s.step(19900);
  CHECK(s.out());
  s.step(200);
  CHECK(!s.out());
  int sw;
  drain(&sw);
  CHECK(sw == 2);

  // Key-down bounce (on, off, on, off, on within a few ms): keyed once, never chatters, released after the over.
  reset(s, 20, 0);
  s.line(true);
  s.step(300);
  s.line(false);
  s.step(400);
  s.line(true);
  s.step(200);
  s.line(false);
  s.step(300);
  s.line(true);
  CHECK(s.out());
  s.step(100000);
  CHECK(s.out());
  int held;
  drain(&sw, &held);
  CHECK(sw == 1 && held == 2);
  s.line(false);
  s.step(21000);
  CHECK(!s.out());

  // A glitch mid-over (the line lets go for 3 ms): the amp stays keyed.
  reset(s, 20, 0);
  s.line(true);
  s.step(1000000);
  s.line(false);
  s.step(3000);
  s.line(true);
  s.step(100000);
  CHECK(s.out());
  s.line(false);
  s.step(21000);
  CHECK(!s.out());

  // A short blip (keyed 5 ms, then released for good) with the loop stalled: released by the timer alone.
  reset(s, 20, 0);
  s.loop_on = false;
  s.line(true);
  s.step(5000);
  s.line(false);
  s.step(20500);
  CHECK(!s.out());
  s.loop_on = true;

  // Release bounce (off, on, off within a few ms): released 20 ms after the last edge.
  reset(s, 20, 0);
  s.line(true);
  s.step(200000);
  s.line(false);
  s.step(2000);
  s.line(true);
  s.step(1000);
  s.line(false);
  s.step(19500);
  CHECK(s.out());
  s.step(1000);
  CHECK(!s.out());

  // The timer never fires (NMI not running): the loop's backstop releases, 5 ms late at most.
  reset(s, 20, 0);
  s.timer_on = false;
  s.line(true);
  s.step(100000);
  s.line(false);
  s.step(20000 + 6500);
  CHECK(!s.out());
  s.timer_on = true;

  // The release edge's interrupt never runs: the loop finds the line released and releases.
  reset(s, 20, 0);
  s.line(true);
  s.step(100000);
  s.isr_on = false;
  s.line(false);
  s.step(20000 + 1500);
  CHECK(!s.out());
  s.isr_on = true;

  // No debounce, no delay: released on the edge.
  reset(s, 0, 0);
  s.line(true);
  s.step(1000);
  s.line(false);
  CHECK(!s.out());

  // Debounce and a TX->RX delay: released after both.
  reset(s, 20, 100);
  s.line(true);
  s.step(100000);
  s.line(false);
  s.step(119500);
  CHECK(s.out());
  s.step(1000);
  CHECK(!s.out());

  // Refused: the line in a mode that doesn't use it, the band unknown, locked out.
  reset(s, 20, 0, false);
  s.line(true);
  CHECK(!s.out());
  s.line(false);
  reset(s, 20, 0);
  ptt::setGate(true, false, false, false, false);
  s.line(true);
  CHECK(!s.out());
  s.line(false);
  ptt::setGate(true, false, true, true, false);
  s.line(true);
  CHECK(!s.out());
  s.line(false);
  s.step(30000);

  // A line asserted while refused, then allowed: not keyed late (that needs a fresh edge).
  reset(s, 20, 0);
  ptt::setGate(true, false, false, false, false);
  s.line(true);
  ptt::setGate(true, false, true, false, false);
  s.step(100000);
  CHECK(!s.out());
  s.line(false);
  s.step(30000);

  // Keyed, then the gate refuses (band change pending), then a glitch: the refused re-key doesn't hold the amp on.
  reset(s, 20, 0);
  s.line(true);
  s.step(100000);
  ptt::setGate(true, false, false, false, false);
  s.line(false);
  s.step(2000);
  s.line(true);
  s.step(25000);
  CHECK(!s.out());
  s.line(false);
  s.step(30000);

  // The mode changes while keyed by the line (line no longer used): the loop unkeys even if nothing else does.
  reset(s, 20, 0);
  s.line(true);
  s.step(10000);
  ptt::setGate(false, true, true, false, false);
  s.step(1500);
  CHECK(!s.out());
  s.line(false);
  s.step(30000);

  // rigctl: keyed on its word, released on its word (with the delay), and a TX line edge (line not used in this mode)
  // during that release doesn't cancel it.
  reset(s, 20, 50, false, true);
  ptt::fromRigctl(true, fake::cycles, 3000, 2000);
  CHECK(s.out());
  s.step(100000);
  ptt::fromRigctl(false, fake::cycles, 3000, 2000);
  s.step(10000);
  s.line(true);
  s.step(45000);
  CHECK(!s.out());
  s.line(false);
  s.step(30000);

  // rigctl keyed the amp and its link went down: the loop unkeys (the app does too; this is the backstop).
  reset(s, 20, 0, false, true);
  ptt::fromRigctl(true, fake::cycles, 0, 0);
  s.rig_alive = false;
  s.step(1500);
  CHECK(!s.out());

  // forceOff during a pending release: off now, and the timer doesn't act again later.
  reset(s, 20, 500);
  s.line(true);
  s.step(10000);
  s.line(false);
  s.step(5000);
  ptt::forceOff(ptt::Source::LIMIT);
  CHECK(!s.out());
  drain();
  s.step(600000);
  CHECK(drain() == 0);

  // The output pin high with nothing recorded (it can't happen; the backstop puts it right).
  reset(s, 20, 0);
  fake::gpo |= OUT;
  s.step(1500);
  CHECK(!s.out());

  // Across the cycle counter's wrap (every 26.8 s at 160 MHz).
  reset(s, 20, 0);
  fake::cycles = 0xFFFFFFFFu - 10000u * CY_PER_US;
  s.line(true);
  s.step(5000);
  s.line(false);
  s.step(21000);  // due after the wrap
  CHECK(!s.out());
  s.step(30000000);  // a long idle across another wrap, then a normal over
  s.line(true);
  CHECK(s.out());
  s.step(1000);
  s.line(false);
  s.step(21000);
  CHECK(!s.out());

  // A band change while keyed (the app: holdOff, then forceOff): off, a glitch doesn't re-key, and once keying is
  // allowed again the still-asserted line doesn't key late.
  reset(s, 20, 0);
  s.line(true);
  s.step(50000);
  ptt::holdOff(logic::Refusal::BAND);
  ptt::forceOff(ptt::Source::BAND);
  CHECK(!s.out());
  s.line(false);
  s.step(1000);
  s.line(true);
  CHECK(!s.out());
  ptt::setGate(true, false, true, false, false);
  s.step(200000);
  CHECK(!s.out());
  s.line(false);
  s.step(30000);
  s.line(true);  // the next over keys normally
  CHECK(s.out());
  s.line(false);
  s.step(30000);

  CHECK(s.late_keying == 0);
}

// Random edges (bounces, glitches, overs), the loop and the timer sometimes late or missing, interrupts sometimes
// missed. At every step: the amp never keys other than on an edge, and never stays keyed once the line has been
// released longer than the hold plus the backstops' margin.
static void fuzz(uint16_t debounce, uint16_t delay, unsigned seed) {
  Sim s;
  reset(s, debounce, delay);
  srand(seed);
  const uint64_t hold_us = (uint64_t)(debounce + delay) * 1000;
  uint64_t released_since = fake::us_total;
  uint64_t stuck = 0;
  for (int i = 0; i < 20000; i++) {
    // Mostly short gaps (bounces), some long (overs and pauses).
    uint64_t gap = (rand() % 4 == 0) ? (uint64_t)(rand() % 400000) : (uint64_t)(rand() % 3000);
    s.timer_on = rand() % 50 != 0;  // now and then the NMI is out for a stretch
    s.loop_on = rand() % 20 != 0;   // and the loop stalls for one
    for (uint64_t t = 0; t < gap; t += 100) {
      s.step(100);
      if (!s.asserted() && s.out()) {
        uint64_t margin = 1000;  // the loop's period
        if (!s.timer_on || !s.loop_on) margin += 400000 + 6000;  // (a stall lasts at most one gap)
        if (fake::us_total - released_since > hold_us + 6000 + margin) stuck++;
      }
    }
    s.timer_on = true;
    s.loop_on = true;
    s.isr_on = rand() % 100 != 0;  // now and then an edge's interrupt is missed
    const bool a = !s.asserted();
    s.line(a);
    if (!a) released_since = fake::us_total;
    s.isr_on = true;
  }
  // Finally released for good: off within the hold and the margin.
  s.line(false);
  released_since = fake::us_total;
  s.step(hold_us + 7000);
  CHECK(!s.out());
  CHECK(stuck == 0);
  CHECK(s.late_keying == 0);
  if (stuck || s.late_keying) fprintf(stderr, "  fuzz debounce %u delay %u seed %u: stuck %llu, late keying %llu\n", debounce, delay,
                                      seed, (unsigned long long)stuck, (unsigned long long)s.late_keying);
}

int main() {
  ptt::begin();
  scenarios();
  const uint16_t combos[][2] = {{20, 0}, {0, 0}, {5, 0}, {20, 100}, {0, 50}, {100, 0}};
  for (auto &c : combos)
    for (unsigned seed = 1; seed <= 3; seed++) fuzz(c[0], c[1], seed);
  printf("ptt: %d checks, %d failed\n", checks, failures);
  return failures ? 1 : 0;
}
