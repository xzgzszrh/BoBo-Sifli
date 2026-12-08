// bobo-sifli SF-AUDIO: hal/sifli/audio_sifli.h over the SDK audio server. See the header for the hardware, power
// and memory rules; the SDK calls are the ones the platform makes (src/platform/epd_pcm_output.c for the speaker,
// src/services/speech/speech_audio.c for the microphone, SiFli-EPD-Platform 74d2daf).
#include "audio_sifli.h"

#include <bobo/mem.h>
#include <bobo/os.h>
#include <bobo/power.h>
#include <rtdevice.h>
#include <rthw.h>
#include <rtthread.h>

#include <algorithm>
#include <cstring>
#include <new>
#include <optional>

#include <bobo/audio.h>
#include <bobo/log.h>

#include "audio_server.h"

extern "C" {
// Board (SiFli-EPD-Platform boards/sf32lb57-epd-gyd7n6/bsp_microphone.c): the ETA5055 supply of both mics (PA57)
// and the PDM1 gain in 0.5 dB units.
void BSP_Microphone_PowerOn(void);
void BSP_Microphone_PowerOff(void);
int BSP_Microphone_SetGain(int gain_half_db);
// Board pin helper (bsp_audio.c drives the NS4150B CTRL, PA54, with it).
void BSP_GPIO_Set(int pin, int val, int is_porta);
}

namespace bobo::audio::sifli {
namespace {

constexpr uint32_t kRoom = 1u << 0;   // TX: the cache has room again (half empty / empty)
constexpr uint32_t kData = 1u << 1;   // RX: a frame was queued
constexpr uint32_t kSpeakerPipelineMs = 20;  // DAC FIFO + DMA after the mixer (platform EPD_PCM_SPEAKER_PIPELINE_MS)

// The T0 Constraint shared by every open client: a refcount under one mutex (initialised at boot, below).
std::optional<bobo::power::Constraint> g_hold;
struct rt_mutex g_holdLock;
uint32_t g_holders = 0;
// The codec level BoBo runs at: full scale (contract: the software curve in speakerSample is the volume). The audio
// server starts at PRIVATE_DEFAULT_VOLUME 10; it is set on the first speaker open (the server is up by then), or
// earlier by setLevel (bobo_audio level).
uint8_t g_level = kMaxLevel;
bool g_levelApplied = false;
Stats g_stats{};
// NS4150B CTRL (PA54) as last switched: the SDK turns it on in a speaker client's open and off in its close
// (bsp_audio.c audio_hardware_pa_start/stop), amplifier() in between.
constexpr int kPaPin = 54;
constexpr uint32_t kPaStartMs = 120;   // NS4150B start-up (bsp_audio.c)
constexpr uint32_t kPaMinOffMs = 80;   // NS4150B minimum shutdown time (bsp_audio.c)
volatile bool g_paOn = false;
uint64_t g_paOffUs = 0;
// The open mic client, if any: a speaker client opening while a PDM client runs re-clocks the audio PLL and the next
// PDM indication has another size, which audio_server's mic_rx_ind asserts on (v703 on the board, 11-22 19:39:
// "pll config state:1" then the assert). Output::open closes that mic client first and reopens it after.
Capture* g_openCapture = nullptr;

int audioSifliInit() {
  rt_mutex_init(&g_holdLock, "bobo_aud", RT_IPC_FLAG_PRIO);
  return 0;
}
INIT_COMPONENT_EXPORT(audioSifliInit);

void holdPower() {
  rt_mutex_take(&g_holdLock, RT_WAITING_FOREVER);
  if (g_holders++ == 0) g_hold.emplace("audio", bobo::power::Tier::T0_Active);
  g_stats.powerHolders = g_holders;
  rt_mutex_release(&g_holdLock);
}

void dropPower() {
  rt_mutex_take(&g_holdLock, RT_WAITING_FOREVER);
  if (g_holders && --g_holders == 0) g_hold.reset();
  g_stats.powerHolders = g_holders;
  rt_mutex_release(&g_holdLock);
}

uint32_t elapsedUs(uint64_t since) { return static_cast<uint32_t>(bobo::os::now_us() - since); }

}  // namespace

uint8_t level() { return g_level; }

bool setLevel(uint8_t value) {
  value = std::min<uint8_t>(value, kMaxLevel);
  if (audio_server_set_public_volume(value) != 0) return false;
  g_level = value;
  g_levelApplied = true;
  return true;
}

// ---- Output -------------------------------------------------------------------------------------------------------
struct Output::State {
  rt_event_t ev = nullptr;
  volatile bool suspended = false;
  volatile bool lost = false;
  int16_t scratch[480];  // 10 ms at 48 kHz: audio_write may modify its input (fade, mono->stereo in place)
};

namespace {
int txCallback(audio_server_callback_cmt_t cmd, void* user, uint32_t) {
  auto* st = static_cast<Output::State*>(user);
  if (!st) return 0;
  switch (cmd) {
    case as_callback_cmd_cache_half_empty:
    case as_callback_cmd_cache_empty:
      rt_event_send(st->ev, kRoom);
      break;
    case as_callback_cmd_suspended:
      st->suspended = true;
      break;
    case as_callback_cmd_resumed:
      st->suspended = false;
      rt_event_send(st->ev, kRoom);
      break;
    case as_callback_cmd_closed:
      st->lost = true;
      rt_event_send(st->ev, kRoom);
      break;
    default:
      break;
  }
  return 0;
}
}  // namespace

bool Output::open(uint32_t rate, uint32_t cacheMs) {
  if (client_) return rate == rate_;
  if (rate < 8000 || rate > 48000) return false;
  void* mem = rt_malloc(sizeof(State));  // SRAM: the callback runs in the audio server thread
  if (!mem) return false;
  st_ = new (mem) State;
  st_->ev = rt_event_create("aud_tx", RT_IPC_FLAG_PRIO);
  if (!st_->ev) {
    st_->~State();
    rt_free(st_);
    st_ = nullptr;
    return false;
  }
  holdPower();
  if (!g_levelApplied) setLevel(g_level);
  audio_parameter_t p = {};
  p.write_samplerate = rate;
  p.write_channnel_num = 1;
  p.write_bits_per_sample = 16;
  p.write_cache_size = std::max<uint32_t>(rate * 2 * cacheMs / 1000, 1024);
  const uint64_t t0 = bobo::os::now_us();
  Capture* const mic = g_openCapture;
  if (mic) mic->pauseClient();
  client_ = audio_open(AUDIO_TYPE_LOCAL_MUSIC, AUDIO_TX, &p, txCallback, st_);
  if (mic) mic->resumeClient();
  g_stats.lastTxOpenUs = elapsedUs(t0);
  if (!client_) {
    dropPower();
    rt_event_delete(st_->ev);
    st_->~State();
    rt_free(st_);
    st_ = nullptr;
    return false;
  }
  rate_ = rate;
  g_paOn = true;  // audio_device_speaker_open -> audio_hardware_pa_start
  ++g_stats.txOpens;
  return true;
}

size_t Output::write(const int16_t* pcm, size_t samples, uint32_t timeoutMs) {
  if (!client_ || !pcm) return 0;
  auto* c = static_cast<audio_client_t>(client_);
  const size_t chunk = std::min<size_t>(rate_ / 100, sizeof(st_->scratch) / sizeof(st_->scratch[0]));
  const rt_tick_t deadline = rt_tick_get() + rt_tick_from_millisecond(timeoutMs);
  size_t done = 0;
  while (done < samples) {
    const size_t n = std::min(samples - done, chunk);
    memcpy(st_->scratch, pcm + done, n * sizeof(int16_t));
    const int r = audio_write(c, reinterpret_cast<uint8_t*>(st_->scratch), static_cast<uint32_t>(n * sizeof(int16_t)));
    if (r > 0) {
      done += n;
      continue;
    }
    // 0 = the cache is full; -1 = suspended by a higher-priority client: both wait for room / the resume (the
    // callback sets kRoom for either). -2 (invalid) and a closed client end the write.
    if (r < -1 || st_->lost) break;
    ++g_stats.txFull;
    const rt_tick_t now = rt_tick_get();
    const auto left = static_cast<int32_t>(deadline - now);
    if (left <= 0) break;
    rt_uint32_t e = 0;
    // Bounded wait: a room event that came between audio_write and here is still set (OR | CLEAR).
    rt_event_recv(st_->ev, kRoom, RT_EVENT_FLAG_OR | RT_EVENT_FLAG_CLEAR,
                  std::min<int32_t>(left, rt_tick_from_millisecond(10)), &e);
  }
  return done;
}

uint32_t Output::queuedMs() const {
  if (!client_) return 0;
  uint32_t ms = 0;
  if (audio_ioctl(static_cast<audio_client_t>(client_), AUDIO_IOCTL_FLUSH_TIME_MS, &ms) != 0) return 0;
  return ms;
}

bool Output::suspended() const { return st_ && st_->suspended; }

void Output::close(bool drain, uint32_t tailMs) {
  if (!client_) return;
  const uint64_t t0 = bobo::os::now_us();
  if (drain && st_ && !st_->lost) {
    // The tail: silence after the last sample, so the amplifier goes off on silence (platform EPD_PCM_TAIL_SILENCE_MS).
    static const int16_t kSilence[480] = {};
    for (uint32_t left = rate_ * tailMs / 1000; left;) {
      const size_t n = std::min<size_t>(left, rate_ / 100);
      if (!write(kSilence, n, 200)) break;
      left -= n;
    }
    const uint32_t bound = queuedMs() + 300;
    const uint64_t until = bobo::os::now_us() + uint64_t(bound) * 1000;
    while (queuedMs() && bobo::os::now_us() < until) rt_thread_mdelay(5);
    rt_thread_mdelay(kSpeakerPipelineMs);
  }
  auto* c = static_cast<audio_client_t>(client_);
  Capture* const mic = g_openCapture;  // the speaker's close re-clocks too (see g_openCapture)
  if (mic) mic->pauseClient();
  while (audio_close(c) != 0) rt_thread_mdelay(5);  // as the platform: a busy server answers again shortly
  if (mic) mic->resumeClient();
  client_ = nullptr;
  if (g_paOn) g_paOffUs = bobo::os::now_us();
  g_paOn = false;  // audio_device_speaker_close -> audio_hardware_pa_stop (+80 ms)
  g_stats.lastTxCloseUs = elapsedUs(t0);
  dropPower();
  if (st_) {
    rt_event_delete(st_->ev);
    st_->~State();
    rt_free(st_);
    st_ = nullptr;
  }
  rate_ = 0;
}

// ---- Capture ------------------------------------------------------------------------------------------------------
struct Capture::State {
  rt_event_t ev = nullptr;
  int16_t* ring = nullptr;  // PSRAM
  uint32_t cap = 0;         // samples
  volatile uint32_t head = 0, tail = 0;  // producer: the audio server thread; consumer: read()
  volatile uint32_t overruns = 0, frames = 0, kept = 0;
  volatile uint32_t firstFrameUs = 0, firstKeptUs = 0;
  uint32_t warmup = 0;  // samples still to drop
  uint64_t t0 = 0;
  volatile bool suspended = false;
  audio_parameter_t params{};  // for resumeClient()
  int gain = 0;
};

namespace {
int rxCallback(audio_server_callback_cmt_t cmd, void* user, uint32_t reserved) {
  auto* st = static_cast<Capture::State*>(user);
  if (!st) return 0;
  if (cmd == as_callback_cmd_suspended) st->suspended = true;
  if (cmd == as_callback_cmd_resumed) st->suspended = false;
  if (cmd != as_callback_cmd_data_coming) return 0;
  const auto* d = reinterpret_cast<const audio_server_coming_data_t*>(static_cast<uintptr_t>(reserved));
  // reserved 0 = the PDM1 interface's data (MIC1 left, MIC2 right, interleaved); 1 = a second interface (none here).
  if (!d || !d->data || d->reserved) return 0;
  st->frames = st->frames + 1;
  const uint32_t now = static_cast<uint32_t>(bobo::os::now_us() - st->t0);
  if (!st->firstFrameUs) st->firstFrameUs = now ? now : 1;
  const auto* in = reinterpret_cast<const int16_t*>(d->data);
  const uint32_t n = d->data_len / sizeof(int16_t);  // mono frames (read_channnel_num = 1)
  uint32_t i = 0;
  if (st->warmup) {
    const uint32_t drop = std::min(st->warmup, n);
    st->warmup -= drop;
    i = drop;
  }
  if (i < n && !st->firstKeptUs) st->firstKeptUs = now ? now : 1;
  if (i < n) st->kept = st->kept + (n - i);  // the timeline counts dropped (overrun) samples too
  uint32_t head = st->head;
  for (; i < n; ++i) {
    const uint32_t next = head + 1 == st->cap ? 0 : head + 1;
    if (next == st->tail) {
      st->overruns = st->overruns + (n - i);
      break;
    }
    st->ring[head] = in[i];  // MIC1 (bsp_speech_profile.h EPD_SPEECH_INPUT_CHANNEL 0 = PDM left)
    head = next;
  }
  st->head = head;
  rt_event_send(st->ev, kData);
  return 0;
}
}  // namespace

bool Capture::open(uint32_t rate, int gainHalfDb, uint32_t warmupMs, uint32_t bufferMs) {
  if (client_) return rate == rate_;
  if (rate < 8000 || rate > 48000) return false;
  const uint64_t t0 = bobo::os::now_us();
  void* mem = rt_malloc(sizeof(State));
  if (!mem) return false;
  st_ = new (mem) State;
  st_->t0 = t0;
  st_->cap = std::max<uint32_t>(rate * bufferMs / 1000, rate / 10) + 1;
  st_->ring = static_cast<int16_t*>(bobo::mem::alloc(st_->cap * sizeof(int16_t), bobo::mem::Psram));
  st_->ev = rt_event_create("aud_rx", RT_IPC_FLAG_PRIO);
  st_->warmup = rate * warmupMs / 1000;
  if (!st_->ring || !st_->ev) {
    close();
    return false;
  }
  holdPower();
  BSP_Microphone_PowerOn();  // + 10 ms (bsp_microphone.c)
  powered_ = true;
  audio_parameter_t p = {};
  p.read_samplerate = rate;
  p.read_bits_per_sample = 16;
  // Mono = PDM_CHANNEL_LEFT_ONLY = MIC1. Not stereo: drv_pdm_audio.c sizes its DMA buffer once, at device init, for
  // the default left-only channel (RxXferSize = 2 x CFG_AUDIO_RECORD_PIPE_SIZE = 640 B), so after a stereo configure
  // it still indicates 320 B per half-transfer and audio_server's mic_rx_ind asserts rx_channels x 320 == size
  // (v701, 11-22 19:13: "Assertion failed at function:mic_rx_ind, line number:3034", board restarted).
  p.read_channnel_num = 1;
  p.read_which_mic = AUDIO_MIC0_ONLY;
  p.read_cache_size = 4096;
  p.is_need_3a = 0;
  rate_ = rate;
  st_->params = p;
  st_->gain = gainHalfDb;
  client_ = audio_open2(AUDIO_TYPE_LOCAL_RECORD, AUDIO_RX, &p, rxCallback, st_, AUDIO_DEVICE_SPEAKER);
  if (!client_ || BSP_Microphone_SetGain(gainHalfDb) != 0) {
    close();
    return false;
  }
  g_openCapture = this;
  g_stats.lastRxOpenUs = elapsedUs(t0);
  ++g_stats.rxOpens;
  return true;
}

void Capture::pauseClient() {
  if (!client_) return;
  while (audio_close(static_cast<audio_client_t>(client_)) != 0) rt_thread_mdelay(5);
  client_ = nullptr;
}

void Capture::resumeClient() {
  if (client_ || !st_) return;
  st_->warmup = rate_ * 60 / 1000;  // the SDK's own PDM noise drop is 6 x 10 ms
  client_ = audio_open2(AUDIO_TYPE_LOCAL_RECORD, AUDIO_RX, &st_->params, rxCallback, st_, AUDIO_DEVICE_SPEAKER);
  if (client_) BSP_Microphone_SetGain(st_->gain);
}

size_t Capture::read(int16_t* dst, size_t samples, uint32_t timeoutMs) {
  if (!st_ || !dst || !samples) return 0;
  const rt_tick_t deadline = rt_tick_get() + rt_tick_from_millisecond(timeoutMs);
  for (;;) {
    uint32_t tail = st_->tail;
    const uint32_t head = st_->head;
    size_t got = 0;
    while (tail != head && got < samples) {
      dst[got++] = st_->ring[tail];
      tail = tail + 1 == st_->cap ? 0 : tail + 1;
    }
    st_->tail = tail;
    if (got || !client_) return got;
    const auto left = static_cast<int32_t>(deadline - rt_tick_get());
    if (left <= 0) return 0;
    rt_uint32_t e = 0;
    rt_event_recv(st_->ev, kData, RT_EVENT_FLAG_OR | RT_EVENT_FLAG_CLEAR, left, &e);
  }
}

void Capture::close() {
  if (g_openCapture == this) g_openCapture = nullptr;
  if (client_) {
    auto* c = static_cast<audio_client_t>(client_);
    while (audio_close(c) != 0) rt_thread_mdelay(5);
    client_ = nullptr;
  }
  if (powered_) {
    BSP_Microphone_PowerOff();  // after the client closed (bsp_microphone.h)
    powered_ = false;
    dropPower();
  }
  if (st_) {
    if (st_->ev) rt_event_delete(st_->ev);
    bobo::mem::free(st_->ring);
    st_->~State();
    rt_free(st_);
    st_ = nullptr;
  }
  rate_ = 0;
}

uint32_t Capture::overruns() const { return st_ ? st_->overruns : 0; }
uint32_t Capture::frames() const { return st_ ? st_->frames : 0; }
uint32_t Capture::received() const { return st_ ? st_->kept : 0; }
uint32_t Capture::firstFrameUs() const { return st_ ? st_->firstFrameUs : 0; }
uint32_t Capture::firstKeptUs() const { return st_ ? st_->firstKeptUs : 0; }

// ---- diagnostics --------------------------------------------------------------------------------------------------
Stats stats() { return g_stats; }

void report() {
  const Stats s = g_stats;
  rt_kprintf("BOBO_AUDIO pins pa54_amp=%d pa57_mic_supply=%d (pin levels now)\n", static_cast<int>(rt_pin_read(54)),
             static_cast<int>(rt_pin_read(57)));
  rt_kprintf("BOBO_AUDIO level=%u/%u tx_opens=%lu rx_opens=%lu tx_open_us=%lu tx_close_us=%lu rx_open_us=%lu "
             "tx_full=%lu power_holders=%lu device=%u playing=%u\n",
             g_level, kMaxLevel, static_cast<unsigned long>(s.txOpens), static_cast<unsigned long>(s.rxOpens),
             static_cast<unsigned long>(s.lastTxOpenUs), static_cast<unsigned long>(s.lastTxCloseUs),
             static_cast<unsigned long>(s.lastRxOpenUs), static_cast<unsigned long>(s.txFull),
             static_cast<unsigned long>(s.powerHolders), get_server_current_device(),
             get_server_current_play_status());
}

}  // namespace bobo::audio::sifli

// ---- <bobo/audio.h> (port/audio-usb 626cb32b): the link of voice::VoiceAudio -----------------------------------------
namespace bobo::audio::sifli_detail {
namespace {
// Speaker client cache: ~60 ms, as the ESP32 boards' I2S DMA per direction (VoiceAudio keeps its own PSRAM queue in
// front of it). Mic: the platform speech service's warm-up (200 ms) and a 1 s ring.
constexpr uint32_t kLinkCacheMs = 60;
constexpr uint32_t kMicWarmupMs = 200;
constexpr uint32_t kMicRingMs = 1000;
constexpr int kMicGainHalfDb = 24;  // bsp_microphone.h BSP_MICROPHONE_DEFAULT_GAIN_HALF_DB

template <class T>
T* make() {
  void* mem = rt_malloc(sizeof(T));
  return mem ? new (mem) T : nullptr;
}
template <class T>
void destroy(T* p) {
  p->~T();
  rt_free(p);
}
}  // namespace

bool amplifier(bool on) {
  using namespace bobo::audio::sifli;
  if (on == g_paOn) return true;
  if (on) {
    const uint64_t since = bobo::os::now_us() - g_paOffUs;
    if (g_paOffUs && since < kPaMinOffMs * 1000) rt_thread_mdelay(static_cast<rt_int32_t>(kPaMinOffMs - since / 1000));
    BSP_GPIO_Set(kPaPin, 1, 1);
    g_paOn = true;
    rt_thread_mdelay(kPaStartMs);
  } else {
    BSP_GPIO_Set(kPaPin, 0, 1);
    g_paOn = false;
    g_paOffUs = bobo::os::now_us();
  }
  return true;
}

bool open(In& in, Out& out, uint32_t rate, Route route) {
  if (route == Route::Headset) {
    BOBO_LOGE("VOICE", "no wired headset on this board");
    return false;
  }
  if (route == Route::Bluetooth) {
    BOBO_LOGE("VOICE", "Bluetooth audio: the SiFli Bluetooth host is not linked");
    return false;
  }
  out.handle = make<sifli::Output>();
  if (!out.handle || !out.handle->open(rate, kLinkCacheMs)) {
    BOBO_LOGE("VOICE", "speaker client failed (%lu Hz)", static_cast<unsigned long>(rate));
    return false;  // what was made stays in out: the caller's close() releases it
  }
  in.handle = make<sifli::Capture>();
  if (!in.handle || !in.handle->open(rate, kMicGainHalfDb, kMicWarmupMs, kMicRingMs)) {
    BOBO_LOGE("VOICE", "mic client failed (%lu Hz)", static_cast<unsigned long>(rate));
    return false;
  }
  return true;
}

void close(In& in, Out& out) {
  if (out.handle) {
    out.handle->close(false);
    destroy(out.handle);
    out.handle = nullptr;
  }
  if (in.handle) {
    in.handle->close();
    destroy(in.handle);
    in.handle = nullptr;
  }
}

bool read(In in, void* dst, size_t bytes, size_t* got, uint32_t timeoutMs) {
  *got = 0;
  if (!in.handle || !in.handle->isOpen()) return false;
  *got = in.handle->read(static_cast<int16_t*>(dst), bytes / sizeof(int16_t), timeoutMs) * sizeof(int16_t);
  return true;
}

bool write(Out out, const void* src, size_t bytes, size_t* written, uint32_t timeoutMs) {
  *written = 0;
  if (!out.handle || !out.handle->isOpen()) return false;
  *written = out.handle->write(static_cast<const int16_t*>(src), bytes / sizeof(int16_t), timeoutMs) * sizeof(int16_t);
  return out.handle->isOpen();
}

}  // namespace bobo::audio::sifli_detail
