// bobo-sifli SF-AUDIO: the SiFli audio path under BoBo - a thin layer over the SDK audio server
// (middleware/audio/audio_manager/audio_server.c, AUDIO_USING_MANAGER + SOFTWARE_TX_MIX_ENABLE, the options of
// SiFli-EPD-Platform 74d2daf's HCPU project), shaped like the bobo::audio HAL (Out / In / volume).
// The bobo::audio interface backend (<bobo/audio.h>, bobo_backend/audio.h) sits on top of this;
// consoles: app/audio_cmds_sifli.cpp (bobo_audio).
//
// Hardware (board sf32lb57-epd-gyd7n6, platform boards/ dir, read-only):
//   speaker  AUDCODEC DAC -> NS4150B class-D amplifier, CTRL = PA54 (bsp_audio.c). The SDK switches it per TX
//            client: open = DAC muted, started, 10 ms, PA on + 120 ms (NS4150B start-up), unmute; close = PA off
//            + 80 ms (NS4150B shutdown minimum), mute, stop. So the amplifier is powered only while an Output is open.
//   mic      PDM1 (CLK PA55, DATA PA56), stereo: MIC1 left (channel 0), MIC2 right; both supplied by the ETA5055 on
//            PA57 (bsp_microphone.c). The SDK's PDM driver does not switch that supply: Capture does (as the
//            platform's speech service does, src/services/speech/speech_audio.c).
// Power: every open Output / Capture holds one bobo::power::Constraint("audio", T0_Active) - rt_pm IDLE (no
// LIGHT/DEEP: the DMA needs its clocks; the SDK also requests IDLE per client) and the HCPU at full speed through
// a lock (T2 drops to 48 MHz only without a T0 holder, power_backend.cpp).
// Memory: the SDK allocates each client's cache with rt_malloc (SRAM heap): with software mixing a TX client's
// ring is cacheBytes * 96000 / rate + 2048 B (audio_client_init) - Output::open sizes cacheBytes from cacheMs, so
// the ring is ~cacheMs of 48 kHz stereo whatever the rate. Capture's ring is in PSRAM.
#pragma once

#include <cstddef>
#include <cstdint>

namespace bobo::audio::sifli {

// ---- hardware volume ----------------------------------------------------------------------------------------
// The audio server's public level 0..15 = the codec gain (DAC music table, drv_audprc.c g_music_vol_level, dB:
// 0 -55, 1 -34, 2 -32 ... 9 -17, 10 -14, 11 -11, 12 -10, 13 -8, 14 -6, 15 -4). The SDK boots at 10; BoBo runs it at
// 15 (set on the first speaker open; interface contract: the volume is the software curve in speakerSample).
constexpr uint8_t kMaxLevel = 15;
uint8_t level();
bool setLevel(uint8_t level);

// ---- speaker ----------------------------------------------------------------------------------------------------
class Output {
 public:
  Output() = default;
  ~Output() { close(false); }
  Output(const Output&) = delete;
  Output& operator=(const Output&) = delete;

  // An audio server TX client (AUDIO_TYPE_LOCAL_MUSIC) for mono 16-bit PCM at `rate` (8000..48000) with about
  // cacheMs of client cache. Returns once the speaker path runs (DAC + amplifier on, ~130 ms).
  bool open(uint32_t rate, uint32_t cacheMs = 100);
  // Queues up to `samples` (copied: the SDK writes into its input); waits up to timeoutMs for room.
  // Returns the samples taken (fewer on a timeout, 0 while suspended by a higher-priority client).
  size_t write(const int16_t* pcm, size_t samples, uint32_t timeoutMs);
  // Audio still queued in the client cache and the mixer (AUDIO_IOCTL_FLUSH_TIME_MS).
  uint32_t queuedMs() const;
  // drain: queue tailMs of silence, wait until the queue is played (bounded), then close - the amplifier goes off
  // only after the last sample left the DAC. Without drain the queue is dropped.
  void close(bool drain, uint32_t tailMs = 100);
  bool isOpen() const { return client_ != nullptr; }
  bool suspended() const;
  uint32_t rate() const { return rate_; }

  struct State;  // audio_backend.cpp (shared with the audio server callback)

 private:
  void* client_ = nullptr;
  State* st_ = nullptr;
  uint32_t rate_ = 0;
};

// ---- microphone -------------------------------------------------------------------------------------------------
class Capture {
 public:
  Capture() = default;
  ~Capture() { close(); }
  Capture(const Capture&) = delete;
  Capture& operator=(const Capture&) = delete;

  // Mic supply on, an audio server RX client (AUDIO_TYPE_LOCAL_RECORD on the speaker device = PDM1, left only = MIC1;
  // stereo asserts in the SDK, see audio_backend.cpp) at `rate`, PDM gain gainHalfDb (0.5 dB units, -30..90; board
  // default 24 = 12 dB);
  // the first warmupMs are dropped (the platform's speech service drops 200 ms). bufferMs of PSRAM ring.
  bool open(uint32_t rate = 16000, int gainHalfDb = 24, uint32_t warmupMs = 200, uint32_t bufferMs = 2000);
  // Waits up to timeoutMs for at least one sample; returns the samples copied.
  size_t read(int16_t* dst, size_t samples, uint32_t timeoutMs);
  void close();
  bool isOpen() const { return client_ != nullptr; }
  uint32_t rate() const { return rate_; }
  // Since open(): samples dropped because the ring was full, frames received (10 ms each, warm-up included),
  // and when the first frame / the first kept frame came (microseconds after open() started; 0 = not yet).
  uint32_t overruns() const;
  uint32_t frames() const;
  // Samples kept (queued after the warm-up) since open(): the mic's own clock, for timelines.
  uint32_t received() const;
  // Backend use (Output::open/close): the audio server client only, closed around a speaker open/close and opened
  // again (supply, ring and counters stay; ~60 ms are dropped after the reopen). See audio_backend.cpp.
  void pauseClient();
  void resumeClient();
  uint32_t firstFrameUs() const;
  uint32_t firstKeptUs() const;

  struct State;  // audio_backend.cpp (shared with the audio server callback)

 private:
  void* client_ = nullptr;
  State* st_ = nullptr;
  uint32_t rate_ = 0;
  bool powered_ = false;
};

// ---- diagnostics --------------------------------------------------------------------------------------------
struct Stats {
  uint32_t txOpens, rxOpens;
  uint32_t lastTxOpenUs;   // Output::open: audio_open (DAC start + amplifier start-up)
  uint32_t lastTxCloseUs;  // Output::close: drain + audio_close (amplifier shutdown)
  uint32_t lastRxOpenUs;   // Capture::open: supply + audio_open2 + gain
  uint32_t txFull;         // write() found the cache full (it then waits)
  uint32_t powerHolders;   // open clients holding the T0 Constraint
};
Stats stats();
// One line per field to the console (BOBO_AUDIO ...).
void report();

}  // namespace bobo::audio::sifli
