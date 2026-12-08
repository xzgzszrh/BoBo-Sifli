// SF-INPUT (U11/U12): which power-key presses the SiFli RAM-keeping lock acts on. Portable (no SDK, no BoBo types):
// app/power_sifli.cpp drives it, tools/host/input tests it.
//
// The lock is not instant here: from the decision (the power key's release, or the auto-sleep timeout) to DEEP the
// UI thread prepares for ~1.6 s (画报 plan, state save, the lock frame, Wi-Fi off, the panel asleep - user log
// board log 02-passive.log: "lock prepared in 1660 ms"), and the wake is not instant either (press ->
// visible 0.66-2.6 s, the same log: 2586 ms on the file-transfer page). Key events keep queueing meanwhile.
// Before this gate:
//   - a second press during the lock's preparation (the user pressed again because nothing showed yet) waited in
//     the queue and woke the device the moment the lock was armed: "wake src=key locked_ms=1 press->wake_start=1625"
//     (02-passive.log:534) - U12, the screen locks and opens again;
//   - a press during the wake (the lock screen still on the glass) was a new lock press once released: 02-passive.log
//     :506 "power key released after 1453ms: lock" 0.6 s after the wake frame;
//   - after every wake the power key did nothing for a fixed 2 s (allowSleepAt), wake frame visible or not.
// The gate:
//   Locking  (decision -> armed)       a key lock ignores the presses made meanwhile: they neither wake it after
//                                      arming nor queue up (an auto-sleep lock is woken by them: the user is back)
//   Locked   (armed)                   a press that started after arming wakes
//   Waking   (wake -> frame visible    presses that started in it are the wake's: no lock, no power-off hold (their
//             + settle)                release is swallowed)
//   Awake                              the power key acts at once (no fixed 2 s)
#pragma once

#include <cstdint>

namespace bobo::app_sifli {

class LockGate {
 public:
  enum class Phase : uint8_t { Awake, Locking, Locked, Waking };
  static constexpr uint32_t kSettleMs = 300;      // after the wake frame is on the glass
  static constexpr uint32_t kWakeFrameMaxMs = 5000;  // no wake frame report within this: count it as shown

  Phase phase() const { return phase_; }
  bool fromKey() const { return fromKey_; }
  uint32_t armedAt() const { return armedAt_; }

  // The lock decision (enterSleep starts).
  void beginLock(uint32_t now, bool fromKey) {
    phase_ = Phase::Locking;
    lockAt_ = now;
    fromKey_ = fromKey;
    swallowHeld_ = false;
    wakeEndPending_ = false;
  }
  // T2 armed (enterSleep returned with the lock in place).
  void armed(uint32_t now) {
    phase_ = Phase::Locked;
    armedAt_ = now;
  }
  // The lock did not happen after all (power-off failed, ...).
  void abort() { phase_ = Phase::Awake; }

  // Locked: does a power-key press made at pressT wake?
  bool wakes(uint32_t pressT) const {
    if (phase_ != Phase::Locked) return false;
    const uint32_t from = fromKey_ ? armedAt_ : lockAt_;
    return static_cast<int32_t>(pressT - from) >= 0;
  }

  void beginWake(uint32_t now) {
    phase_ = Phase::Waking;
    wakeAt_ = now;
    visibleAt_ = 0;
    visibleKnown_ = false;
    swallowHeld_ = false;
    wakeEndPending_ = false;
  }
  // The wake's first frame is on the glass (display timeline).
  void wakeVisible(uint32_t when) {
    if (phase_ != Phase::Waking || visibleKnown_) return;
    visibleAt_ = when;
    visibleKnown_ = true;
  }

  // Awake / Waking: is a power-key press made at pressT part of the wake (swallowed)?
  bool swallows(uint32_t pressT) const {
    if (phase_ != Phase::Waking) return false;
    if (!visibleKnown_) return true;
    return static_cast<int32_t>(pressT - (visibleAt_ + kSettleMs)) < 0;
  }

  // Once per loop pass: Waking ends at frame visible + settle (or after kWakeFrameMaxMs without a report). Returns
  // true on the pass it ends.
  bool update(uint32_t now) {
    if (phase_ != Phase::Waking) return false;
    if (!visibleKnown_ && static_cast<int32_t>(now - (wakeAt_ + kWakeFrameMaxMs)) >= 0) wakeVisible(now);
    if (visibleKnown_ && static_cast<int32_t>(now - (visibleAt_ + kSettleMs)) >= 0) {
      phase_ = Phase::Awake;
      return true;
    }
    return false;
  }

  // One UI-loop pass while not locked (app/power_sifli.cpp powerBeforeActivity, before the shared serviceLoopSleep).
  //   pressedNow / pressT: a power press was first seen on this pass (wasPressed), made at pressT; held: it is down.
  // The press is judged by the phase it was made in (before this pass's update()): a press made inside the settle but
  // first seen by a pass after it is still the wake's. The end of the wake opens the power key (the caller lowers
  // allowSleepAt to now) on the first pass without a swallowed press held - also when a NEW press is held on that
  // pass. Before (v1436, board session s2, s2-05-keys.log:1110, bobo_lockt T=300 -> ignored 3/3):
  // the caller acted on update()'s one-shot only with the key up; with the UI loop idle after the wake frame, the
  // first pass after the settle was the press itself, the one-shot was spent while it was down, the fixed 2 s window
  // after the wake stayed, and its release did nothing - U11's "the lock key sometimes does nothing".
  struct Pass {
    bool swallow = false;     // the press is the wake's: count it, its release is swallowed
    bool holdWindow = false;  // a swallowed press is still held: the power key stays closed (allowSleepAt = now + 100)
    bool openWindow = false;  // the wake is over: the power key acts from now on (allowSleepAt = now)
  };
  Pass pass(uint32_t now, bool pressedNow, uint32_t pressT, bool held) {
    Pass r;
    if (pressedNow && swallows(pressT)) {
      r.swallow = true;
      swallowHeld_ = true;
    }
    if (update(now)) wakeEndPending_ = true;
    if (swallowHeld_) {
      if (held)
        r.holdWindow = true;
      else
        swallowHeld_ = false;
    }
    if (wakeEndPending_ && !swallowHeld_) {
      r.openWindow = true;
      wakeEndPending_ = false;
    }
    return r;
  }

 private:
  Phase phase_ = Phase::Awake;
  bool fromKey_ = true;
  bool visibleKnown_ = false;
  bool swallowHeld_ = false;     // a press swallowed as the wake's is still down
  bool wakeEndPending_ = false;  // the wake ended, the power key not opened yet (a swallowed press was held)
  uint32_t lockAt_ = 0, armedAt_ = 0, wakeAt_ = 0, visibleAt_ = 0;
};

}  // namespace bobo::app_sifli
