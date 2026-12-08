// SF-INPUT: one owner at a time for the "bat1" ADC (key line channel 6, battery channel 11). The SDK driver holds its
// own lock only around a conversion; the key line read also switches PA34 to analog and back with its interrupt off,
// and enabling channel 6 while the battery's 22-sample read runs is outside that lock. hal/sifli/input.cpp (keys) and
// power_backend.cpp (battery) take this around their reads. Defined in input.cpp.
#pragma once

namespace bobo::sifli {
void adcLock();
void adcUnlock();
struct AdcGuard {
  AdcGuard() { adcLock(); }
  ~AdcGuard() { adcUnlock(); }
  AdcGuard(const AdcGuard&) = delete;
  AdcGuard& operator=(const AdcGuard&) = delete;
};
}  // namespace bobo::sifli
