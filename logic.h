// Pure logic with no Arduino dependencies, so it can be unit tested on the host (see test/).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace logic {

// ---------------------------------------------------------------- bands

struct Band {
  uint8_t meters;  // 160, 80, ... 6; 0 = unknown
  uint8_t pwm;     // XPA125B band voltage as an 8-bit PWM duty (through the controller's RC filter)
};

// The bands the amp knows, lowest first.
extern const Band BANDS[];
extern const size_t BAND_COUNT;

// The band for a frequency in Hz (meters 0 if it's outside every band the amp covers).
Band bandForHz(uint32_t hz);
// The band with these meters (meters 0 if there is none).
Band bandForMeters(int meters);

// ---------------------------------------------------------------- Hermes-Lite UART

// Reads the Hermes-Lite's Kenwood-style "FA00014074000;" frames one character at a time. Anything malformed is dropped
// and the parser resynchronises on the next 'F'.
class FaParser {
 public:
  // True when c completes a frame; hz is then the frequency.
  bool feed(char c, uint32_t &hz);
  uint32_t frames() const { return frames_; }
  uint32_t errors() const { return errors_; }

 private:
  enum State : uint8_t { WANT_F, WANT_A, DIGITS };
  State state_ = WANT_F;
  uint8_t n_ = 0;
  char digits_[12] = {};
  uint32_t frames_ = 0;
  uint32_t errors_ = 0;
};

// ---------------------------------------------------------------- rigctl replies

// Hamlib rigctld (default protocol) replies, framed by the command that was sent, so a late or extra line can never
// be taken as the answer to a different question:
//   t -> "0\n" | "1\n"          f -> "14074000\n"        m -> "USB\n2400\n"        T 0 -> "RPRT 0\n"
// Any command may instead answer "RPRT -n\n" (an error).
class RigReply {
 public:
  enum Cmd : uint8_t { NONE = 0, PTT = 't', FREQ = 'f', MODE = 'm', SET_PTT = 'T' };
  enum Status : uint8_t { PENDING, DONE, FAILED, TOO_LONG };

  void begin(Cmd cmd);
  Cmd cmd() const { return cmd_; }
  // Feeds one received byte. DONE: the reply is complete and parsed. FAILED: complete, but an error or unparsable.
  // TOO_LONG: a line too long to be a reply (the connection should be dropped to resynchronise).
  Status feed(char c);

  // Results once DONE.
  bool ptt = false;
  uint32_t hz = 0;
  char mode[16] = {};
  int32_t passband = 0;
  int rprt = 0;  // the RPRT code, if the reply was one

 private:
  Status lineDone();
  Cmd cmd_ = NONE;
  uint8_t lines_ = 0;
  uint8_t len_ = 0;
  char line_[40] = {};
};

// ---------------------------------------------------------------- PTT gate

enum class Refusal : uint8_t {
  NONE = 0,
  BAND,     // the band isn't known
  LOCKOUT,  // the TX time limit tripped
  MODE,     // this source doesn't key the amp in the current mode
  BUSY,     // a firmware update is running
};

const char *refusalName(Refusal r);

struct Gate {
  bool mode_allows = false;
  bool band_known = false;
  bool locked = false;
  bool updating = false;
};

// Whether a request to key the amp is allowed. Unkeying is always allowed.
Refusal refuse(const Gate &g);

// ---------------------------------------------------------------- TX time limit

// Counts how long the amp has been keyed and trips a lockout past the limit.
class TxGuard {
 public:
  void configure(uint32_t limit_s, uint32_t block_s) {
    limit_ms_ = limit_s * 1000u;
    block_ms_ = block_s * 1000u;
  }
  // Call regularly with the output state. True on the call that trips the limit (the caller then unkeys).
  bool update(uint32_t now_ms, bool keyed);
  bool locked(uint32_t now_ms) const { return lock_until_ != 0 && (int32_t)(lock_until_ - now_ms) > 0; }
  uint32_t lockRemainingMs(uint32_t now_ms) const { return locked(now_ms) ? lock_until_ - now_ms : 0; }
  uint32_t keyedMs(uint32_t now_ms) const { return keyed_since_ ? now_ms - keyed_since_ : 0; }
  void clearLock() { lock_until_ = 0; }

 private:
  uint32_t limit_ms_ = 0;
  uint32_t block_ms_ = 0;
  uint32_t keyed_since_ = 0;  // 0: not keyed
  uint32_t lock_until_ = 0;   // 0: not locked
};

// ---------------------------------------------------------------- latency statistics

struct Stat {
  uint32_t n = 0;
  float min_us = 0, max_us = 0, sum_us = 0;
  void add(float us) {
    if (n == 0 || us < min_us) min_us = us;
    if (n == 0 || us > max_us) max_us = us;
    sum_us += us;
    n++;
  }
  float avg() const { return n ? sum_us / (float)n : 0; }
  void reset() { *this = Stat(); }
};

}  // namespace logic
