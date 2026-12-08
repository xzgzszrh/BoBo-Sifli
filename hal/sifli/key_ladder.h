// SF-INPUT (U9/U11): the gyd7n6 key line decoder. Portable (no SDK types): hal/sifli/input.cpp runs it on the
// board, tools/host/input tests it on the host.
//
// The board's three keys share one line, PA34 (also the only DEEP wake pin): each key pulls the line up through
// its own resistor against a common pull-down and the ADC (channel 6 of "bat1") tells the keys apart by the voltage.
// Measured on this board (the SDK ADC driver's "adc control origin data" lines in the board logs, 116 presses,
// 11-21 .. 11-23): KEY1 (power) 2977-2993 mV, KEY2 (up) 2577-2597, KEY3 (down) 2187-2208; low outliers down to
// 1843 (KEY3) and 2440 (KEY2), none for KEY1 - single reads 100 us after the pad switch, worse for the keys with the
// higher source impedance.
// A parallel ladder V = Vs / (1 + r_k) fits the three within 1 % (r = 0.106 / 0.274 / 0.500, i.e. 10k / 27k / 51k
// against 100k). Two keys at once read as one resistor r1*r2/(r1+r2): KEY2 + KEY3 = 2804 mV, which is inside the
// platform's KEY1 window (board.conf: 2973 +- 190 = 2783..3163) - pressing both volume keys was decoded as the power
// key and locked the screen (U9). KEY1 together with KEY2 or KEY3 reads 3045-3075 mV, above KEY1 alone.
// The platform service (SiFli-EPD-Platform buttons.c over SDK middleware/button/button.c) decodes ONE read taken
// right after its 20 ms digital debounce, with the line interrupt off while it waits for the ADC lock, and gives the
// release to whatever that read named. This decoder instead
//   - samples until two reads agree (three for Up+Down) and only then names the keys,
//   - names KEY2 + KEY3 as Up + Down - never Power (only a read >= powerLo, i.e. KEY1 pressed, is Power),
//   - follows a held line: a second key joining or leaving changes the set (Press / Release of that key),
//   - ends every press from the line level itself, so a lost edge cannot leave a key down (a stuck Down blocked the
//     power key: power::serviceLoopSleep only acts while BTN_DOWN is up - U11).
#pragma once

#include <cstdint>

namespace bobo::input::sifli::ladder {

// Key bits (the backend maps them to BTN_POWER / BTN_UP / BTN_DOWN).
enum : uint8_t { kPower = 1u << 0, kUp = 1u << 1, kDown = 1u << 2 };

// What one line voltage means.
enum class Class : uint8_t { Low, Partial, Down, Up, UpDown, Power };

struct Config {
  uint16_t lowMv = 1000;                   // below: the line is released
  uint16_t downLo = 1950, downHi = 2380;   // KEY3 2200 (outliers seen down to 1997 still named Down)
  uint16_t upLo = 2400, upHi = 2690;       // KEY2 2590
  uint16_t chordLo = 2710, chordHi = 2880; // KEY2 + KEY3 2804
  uint16_t powerLo = 2900;                 // KEY1 2985 alone, 3045-3075 with another key
  uint16_t stableMv = 30;                  // consecutive reads this close agree
  uint8_t stableN = 2;                     // agreeing reads to name the keys (Up + Down: one more)
  uint16_t settleMs = 12;                  // first read this long after the line edge (contact bounce)
  uint16_t sampleMs = 6;                   // read period while deciding / confirming
  uint16_t decideMaxMs = 150;              // undecided this long: the last valid read decides
  uint16_t heldLevelMs = 10;               // while held: line level period
  uint16_t heldAdcMs = 100;                // while held: ADC re-read period (a key joining / leaving)
  uint8_t lowN = 2;                        // consecutive low reads = released
};

inline Class classify(const Config& c, uint32_t mv) {
  if (mv < c.lowMv) return Class::Low;
  if (mv >= c.powerLo) return Class::Power;
  if (mv >= c.chordLo && mv <= c.chordHi) return Class::UpDown;
  if (mv >= c.upLo && mv <= c.upHi) return Class::Up;
  if (mv >= c.downLo && mv <= c.downHi) return Class::Down;
  return Class::Partial;
}

inline uint8_t keysOf(Class k) {
  switch (k) {
    case Class::Power:
      return kPower;
    case Class::UpDown:
      return kUp | kDown;
    case Class::Up:
      return kUp;
    case Class::Down:
      return kDown;
    default:
      return 0;
  }
}

inline const char* className(Class k) {
  switch (k) {
    case Class::Low:
      return "low";
    case Class::Partial:
      return "partial";
    case Class::Down:
      return "down";
    case Class::Up:
      return "up";
    case Class::UpDown:
      return "up+down";
    case Class::Power:
      return "power";
  }
  return "?";
}

constexpr uint32_t kNever = 0xFFFFFFFFu;

// Drive: onEdge(now) on every line interrupt; tick(now, io, out) whenever now >= due() (and after onEdge).
//   Io:  bool level();               the line's digital level (true = a key holds it up)
//        uint32_t millivolts();      one ADC read of the line
//   Out: void key(uint8_t bit, bool pressed, uint32_t tMs, uint32_t mv, const char* why);
class Decoder {
 public:
  explicit Decoder(const Config& c = Config{}) : c_(c) {}
  const Config& config() const { return c_; }
  bool idle() const { return st_ == St::Idle; }
  uint8_t held() const { return held_; }
  uint32_t due() const { return st_ == St::Idle ? kNever : due_; }
  uint32_t edges() const { return edges_; }
  uint32_t reads() const { return reads_; }
  uint32_t drops() const { return drops_; }

  void onEdge(uint32_t now) {
    ++edges_;
    if (st_ == St::Idle) {
      st_ = St::Deciding;
      edgeAt_ = now;
      due_ = now + c_.settleMs;
      low_ = stable_ = 0;
      prev_ = last_ = Class::Low;
      prevMv_ = lastMv_ = 0;
      return;
    }
    if (st_ == St::Held) {  // the line moved while held: confirm the set soon (a release is caught by the level)
      recheck_ = true;
      if (static_cast<int32_t>(due_ - (now + c_.sampleMs)) > 0) due_ = now + c_.sampleMs;
    }
  }

  template <class Io, class Out>
  void tick(uint32_t now, Io& io, Out& out) {
    if (st_ == St::Idle || static_cast<int32_t>(now - due_) < 0) return;
    if (st_ == St::Deciding)
      decide(now, io, out);
    else
      follow(now, io, out);
  }

 private:
  enum class St : uint8_t { Idle, Deciding, Held };

  static uint32_t absDiff(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

  template <class Out>
  void change(uint8_t to, uint32_t now, uint32_t mv, Out& out, const char* why) {
    const uint8_t gone = static_cast<uint8_t>(held_ & ~to), come = static_cast<uint8_t>(to & ~held_);
    for (uint8_t b = kPower; b <= kDown; b = static_cast<uint8_t>(b << 1))
      if (gone & b) out.key(b, false, now, mv, why);
    for (uint8_t b = kPower; b <= kDown; b = static_cast<uint8_t>(b << 1))
      if (come & b) out.key(b, true, now, mv, why);
    held_ = to;
  }

  template <class Out>
  void hold(uint8_t keys, uint32_t now, uint32_t mv, Out& out, const char* why) {
    change(keys, now, mv, out, why);
    st_ = St::Held;
    low_ = 0;
    cand_ = candN_ = 0;
    recheck_ = false;
    nextAdc_ = now + c_.heldAdcMs;
    due_ = now + c_.heldLevelMs;
  }

  template <class Io, class Out>
  void decide(uint32_t now, Io& io, Out& out) {
    const uint32_t mv = io.millivolts();
    ++reads_;
    const Class k = classify(c_, mv);
    if (k == Class::Low) {
      if (++low_ >= c_.lowN) {  // up again before the keys were named: a tap shorter than the decision
        if (last_ != Class::Low && keysOf(last_)) {
          change(keysOf(last_), now, lastMv_, out, "tap");
          change(0, now, lastMv_, out, "tap");
        } else {
          ++drops_;
        }
        st_ = St::Idle;
        return;
      }
      due_ = now + c_.sampleMs;
      return;
    }
    low_ = 0;
    if (k == Class::Partial) {
      stable_ = 0;
      prev_ = Class::Partial;
    } else {
      stable_ = (k == prev_ && absDiff(mv, prevMv_) <= c_.stableMv) ? static_cast<uint8_t>(stable_ + 1) : 1;
      prev_ = last_ = k;
      prevMv_ = lastMv_ = mv;
      const uint8_t need = k == Class::UpDown ? static_cast<uint8_t>(c_.stableN + 1) : c_.stableN;
      if (stable_ >= need) {
        hold(keysOf(k), now, mv, out, "press");
        return;
      }
    }
    if (static_cast<int32_t>(now - (edgeAt_ + c_.decideMaxMs)) >= 0) {
      // Never two agreeing reads: the last valid one decides; none at all: follow the line without a key (a later
      // re-read can still name one).
      if (last_ != Class::Low) {
        hold(keysOf(last_), now, lastMv_, out, "late");
      } else {
        ++drops_;
        hold(0, now, mv, out, "none");
      }
      return;
    }
    due_ = now + c_.sampleMs;
  }

  template <class Io, class Out>
  void follow(uint32_t now, Io& io, Out& out) {
    if (!io.level()) {
      if (++low_ >= c_.lowN) {
        change(0, now, 0, out, "release");
        st_ = St::Idle;
        return;
      }
      due_ = now + c_.heldLevelMs;
      return;
    }
    low_ = 0;
    if (recheck_ || static_cast<int32_t>(now - nextAdc_) >= 0) {
      recheck_ = false;
      const uint32_t mv = io.millivolts();
      ++reads_;
      nextAdc_ = now + c_.heldAdcMs;
      const Class k = classify(c_, mv);
      if (k != Class::Low && k != Class::Partial) {
        const uint8_t keys = keysOf(k);
        if (keys == held_) {
          cand_ = candN_ = 0;
        } else {
          if (keys == cand_ && absDiff(mv, candMv_) <= c_.stableMv)
            ++candN_;
          else
            cand_ = keys, candN_ = 1;
          candMv_ = mv;
          const uint8_t need = keys == (kUp | kDown) ? static_cast<uint8_t>(c_.stableN + 1) : c_.stableN;
          if (candN_ >= need) {
            change(keys, now, mv, out, "change");
            cand_ = candN_ = 0;
          } else {
            nextAdc_ = now + c_.sampleMs;  // confirm soon
          }
        }
      }
    }
    const uint32_t lv = now + c_.heldLevelMs;
    due_ = static_cast<int32_t>(nextAdc_ - lv) < 0 ? nextAdc_ : lv;
  }

  Config c_;
  St st_ = St::Idle;
  uint8_t held_ = 0;
  uint32_t due_ = 0, edgeAt_ = 0, nextAdc_ = 0;
  uint8_t low_ = 0, stable_ = 0;
  Class prev_ = Class::Low, last_ = Class::Low;
  uint32_t prevMv_ = 0, lastMv_ = 0;
  uint8_t cand_ = 0, candN_ = 0;
  uint32_t candMv_ = 0;
  bool recheck_ = false;
  uint32_t edges_ = 0, reads_ = 0, drops_ = 0;
};

}  // namespace bobo::input::sifli::ladder
