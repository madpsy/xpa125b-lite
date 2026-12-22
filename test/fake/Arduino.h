// A stand-in for the ESP8266 core, enough to run ptt.cpp on the host (test/test_ptt.cpp): the GPIO set/clear/input
// registers, the cycle counter, millis, timer1's callback and the TX line interrupt, all driven by the test.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define IRAM_ATTR
#define F_CPU 160000000L
#define OUTPUT 1
#define INPUT_PULLUP 2
#define CHANGE 3

static const uint8_t D1 = 5;
static const uint8_t D3 = 0;

namespace fake {
extern uint32_t gpo;      // output latch
extern uint32_t gpi;      // input levels
extern uint32_t cycles;   // cycle counter
extern uint64_t us_total; // time since start
extern void (*line_isr)();
extern uint32_t (*timer_cb)();
struct SetReg { void operator=(uint32_t m) { gpo |= m; } };
struct ClrReg { void operator=(uint32_t m) { gpo &= ~m; } };
extern SetReg gpos;
extern ClrReg gpoc;
}  // namespace fake

#define GPOS fake::gpos
#define GPOC fake::gpoc
#define GPI (fake::gpi)
#define GPO (fake::gpo)

struct FakeEsp { uint32_t getCycleCount() { return fake::cycles; } };
extern FakeEsp ESP;
inline unsigned long millis() { return (unsigned long)(fake::us_total / 1000); }
inline void noInterrupts() {}
inline void interrupts() {}
inline void pinMode(uint8_t, uint8_t) {}
inline int digitalPinToInterrupt(uint8_t p) { return p; }
inline void attachInterrupt(int, void (*fn)(), int) { fake::line_isr = fn; }
