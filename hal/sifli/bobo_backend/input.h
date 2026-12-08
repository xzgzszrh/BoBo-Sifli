// bobo-hal SiFli backend for <bobo/input.h> (port/step5-input 30b0267c interface; SF-M6).
//
// Event layer: a real queue. The touch thread (FT5446 on I2C2, IRQ pin 2, rt_device "touch") and the
// platform button service (ADC ladder channel 6: KEY1/KEY2/KEY3, KEY1 = PA34 interrupt) push debounced
// Press/Release and Down/Move/Up into one bobo::os queue (hal/sifli/input.cpp); poll() runs the portable
// EventPump (KeyClassifier + TouchClassifier) over it, so Short follows Press at once for keys without a
// long-press policy (the default) - the SF-M5 "act on key-down" behaviour now comes from the interface.
// Frame layer: Device = the portable EventFrame (<bobo/input_frame.h>), one instance, loop task only.
//
// Keys: SF-INPUT's line decoder (hal/sifli/key_ladder.h) on PA34 + ADC channel 6 replaces the platform's buttons.c;
// KEY2 + KEY3 together = Up + Down (never Power).
// Key map (gyd7n6): KEY1 -> BTN_POWER, KEY2 -> BTN_UP, KEY3 -> BTN_DOWN. No Back/Confirm keys: on this
// board Back is the left-edge swipe / header back tap, as on the 3.97" and 4.7" ESP32 boards.
// Touch x/y: panel-native pixels (1216 x 684, the Mono1 frame's orientation): the FT5446 reports the
// portrait 684 x 1216 the platform UI uses; input.cpp rotates it into the frame's coordinates.
#pragma once

#include <bobo/input_classify.h>
#include <bobo/input_frame.h>

#include <cstddef>
#include <cstdint>

namespace bobo::input {

using Device = EventFrame;

namespace sifli {
bool begin();
bool poll(Event& event, uint32_t waitMs);
bool post(const Event& event);
void setKeyPolicy(uint8_t key, KeyPolicy policy);
KeyPolicy keyPolicy(uint8_t key);
uint32_t nextSampleMs();
Caps caps();
extern EventFrame g_frame;
// Development: log every raw event's driver->poll latency (bobo_input console).
void setTrace(bool on);
// SF-INPUT (U13): every raw (non-derived) touch event poll() hands out, on the polling (UI loop) thread.
using TouchObserver = void (*)(const Event&);
void setTouchObserver(TouchObserver observer);
// The current touch contact belongs to a system gesture: the frame hides it from pages until it is over.
void claimTouchContact();
// SF-INPUT (U11): look at the key line now (power_backend: after a KEY1 wake from DEEP).
void kickKeys();
// Keys the line decoder holds down (hal/sifli/key_ladder.h bits: 1 power, 2 up, 4 down).
uint8_t keysHeld();
// Test (bobo_keys sim, bobo_lockt): the decoder reads a scripted line voltage instead of the ADC - its events take the
// physical key's path (queue -> frame -> lock gate). False: the line is busy.
bool simulateLine(uint32_t holdMs, const uint32_t* mv, const uint32_t* fromMs, int n);
bool simulateKey(uint32_t mv, uint32_t holdMs);
bool keyLineIdle();
// Physical inputs seen so far (keys decoded from the line + touch contacts from the IC): a test stops when it moves.
uint32_t realInputCount();
}  // namespace sifli

BOBO_INLINE bool poll(Event& event, uint32_t waitMs) { return sifli::poll(event, waitMs); }
BOBO_INLINE bool post(const Event& event) { return sifli::post(event); }
BOBO_INLINE void dispatch(const Event& event) { sifli::g_frame.push(event); }
BOBO_INLINE bool setKeyPolicy(uint8_t key, KeyPolicy policy) {
  sifli::setKeyPolicy(key, policy);
  return true;
}
BOBO_INLINE KeyPolicy keyPolicy(uint8_t key) { return sifli::keyPolicy(key); }
BOBO_INLINE uint32_t nextSampleMs() { return sifli::nextSampleMs(); }
BOBO_INLINE Caps caps() { return sifli::caps(); }
BOBO_INLINE size_t wakeSources(WakeSource* out, size_t max) {
  // KEY1 (PA34) is the only deep wake pin; touch IRQ and KEY1 wake LIGHT sleep (board_pm.c).
  const WakeSource all[] = {{Kind::Key, BTN_POWER, true, true}, {Kind::Touch, 0, true, false}};
  size_t n = 0;
  for (; n < max && n < sizeof(all) / sizeof(all[0]); ++n) out[n] = all[n];
  return n;
}
BOBO_INLINE bool boardHasTouch() { return true; }
BOBO_INLINE bool boardHasHomeKey() { return false; }

// ---- frame layer --------------------------------------------------------------------------------------------
inline Device& device() { return sifli::g_frame; }
inline void begin() { sifli::begin(); }
inline void update() { sifli::g_frame.update(); }
inline bool isPressed(uint8_t key) { return sifli::g_frame.isPressed(key); }
inline bool wasPressed(uint8_t key) { return sifli::g_frame.wasPressed(key); }
inline bool wasReleased(uint8_t key) { return sifli::g_frame.wasReleased(key); }
inline bool wasAnyPressed() { return sifli::g_frame.wasAnyPressed(); }
inline bool wasAnyReleased() { return sifli::g_frame.wasAnyReleased(); }
inline unsigned long getHeldTime() { return sifli::g_frame.getHeldTime(); }
inline unsigned long getPowerButtonHeldTime() { return sifli::g_frame.getPowerButtonHeldTime(); }
inline bool rawInputActive() { return sifli::g_frame.rawInputActive(); }
inline bool hasTouch() { return sifli::g_frame.hasTouch(); }
inline bool hasHomeKey() { return sifli::g_frame.hasHomeKey(); }
inline bool hasEdgeSideButtons() { return sifli::g_frame.hasEdgeSideButtons(); }
inline bool wasTouchActivity() { return sifli::g_frame.wasTouchActivity(); }
inline unsigned long lastTouchHeldMs() { return sifli::g_frame.lastTouchHeldMs(); }
inline bool isUsbConnected() { return sifli::g_frame.isUsbConnected(); }
inline bool wasUsbStateChanged() { return sifli::g_frame.wasUsbStateChanged(); }
inline void setSharedConfirmPowerShortPressEmitsPower(bool on) {
  sifli::g_frame.setSharedConfirmPowerShortPressEmitsPower(on);
}
inline bool verifyPowerButtonWakeup() { return sifli::g_frame.verifyPowerButtonWakeup(); }
inline WakeupReason getWakeupReason() { return sifli::g_frame.getWakeupReason(); }
inline void devPress(uint8_t key, uint32_t holdMs) { sifli::g_frame.devPress(key, holdMs); }

}  // namespace bobo::input
