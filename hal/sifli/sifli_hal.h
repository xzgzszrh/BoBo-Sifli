// SiFli-only entry points of the bobo-hal backend (board bring-up and
// measurement switches). Portable code includes only bobo/*.h.
#pragma once

#include <cstddef>
#include <cstdint>

#include "bobo/display.h"

#include "bobo/fs.h"

namespace bobo::fs {
// SF-M6: LittleFS on the 128 KiB "settings" partition at "/" (Volume::Internal; formats a blank partition).
bool mountInternal();
// Waits for the SDK's TF card probe to register `device`, then mounts FAT on "/sd" ("/" without internal FS).
bool mountSd(const char* device, uint32_t waitMs);
// SF-BTUSB: unmounts the card's FAT (the USB drive takes the raw block device); true when it is not mounted after.
bool unmountSd();
// DFS path of a volume path: Sd/Card -> "/sd" + path; Internal -> path (never into /sd). false on overflow.
bool dfsPath(Volume v, const char* path, char* out, size_t cap);
// Where the card is mounted ("/sd", or "/" in the fallback).
const char* cardRoot();

// SF-USERFIX (11-23, hal/sifli/sd_mount.cpp): the TF card's state for the UI, card-detect hot-plug.
enum class CardState : uint8_t {
  NoCard,      // no card in the slot (or removed)
  Mounted,     // FAT/exFAT mounted on /sd
  Unreadable,  // a card answers but has no FAT/exFAT volume BoBo (or ESP32 BoBo) can read: not mounted, untouched
  IoError,     // the card did not answer / reads fail
};
enum class CardEvent : uint8_t { None, Removed, Inserted, InsertedUnreadable };
CardState cardState();
const char* cardStateName(CardState s);
const char* cardStateWhy();
bool cardDetected();          // the slot's card-detect switch (PA51 low)
CardEvent takeCardEvent();    // UI loop: the last hot-plug event since the previous call
void startCardWatch();        // board start-up after mountSd(): the hot-plug worker
void printCardProbe();        // the read-only `bobo_sd probe` report, on the console/log
// mountSd() internals (sd_mount.cpp)
const char* chooseCardDevice(const char* device);
const char* retryCardDevice();
void noteCardMounted(const char* dev);
void noteCardMountFailed();
void noteCardUnmounted();
void noteNoCard(const char* why);
}  // namespace bobo::fs

namespace bobo::display::sifli {
enum class SubmitPolicy : uint8_t {
  DirtyRects,       // M2: only the dirty rectangles reach the driver (default)
  FullFrame,        // the whole frame, fast tile copy
  FullFrameLegacy,  // the whole frame through the driver's original per-pixel loop (M0/M1 behaviour)
};
void setSubmitPolicy(SubmitPolicy p);
SubmitPolicy submitPolicy();
const char* policyName(SubmitPolicy p);

// SF-M5: one refresh, phase by phase, in rt_tick_get() milliseconds (absolute, comparable with
// bobo::input event times). 0 = did not happen.
struct Timeline {
  uint32_t submitStart = 0;   // submit() entered
  uint32_t diffDone = 0;      // changed boxes known
  uint32_t queued = 0;        // last chunk handed to the driver
  uint32_t earlyPower = 0;    // prepare() started the panel supply (before submit)
  uint32_t powerOnStart = 0;  // driver started the supply (early or in the request)
  uint32_t powerOnDone = 0;
  uint32_t lastChunk = 0;     // the driver took the last chunk (lcd_task)
  uint32_t copied = 0;        // its pixels are in the scan buffer
  uint32_t prepared = 0;      // waveform chosen, frames known (quantize/table load done)
  uint32_t scanStart = 0;     // first waveform frame
  uint32_t visible = 0;       // last waveform frame scanned (what the user waits for)
  uint32_t returned = 0;      // submit() returned
  uint32_t pixels = 0;
  uint16_t boxes = 0;
  uint32_t diffUs = 0;
  const char* drawMode = "";  // FULL / INPUT(DU) / PARTIAL(GL16_FAST) / AUTO
};
Timeline lastTimeline();
// Driver mode name of the last completed refresh (GC, INPUT_DU, GL_FAST, GL, INIT ...).
const char* lastDriverMode();
// Called from the UI loop: drops an early power-up that no submit used (after 1 s).
void tick(uint32_t nowMs);
// Grey content updated with DU (Waveform::Text on a Gray4 frame) gets its grey edges back with one
// GL16_FAST pass over the same boxes; true when there is such a pass pending.
bool settlePending();
bool settle();
// Mono1 Fast -> DU (default) or GL16_FAST (false: measurements/comparison).
void setMonoFastDu(bool du);
// The frame of `format` without making it the active one (debug dumps).
FrameInfo peek(Format format);
// Format of the last submitted frame (what the glass shows).
Format shownFormat();
// The 1-bit frame as last submitted (the diff shadow; valid while shownFormat() == Mono1): the base of a grey
// pass that follows a plain Mono1 refresh (SiFli HalDisplay grey-plane overlay).
const uint8_t* shownMono1();
// SF-M7: the next submit, if it runs DU on the Gray4 frame, changes only black/white pixels (1-bit content
// merged over a grey page): no GL16_FAST settle pass is scheduled for it.
void markBinaryDu();
// No refresh running or powering down (non-blocking waitIdle()).
bool idle();
// SF-DISP: a submit whose changed boxes the caller already knows and has already written into the Gray4 diff
// shadow (the SiFli HalDisplay's fused merge / compose): no row diff, no shadow copy. count == 0: nothing changed.
bool submitSynced(Waveform mode, const Rect* boxes, size_t count, bool wait);
// The Gray4 diff shadow (= the Gray4 frame as last submitted) and how often frame(Gray4) was handed out: a fused
// writer that finds the count moved since its own frame() call cannot trust the frame and takes the full path.
uint8_t* gray4Shadow();
uint32_t gray4Lends();
// After a submitSynced() whose writer did not update the shadow: the backend's next own Gray4 row diff (dirty ==
// nullptr) takes the whole frame and resynchronizes the shadow.
void markGray4ShadowStale();
// ARC-MENU: blocks until the refresh in flight (if any) is on the glass; unlike waitIdle() not for the power-down.
void waitScanned();
// U-08: the next submit takes the whole frame (no dirty rectangles / row diff), whatever format the glass shows.
void forceWholeNext();
}  // namespace bobo::display::sifli
