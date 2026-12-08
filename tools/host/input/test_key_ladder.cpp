// SF-INPUT host test: hal/sifli/key_ladder.h (the gyd7n6 one-line ADC key decoder) against a simulated ladder.
// Line model: parallel ladder fitted to the board's measured key voltages (KEY1 2985, KEY2 2590, KEY3 2200 mV):
// V = 3300 / (1 + r), r = 1 / sum(1 / r_k) over the pressed keys, r_k = 3300 / V_k - 1. Reads get noise and,
// as measured, occasional low outliers (the first read after a press, worst for KEY3).
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "key_ladder.h"

using namespace bobo::input::sifli::ladder;

namespace {

int g_fail = 0;
#define CHECK(c)                                                         \
  do {                                                                   \
    if (!(c)) {                                                          \
      std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);         \
      ++g_fail;                                                          \
    }                                                                    \
  } while (0)

constexpr double kVs = 3300.0;
const double kR[3] = {kVs / 2985.0 - 1.0, kVs / 2590.0 - 1.0, kVs / 2200.0 - 1.0};  // KEY1, KEY2, KEY3

double ladderMv(unsigned keys) {  // bit 0 KEY1, 1 KEY2, 2 KEY3
  double g = 0;
  for (int i = 0; i < 3; ++i)
    if (keys & (1u << i)) g += 1.0 / kR[i];
  return g == 0 ? 0.0 : kVs / (1.0 + 1.0 / g);
}

struct Ev {
  uint8_t bit;
  bool pressed;
  uint32_t t;
};

// A scripted line: key set over time, with a settle ramp after every change (RC, tau ms).
struct Line {
  struct Step {
    uint32_t t;
    unsigned keys;
  };
  std::vector<Step> steps;
  double tau = 0.5;
  unsigned keysAt(uint32_t t) const {
    unsigned k = 0;
    for (const auto& s : steps)
      if (s.t <= t) k = s.keys;
    return k;
  }
  double mvAt(double t) const {
    // exponential approach from the previous level to the new one
    double v = 0, prevT = 0;
    unsigned prev = 0;
    for (const auto& s : steps) {
      if (s.t > t) break;
      v = ladderMv(prev) + (v - ladderMv(prev)) * std::exp(-(s.t - prevT) / tau);
      prev = s.keys;
      prevT = s.t;
    }
    const double target = ladderMv(prev);
    return target + (v - target) * std::exp(-(t - prevT) / tau);
  }
};

struct Sim {
  Line line;
  Decoder dec;
  std::vector<Ev> evs;
  unsigned seed = 1;
  double noise = 8;          // +- mV uniform
  double outlierP = 0.0;     // probability a read is low by outlierMv
  double outlierMv = 300;
  std::vector<uint32_t> maskEdges;  // edges at these ms are lost (interrupt off during a read)
  uint32_t now = 0;
  uint32_t reads = 0;
  double rnd() {
    seed = seed * 1103515245u + 12345u;
    return ((seed >> 8) & 0xFFFF) / 65535.0;
  }
  bool level() { return line.mvAt(now) > 1500.0; }
  bool twoReads = true;  // the backend reads twice and keeps the higher (the outliers are one-sided, low)
  uint32_t oneRead() {
    ++reads;
    double v = line.mvAt(now) + (rnd() * 2 - 1) * noise;
    if (outlierP > 0 && rnd() < outlierP) v -= outlierMv;
    return v < 0 ? 0 : static_cast<uint32_t>(v);
  }
  uint32_t millivolts() {
    const uint32_t a = oneRead();
    if (!twoReads) return a;
    const uint32_t b = oneRead();
    return a > b ? a : b;
  }
  void key(uint8_t bit, bool pressed, uint32_t t, uint32_t, const char*) { evs.push_back({bit, pressed, t}); }
  void run(uint32_t endMs) {
    bool lvl = false;
    for (now = 0; now <= endMs; ++now) {
      const bool l = level();
      if (l != lvl) {
        lvl = l;
        bool lost = false;
        for (uint32_t m : maskEdges) lost = lost || m == now;
        if (!lost) dec.onEdge(now);
      }
      if (dec.due() != kNever && static_cast<int32_t>(now - dec.due()) >= 0) dec.tick(now, *this, *this);
    }
  }
  bool sawPower() const {
    for (const auto& e : evs)
      if (e.bit == kPower) return true;
    return false;
  }
  std::string str() const {
    std::string s;
    char b[48];
    for (const auto& e : evs) {
      std::snprintf(b, sizeof b, "%s%c@%u ", e.bit == kPower ? "P" : e.bit == kUp ? "U" : "D", e.pressed ? '+' : '-',
                    e.t);
      s += b;
    }
    return s;
  }
};

void single(unsigned key, uint8_t bit, const char* name) {
  Sim s;
  s.line.steps = {{100, key}, {250, 0}};
  s.run(400);
  std::printf("  %s: %s\n", name, s.str().c_str());
  CHECK(s.evs.size() == 2);
  if (s.evs.size() == 2) {
    CHECK(s.evs[0].bit == bit && s.evs[0].pressed);
    CHECK(s.evs[0].t >= 100 && s.evs[0].t <= 100 + 30);  // decided within 30 ms of the contact
    CHECK(s.evs[1].bit == bit && !s.evs[1].pressed);
    CHECK(s.evs[1].t >= 250 && s.evs[1].t <= 250 + 25);  // released within 25 ms
  }
  CHECK(s.dec.idle() && s.dec.held() == 0);
}

}  // namespace

int main() {
  std::printf("ladder voltages: K1 %.0f K2 %.0f K3 %.0f K2+K3 %.0f K1+K2 %.0f K1+K3 %.0f all %.0f\n", ladderMv(1),
              ladderMv(2), ladderMv(4), ladderMv(6), ladderMv(3), ladderMv(5), ladderMv(7));
  const Config c;
  // The model's two-key reads, and where the platform's windows put them.
  CHECK(std::fabs(ladderMv(6) - 2804) < 5);
  CHECK(ladderMv(6) >= 2973 - 190);  // inside the platform's KEY1 window: the U9 decode
  CHECK(classify(c, static_cast<uint32_t>(ladderMv(6))) == Class::UpDown);
  CHECK(classify(c, static_cast<uint32_t>(ladderMv(3))) == Class::Power);
  CHECK(classify(c, static_cast<uint32_t>(ladderMv(5))) == Class::Power);

  std::printf("[1] single keys\n");
  single(1, kPower, "KEY1");
  single(2, kUp, "KEY2");
  single(4, kDown, "KEY3");

  std::printf("[2] KEY2 + KEY3 together (U9): Up + Down, never Power\n");
  {
    Sim s;
    s.line.steps = {{100, 6}, {300, 0}};
    s.run(450);
    std::printf("  %s\n", s.str().c_str());
    CHECK(!s.sawPower());
    CHECK(s.evs.size() == 4);
    CHECK(s.dec.idle());
  }

  std::printf("[3] volume keys never map to Power (sweep)\n");
  {
    int runs = 0, power = 0, missing = 0;
    // every volume-only script: single, both, staggered both ways, rolling, with noise, outliers, ramps
    const unsigned scripts[][4] = {{2, 0, 0, 0}, {4, 0, 0, 0}, {6, 0, 0, 0}, {2, 6, 0, 0}, {4, 6, 0, 0},
                                   {2, 6, 4, 0}, {4, 6, 2, 0}, {6, 2, 6, 0}, {2, 6, 2, 6}, {6, 4, 6, 2}};
    for (const auto& sc : scripts)
      for (int gap = 10; gap <= 200; gap += 15)
        for (double tau : {0.3, 2.0, 6.0})
          for (double out : {0.0, 0.3})
            for (unsigned seed = 1; seed <= 3; ++seed) {
              Sim s;
              s.seed = seed * 7919u;
              s.line.tau = tau;
              s.outlierP = out;
              s.noise = 15;
              uint32_t t = 50;
              for (unsigned k : sc) {
                if (!k) break;
                s.line.steps.push_back({t, k});
                t += static_cast<uint32_t>(gap);
              }
              s.line.steps.push_back({t + 60, 0});
              s.run(t + 300);
              ++runs;
              if (s.sawPower()) {
                ++power;
                if (power <= 3) std::printf("  POWER in script %u%u%u%u gap %d tau %.1f: %s\n", sc[0], sc[1], sc[2],
                                            sc[3], gap, tau, s.str().c_str());
              }
              // every press ends released
              int down = 0;
              for (const auto& e : s.evs) down += e.pressed ? 1 : -1;
              if (down != 0 || !s.dec.idle()) ++missing;
            }
    std::printf("  runs=%d power=%d unbalanced=%d\n", runs, power, missing);
    CHECK(power == 0);
    CHECK(missing == 0);
  }

  std::printf("[4] low outliers (35 %% of single reads, as deep as measured: KEY3 360, KEY2 150 mV; KEY1 none seen,\n"
              "    modelled at 90 by source impedance 9k vs 21k/34k) still decide right\n");
  for (unsigned key : {1u, 2u, 4u}) {
    int wrong = 0, n = 0;
    for (unsigned seed = 1; seed <= 200; ++seed) {
      Sim s;
      s.seed = seed;
      s.outlierP = 0.35;
      s.outlierMv = key == 4 ? 360 : key == 2 ? 150 : 90;
      s.line.steps = {{40, key}, {200, 0}};
      s.run(320);
      ++n;
      const uint8_t want = key == 1 ? kPower : key == 2 ? kUp : kDown;
      bool ok = s.evs.size() == 2 && s.evs[0].bit == want && s.evs[0].pressed;
      if (!ok) {
        ++wrong;
        if (wrong <= 2) std::printf("  key %u seed %u: %s\n", key, seed, s.str().c_str());
      }
    }
    std::printf("  key %u: %d/%d wrong\n", key, wrong, n);
    CHECK(wrong == 0);
  }
  {
    // The same with ONE read per sample (what the platform does, once): how often KEY1 would be misnamed.
    int wrong = 0;
    for (unsigned seed = 1; seed <= 200; ++seed) {
      Sim s;
      s.seed = seed;
      s.twoReads = false;
      s.outlierP = 0.35;
      s.outlierMv = 150;
      s.line.steps = {{40, 1}, {200, 0}};
      s.run(320);
      if (!(s.evs.size() == 2 && s.evs[0].bit == kPower)) ++wrong;
      CHECK(!(s.evs.size() && s.evs[0].bit != kPower && s.evs[0].bit != kUp && s.evs[0].bit != kDown));
    }
    std::printf("  (single reads, KEY1 outliers 150 mV: %d/200 not named Power - why two reads per sample)\n", wrong);
  }

  std::printf("[5] lost edges: the release still ends the press (no key stays down)\n");
  {
    Sim s;
    s.line.steps = {{100, 4}, {180, 0}};
    s.maskEdges = {180};  // the falling edge happened while the interrupt was off
    s.run(400);
    std::printf("  %s\n", s.str().c_str());
    CHECK(s.evs.size() == 2 && !s.evs[1].pressed && s.evs[1].t <= 180 + 25);
    CHECK(s.dec.idle());
  }
  {
    Sim s;  // both edges of a quick re-press lost while held: the new key is still named on a re-read
    s.line.steps = {{100, 4}, {300, 2}, {500, 0}};
    s.run(700);
    std::printf("  key swap without a low gap: %s\n", s.str().c_str());
    CHECK(s.evs.size() == 4);
    if (s.evs.size() == 4) {
      CHECK(s.evs[0].bit == kDown && s.evs[0].pressed);
      CHECK(s.evs[1].bit == kDown && !s.evs[1].pressed);
      CHECK(s.evs[2].bit == kUp && s.evs[2].pressed);
      CHECK(s.evs[3].bit == kUp && !s.evs[3].pressed);
    }
  }

  std::printf("[6] staggered chord: KEY2 held, KEY3 joins and leaves\n");
  {
    Sim s;
    s.line.steps = {{100, 2}, {250, 6}, {500, 2}, {700, 0}};
    s.run(900);
    std::printf("  %s\n", s.str().c_str());
    CHECK(s.evs.size() == 4);
    if (s.evs.size() == 4) {
      CHECK(s.evs[0].bit == kUp && s.evs[0].pressed);
      CHECK(s.evs[1].bit == kDown && s.evs[1].pressed && s.evs[1].t > 250 && s.evs[1].t < 250 + 140);
      CHECK(s.evs[2].bit == kDown && !s.evs[2].pressed);
      CHECK(s.evs[3].bit == kUp && !s.evs[3].pressed);
    }
    CHECK(!s.sawPower());
  }

  std::printf("[7] power key with a slow contact (ramp through the lower windows)\n");
  for (double tau : {1.0, 3.0, 5.0}) {
    Sim s;
    s.line.tau = tau;
    s.line.steps = {{100, 1}, {400, 0}};
    s.run(600);
    std::printf("  tau %.0f ms: %s\n", tau, s.str().c_str());
    CHECK(s.evs.size() == 2 && s.evs[0].bit == kPower);
  }

  std::printf("[8] short tap (25 ms) and bounce\n");
  {
    Sim s;
    s.line.steps = {{100, 2}, {125, 0}};
    s.run(300);
    std::printf("  tap: %s\n", s.str().c_str());
    CHECK(s.evs.size() == 2 && s.evs[0].bit == kUp && s.evs[0].pressed && !s.evs[1].pressed);
  }
  {
    Sim s;
    s.line.steps = {{100, 1}, {101, 0}, {102, 1}, {104, 0}, {105, 1}, {300, 0}};
    s.run(500);
    std::printf("  bounce: %s\n", s.str().c_str());
    CHECK(s.evs.size() == 2 && s.evs[0].bit == kPower);
  }

  std::printf("[9] double press of the power key (gap 80 ms): two presses\n");
  {
    Sim s;
    s.line.steps = {{100, 1}, {200, 0}, {280, 1}, {380, 0}};
    s.run(600);
    std::printf("  %s\n", s.str().c_str());
    CHECK(s.evs.size() == 4);
  }

  std::printf("%s (%d failures)\n", g_fail ? "FAILED" : "PASSED", g_fail);
  return g_fail ? 1 : 0;
}
