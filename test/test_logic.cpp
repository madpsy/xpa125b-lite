// Host-side tests for logic.cpp: run test/run.sh.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../logic.h"

using namespace logic;

static int failures = 0;
static int checks = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    checks++;                                                          \
    if (!(cond)) {                                                     \
      failures++;                                                      \
      fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
    }                                                                  \
  } while (0)

static RigReply::Status feedAll(RigReply &r, const char *s) {
  RigReply::Status st = RigReply::PENDING;
  for (; *s; s++) {
    st = r.feed(*s);
    if (st != RigReply::PENDING) return st;
  }
  return st;
}

static void bands() {
  CHECK(bandForHz(1840000).meters == 160);
  CHECK(bandForHz(3573000).meters == 80);
  CHECK(bandForHz(5357000).meters == 60);
  CHECK(bandForHz(7074000).meters == 40);
  CHECK(bandForHz(10136000).meters == 30);
  CHECK(bandForHz(14074000).meters == 20);
  CHECK(bandForHz(14074000).pwm == 150);
  CHECK(bandForHz(18100000).meters == 17);
  CHECK(bandForHz(21074000).meters == 15);
  CHECK(bandForHz(24915000).meters == 12);
  CHECK(bandForHz(27555000).meters == 11);
  CHECK(bandForHz(28074000).meters == 10);
  CHECK(bandForHz(29999999).meters == 10);
  CHECK(bandForHz(50313000).meters == 6);
  CHECK(bandForHz(50313000).pwm == 255);
  // Outside the amp's bands: unknown, so TX is refused.
  CHECK(bandForHz(0).meters == 0);
  CHECK(bandForHz(475000).meters == 0);
  CHECK(bandForHz(4000000).meters == 0);
  CHECK(bandForHz(144174000).meters == 0);
  CHECK(bandForMeters(40).pwm == 95);
  CHECK(bandForMeters(30).pwm == 128);
  CHECK(bandForMeters(2).meters == 0);
}

static void fa() {
  FaParser p;
  uint32_t hz = 0;
  int got = 0;
  for (const char *s = "FA00014074000;"; *s; s++) got += p.feed(*s, hz);
  CHECK(got == 1 && hz == 14074000);
  // Noise before and between frames, a short frame, a long frame, a frame broken by a new 'F'.
  got = 0;
  for (const char *s = "xx;FA0007074000;FA000070740000;FA0FA00007074000;\r\nFA00050313000;"; *s; s++) {
    if (p.feed(*s, hz)) got++;
  }
  CHECK(got == 2);
  CHECK(hz == 50313000);
  CHECK(p.frames() == 3);
  CHECK(p.errors() == 3);
}

static void rig() {
  RigReply r;
  r.begin(RigReply::PTT);
  CHECK(feedAll(r, "1\n") == RigReply::DONE && r.ptt);
  r.begin(RigReply::PTT);
  CHECK(feedAll(r, "0\r\n") == RigReply::DONE && !r.ptt);
  r.begin(RigReply::PTT);
  CHECK(feedAll(r, "RPRT -11\n") == RigReply::FAILED && r.rprt == -11);
  // A frequency where PTT was expected (a reply out of step): refused, not read as PTT.
  r.begin(RigReply::PTT);
  CHECK(feedAll(r, "14074000\n") == RigReply::FAILED);

  r.begin(RigReply::FREQ);
  CHECK(feedAll(r, "14074000\n") == RigReply::DONE && r.hz == 14074000);
  r.begin(RigReply::FREQ);
  CHECK(feedAll(r, "7074000.000000\n") == RigReply::DONE && r.hz == 7074000);
  r.begin(RigReply::FREQ);
  CHECK(feedAll(r, "RPRT -1\n") == RigReply::FAILED);

  // Mode takes two lines; the first alone is not the end of it.
  r.begin(RigReply::MODE);
  CHECK(feedAll(r, "PKTUSB\n") == RigReply::PENDING);
  CHECK(feedAll(r, "3000\n") == RigReply::DONE);
  CHECK(strcmp(r.mode, "PKTUSB") == 0 && r.passband == 3000);
  r.begin(RigReply::MODE);
  CHECK(feedAll(r, "RPRT -8\n") == RigReply::FAILED);

  r.begin(RigReply::SET_PTT);
  CHECK(feedAll(r, "RPRT 0\n") == RigReply::DONE);
  r.begin(RigReply::SET_PTT);
  CHECK(feedAll(r, "RPRT -9\n") == RigReply::FAILED);

  // A line longer than any reply: overflow, so the caller resynchronises.
  r.begin(RigReply::FREQ);
  char junk[80];
  memset(junk, '9', sizeof(junk) - 1);
  junk[sizeof(junk) - 1] = '\0';
  CHECK(feedAll(r, junk) == RigReply::TOO_LONG);
}

static void gate() {
  Gate g;
  CHECK(refuse(g) == Refusal::MODE);
  g.mode_allows = true;
  CHECK(refuse(g) == Refusal::BAND);
  g.band_known = true;
  CHECK(refuse(g) == Refusal::NONE);
  g.locked = true;
  CHECK(refuse(g) == Refusal::LOCKOUT);
  g.updating = true;
  CHECK(refuse(g) == Refusal::BUSY);
}

static void guard() {
  TxGuard t;
  t.configure(300, 60);
  CHECK(!t.update(1000, true));
  CHECK(t.keyedMs(2000) == 1000);
  CHECK(!t.update(300999, true));
  CHECK(t.update(301000, true));  // 300 s keyed: trips
  CHECK(t.locked(301000));
  CHECK(t.lockRemainingMs(331000) == 30000);
  CHECK(!t.update(331000, false));
  CHECK(t.locked(360999));
  CHECK(!t.locked(361000));
  t.update(361000, false);
  CHECK(!t.locked(361000));
  // Unkeying restarts the count.
  CHECK(!t.update(400000, true));
  CHECK(!t.update(500000, false));
  CHECK(!t.update(510000, true));
  CHECK(!t.update(800000, true));
  CHECK(t.update(810000, true));
  // A limit of 0 disables it.
  TxGuard off;
  off.configure(0, 60);
  CHECK(!off.update(1, true));
  CHECK(!off.update(100000000, true));
  // Across the millis() wrap.
  TxGuard w;
  w.configure(10, 5);
  CHECK(!w.update(0xFFFFF000u, true));
  CHECK(w.update(0xFFFFF000u + 10000u, true));
  CHECK(w.locked(0xFFFFF000u + 14000u));
  CHECK(!w.locked(0xFFFFF000u + 15000u));
}

static void stats() {
  Stat s;
  s.add(3);
  s.add(1);
  s.add(5);
  CHECK(s.n == 3 && s.min_us == 1 && s.max_us == 5 && fabsf(s.avg() - 3) < 1e-6f);
  s.reset();
  CHECK(s.n == 0 && s.avg() == 0);
}

int main() {
  bands();
  fa();
  rig();
  gate();
  guard();
  stats();
  printf("%d checks, %d failed\n", checks, failures);
  return failures ? 1 : 0;
}
