#pragma once
#include <stdint.h>
namespace fake { extern uint32_t (*timer_cb)(); }
inline void setTimer1Callback(uint32_t (*fn)()) { fake::timer_cb = fn; }
