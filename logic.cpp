#include "logic.h"

#include <stdlib.h>
#include <string.h>

namespace logic {

// The PWM values of the original controller (d1mini-amp-controller), measured for the XPA125B through its RC filter,
// except 30 m: raised from 120 towards the amp's nominal 1.15 V, as it sat close to the 40 m threshold.
const Band BANDS[] = {
    {160, 5}, {80, 40}, {60, 70}, {40, 95}, {30, 128}, {20, 150},
    {17, 180}, {15, 210}, {12, 230}, {11, 255}, {10, 255}, {6, 255},
};
const size_t BAND_COUNT = sizeof(BANDS) / sizeof(BANDS[0]);

namespace {
struct Range {
  uint32_t lo, hi;
  uint8_t meters;
};
// The same ranges as the original's frequency patterns (1xxxxxx Hz is 160 m, 2[89]xxxxxx is 10 m, ...), except that a
// frequency outside them now makes the band unknown (refusing TX) instead of leaving the previous band selected.
const Range RANGES[] = {
    {1000000, 1999999, 160},   {3000000, 3999999, 80},    {5000000, 5999999, 60},    {7000000, 7999999, 40},
    {10000000, 10999999, 30},  {14000000, 14999999, 20},  {18000000, 18999999, 17},  {21000000, 21999999, 15},
    {24000000, 24999999, 12},  {27000000, 27999999, 11},  {28000000, 29999999, 10},  {50000000, 59999999, 6},
};
}  // namespace

Band bandForMeters(int meters) {
  for (size_t i = 0; i < BAND_COUNT; i++) {
    if (BANDS[i].meters == meters) return BANDS[i];
  }
  return Band{0, 0};
}

Band bandForHz(uint32_t hz) {
  for (const Range &r : RANGES) {
    if (hz >= r.lo && hz <= r.hi) return bandForMeters(r.meters);
  }
  return Band{0, 0};
}

// ---------------------------------------------------------------- FaParser

bool FaParser::feed(char c, uint32_t &hz) {
  if (c == 'F') {  // always (re)starts a frame
    if (state_ != WANT_F) errors_++;
    state_ = WANT_A;
    return false;
  }
  switch (state_) {
    case WANT_F:
      return false;  // noise between frames
    case WANT_A:
      if (c == 'A') {
        state_ = DIGITS;
        n_ = 0;
      } else {
        errors_++;
        state_ = WANT_F;
      }
      return false;
    case DIGITS:
      if (c >= '0' && c <= '9' && n_ < 11) {
        digits_[n_++] = c;
        return false;
      }
      state_ = WANT_F;
      if (c == ';' && n_ == 11) {
        digits_[11] = '\0';
        hz = (uint32_t)strtoul(digits_, nullptr, 10);
        frames_++;
        return true;
      }
      errors_++;
      return false;
  }
  return false;
}

// ---------------------------------------------------------------- RigReply

void RigReply::begin(Cmd cmd) {
  cmd_ = cmd;
  lines_ = 0;
  len_ = 0;
  ptt = false;
  hz = 0;
  mode[0] = '\0';
  passband = 0;
  rprt = 0;
}

RigReply::Status RigReply::feed(char c) {
  if (c == '\r') return PENDING;
  if (c != '\n') {
    if (len_ >= sizeof(line_) - 1) return TOO_LONG;
    line_[len_++] = c;
    return PENDING;
  }
  line_[len_] = '\0';
  len_ = 0;
  return lineDone();
}

RigReply::Status RigReply::lineDone() {
  const bool first = lines_ == 0;
  lines_++;
  if (first && strncmp(line_, "RPRT", 4) == 0) {
    rprt = atoi(line_ + 4);
    return (cmd_ == SET_PTT && rprt == 0) ? DONE : FAILED;
  }
  char *end = nullptr;
  switch (cmd_) {
    case PTT:
      if (strcmp(line_, "0") == 0 || strcmp(line_, "1") == 0) {
        ptt = line_[0] == '1';
        return DONE;
      }
      return FAILED;
    case FREQ: {
      // Hamlib prints whole Hz; tolerate a fractional part from other servers.
      double v = strtod(line_, &end);
      if (end == line_ || v < 0 || v > 4.0e9) return FAILED;
      hz = (uint32_t)(v + 0.5);
      return DONE;
    }
    case MODE:
      if (first) {
        strncpy(mode, line_, sizeof(mode) - 1);
        mode[sizeof(mode) - 1] = '\0';
        return PENDING;  // the passband follows
      }
      passband = (int32_t)strtol(line_, &end, 10);
      return DONE;
    case SET_PTT:  // answered only with RPRT, handled above
    case NONE:
      break;
  }
  return FAILED;
}

// ---------------------------------------------------------------- gate

const char *refusalName(Refusal r) {
  switch (r) {
    case Refusal::NONE: return "ok";
    case Refusal::BAND: return "band unknown";
    case Refusal::LOCKOUT: return "TX limit lockout";
    case Refusal::MODE: return "not used in this mode";
    case Refusal::BUSY: return "firmware update";
  }
  return "?";
}

Refusal refuse(const Gate &g) {
  if (g.updating) return Refusal::BUSY;
  if (!g.mode_allows) return Refusal::MODE;
  if (g.locked) return Refusal::LOCKOUT;
  if (!g.band_known) return Refusal::BAND;
  return Refusal::NONE;
}

// ---------------------------------------------------------------- TxGuard

bool TxGuard::update(uint32_t now_ms, bool keyed) {
  if (lock_until_ != 0 && !locked(now_ms)) lock_until_ = 0;
  if (!keyed) {
    keyed_since_ = 0;
    return false;
  }
  if (keyed_since_ == 0) keyed_since_ = now_ms ? now_ms : 1;
  if (limit_ms_ != 0 && now_ms - keyed_since_ >= limit_ms_) {
    keyed_since_ = 0;
    lock_until_ = now_ms + block_ms_;
    if (lock_until_ == 0) lock_until_ = 1;
    return true;
  }
  return false;
}

}  // namespace logic
