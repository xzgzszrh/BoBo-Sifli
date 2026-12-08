// bobo-hal SiFli backend for <bobo/audio.h> (port/audio-usb 626cb32b interface; contract: "bobo::audio /
// bobo::usb"). Included at the end of <bobo/audio.h>.
//
// Board sf32lb57-epd-gyd7n6: speaker = AUDCODEC DAC -> NS4150B (CTRL PA54), mic = PDM1 (MIC1, supply PA57); no wired
// headset jack; Bluetooth audio needs the SiFli Bluetooth host, which bobo-sifli does not link yet (Route::Bluetooth
// and Route::Headset: open() fails). The link is two SDK audio server clients (hal/sifli/audio_sifli.h): an Output
// (AUDIO_TYPE_LOCAL_MUSIC TX) and a Capture (PDM1 RX), both at the session's rate, mono 16-bit - so a Slot is one
// 16-bit sample and nothing is converted. The audio server's codec volume stays at full scale (level 15); BoBo's
// volume is the squared software curve in speakerSample(), as on ESP32. Every open client holds a
// bobo::power::Constraint (T0) until it closes.
// Pipes: a byte ring + one rt_event (data / room flags) in the caller's control block, FreeRTOS static stream buffer
// rules (storage of n bytes holds n - 1; a send waits for room for all of it, then writes what fits; a receive waits
// only while empty, wakes at the trigger level). One producer, one consumer, thread context only.
#pragma once

#include <rthw.h>
#include <rtthread.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace bobo::audio {

// ---- the board --------------------------------------------------------------------------------------------------
// Speaker and microphone both (the bobo-hal audio interface of 2.5.6: VoiceAudio sizes its queues by these).
inline constexpr bool kHasSpeaker = true;
inline constexpr bool kHasMic = true;
inline constexpr bool kSupported = kHasSpeaker && kHasMic;
namespace sifli_detail {
bool amplifier(bool on);
bool open(In& in, Out& out, uint32_t rate, Route route);
void close(In& in, Out& out);
bool read(In in, void* dst, size_t bytes, size_t* got, uint32_t timeoutMs);
bool write(Out out, const void* src, size_t bytes, size_t* written, uint32_t timeoutMs);
}  // namespace sifli_detail

// NS4150B enable (PA54). The SDK also switches it per speaker client (on at open + 120 ms start-up, off at close);
// on() waits out the NS4150B start-up when it was off.
BOBO_INLINE bool amplifier(bool on) { return sifli_detail::amplifier(on); }
// No module-clocked link on this board.
inline constexpr int kWordClockPin = -1;
inline constexpr int kBitClockPin = -1;
BOBO_INLINE uint32_t countEdges(int, uint32_t) { return 0; }

// ---- link frames: mono 16-bit -------------------------------------------------------------------------------------
using Slot = int16_t;
inline constexpr size_t kSlotsPerFrame = 1;
BOBO_INLINE int16_t micSample(Slot slot, int extraShift = 0) { return static_cast<int16_t>(slot >> extraShift); }
BOBO_INLINE Slot speakerSample(int16_t s, uint8_t volume) {
  return static_cast<Slot>(static_cast<int32_t>(s) * volume * volume / 10000);
}
BOBO_INLINE int16_t playedSample(Slot slot) { return slot; }
BOBO_INLINE void setFrame(Slot* frame, Slot slot) { frame[0] = slot; }

// ---- the link -----------------------------------------------------------------------------------------------------
// SF-AUDIO A1 (feature/port 83eb9526): the direction is accepted and both clients still open, as before the snapshot
// move (the contract allows a backend to open a direction lazily; the speaker-on-first-write saving is SF-AUDIO's to
// make and measure). So a read on a Play-only session returns microphone samples, not a timeout - VoiceAudio's
// SystemPlayback never reads.
BOBO_INLINE bool open(In& in, Out& out, uint32_t rate, Route route, Direction) {
  return sifli_detail::open(in, out, rate, route);
}
// SF-AUDIO A2: play-only sessions run at the link rate, as every session did before the snapshot move.
inline constexpr uint32_t kMediaRate = 0;
// SF-AUDIO A4: link frames between write() returning and the sound leaving the speaker. Not measured on SiFli yet: the
// ESP32 value LocalPlaybackOutput used on every board before A4 (960 + rate / 10), so local playback's audible
// position is held back exactly as before.
BOBO_INLINE uint32_t outputDelayFrames(uint32_t rate) { return 960 + rate / 10; }
BOBO_INLINE void close(In& in, Out& out) { sifli_detail::close(in, out); }
BOBO_INLINE bool read(In in, void* dst, size_t bytes, size_t* got, uint32_t timeoutMs) {
  return sifli_detail::read(in, dst, bytes, got, timeoutMs);
}
BOBO_INLINE bool write(Out out, const void* src, size_t bytes, size_t* written, uint32_t timeoutMs) {
  return sifli_detail::write(out, src, bytes, written, timeoutMs);
}

// ---- PCM queues ---------------------------------------------------------------------------------------------------
struct PipeControl {
  struct rt_event ev;  // kData / kRoom flags
  uint8_t* storage;
  uint32_t size;       // storage bytes (holds size - 1)
  uint32_t trigger;
  volatile uint32_t head;  // producer
  volatile uint32_t tail;  // consumer
};

namespace sifli_detail {
inline constexpr rt_uint32_t kPipeData = 1u << 0;
inline constexpr rt_uint32_t kPipeRoom = 1u << 1;
BOBO_INLINE uint32_t pipeUsed(const PipeControl* p) {
  const uint32_t h = p->head, t = p->tail;
  return h >= t ? h - t : p->size - t + h;
}
}  // namespace sifli_detail

BOBO_INLINE Pipe pipe_create_static(size_t capacity, size_t trigger, uint8_t* storage, PipeControl* control) {
  if (!storage || !control || capacity < 2) return nullptr;
  control->storage = storage;
  control->size = static_cast<uint32_t>(capacity);
  control->trigger = trigger ? static_cast<uint32_t>(trigger) : 1;
  control->head = 0;
  control->tail = 0;
  if (rt_event_init(&control->ev, "bpipe", RT_IPC_FLAG_PRIO) != RT_EOK) return nullptr;
  return control;
}
BOBO_INLINE void pipe_static_buffers(Pipe pipe, uint8_t** storage, PipeControl** control) {
  *storage = pipe->storage;
  *control = pipe;
}
BOBO_INLINE void pipe_delete(Pipe pipe) { rt_event_detach(&pipe->ev); }

BOBO_INLINE size_t pipe_send(Pipe pipe, const void* src, size_t bytes, os::Ticks wait) {
  using namespace sifli_detail;
  const rt_tick_t deadline = rt_tick_get() + static_cast<rt_tick_t>(wait > 0 ? wait : 0);
  for (;;) {
    const uint32_t room = pipe->size - 1 - pipeUsed(pipe);
    if (room >= bytes || wait == 0) break;
    const rt_int32_t left =
        wait == RT_WAITING_FOREVER ? RT_WAITING_FOREVER : static_cast<rt_int32_t>(deadline - rt_tick_get());
    rt_uint32_t e = 0;
    if (left == 0 || (left < 0 && wait != RT_WAITING_FOREVER) ||
        rt_event_recv(&pipe->ev, kPipeRoom, RT_EVENT_FLAG_OR | RT_EVENT_FLAG_CLEAR, left, &e) != RT_EOK)
      break;
  }
  const uint32_t room = pipe->size - 1 - pipeUsed(pipe);
  const uint32_t n = static_cast<uint32_t>(bytes < room ? bytes : room);
  uint32_t h = pipe->head;
  const auto* s = static_cast<const uint8_t*>(src);
  const uint32_t first = n < pipe->size - h ? n : pipe->size - h;
  memcpy(pipe->storage + h, s, first);
  memcpy(pipe->storage, s + first, n - first);
  h += n;
  if (h >= pipe->size) h -= pipe->size;
  __asm__ volatile("" ::: "memory");
  pipe->head = h;
  if (n) rt_event_send(&pipe->ev, kPipeData);
  return n;
}

BOBO_INLINE size_t pipe_receive(Pipe pipe, void* dst, size_t bytes, os::Ticks wait) {
  using namespace sifli_detail;
  if (wait && pipeUsed(pipe) == 0) {
    const rt_tick_t deadline = rt_tick_get() + static_cast<rt_tick_t>(wait > 0 ? wait : 0);
    while (pipeUsed(pipe) < pipe->trigger) {
      const rt_int32_t left =
          wait == RT_WAITING_FOREVER ? RT_WAITING_FOREVER : static_cast<rt_int32_t>(deadline - rt_tick_get());
      rt_uint32_t e = 0;
      if (left == 0 || (left < 0 && wait != RT_WAITING_FOREVER) ||
          rt_event_recv(&pipe->ev, kPipeData, RT_EVENT_FLAG_OR | RT_EVENT_FLAG_CLEAR, left, &e) != RT_EOK)
        break;
    }
  }
  const uint32_t used = pipeUsed(pipe);
  const uint32_t n = static_cast<uint32_t>(bytes < used ? bytes : used);
  uint32_t t = pipe->tail;
  auto* d = static_cast<uint8_t*>(dst);
  const uint32_t first = n < pipe->size - t ? n : pipe->size - t;
  memcpy(d, pipe->storage + t, first);
  memcpy(d + first, pipe->storage, n - first);
  t += n;
  if (t >= pipe->size) t -= pipe->size;
  __asm__ volatile("" ::: "memory");
  pipe->tail = t;
  if (n) rt_event_send(&pipe->ev, kPipeRoom);
  return n;
}

BOBO_INLINE bool pipe_empty(Pipe pipe) { return sifli_detail::pipeUsed(pipe) == 0; }

}  // namespace bobo::audio
