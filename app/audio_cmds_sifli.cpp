// bobo-sifli SF-AUDIO: console checks of the audio path on the board (hal/sifli/audio_sifli.h over the SDK audio
// server). Long jobs run on one worker thread (32 KiB stack in PSRAM: minimp3's frame decode keeps ~16 KB of scratch
// on the stack), priority 9 - above BoBo's UI loop (main, 10), as an audio feeder must be; the console returns at once
// and the job prints one BOBO_AUDIO_* result line. Volumes: `vol` is BoBo's 0..100 with its squared software curve
// (VoiceAudio speakerSample: s * vol^2 / 10000); the hardware level is `bobo_audio level` (0..15; BoBo runs at 15).
//   bobo_audio stat                       audio server state, clients, heap levels
//   bobo_audio level [0..15]              hardware (codec) level
//   bobo_audio tone <hz> <ms> [vol]       a sine through an Output (16 kHz)
//   bobo_audio play <path> [vol] [s]      WAV / MP3 from the card through BoBo's LocalDecoder (src/audio, unchanged),
//                                         at the file's rate (the SDK mixer resamples); optional stop after s seconds
//   bobo_audio stop                       stop a play / rec job (fade + tail silence, then the amplifier goes off)
//   bobo_audio rec <path> <s> [gain]      16 kHz mono WAV from MIC1 to the card; levels per second, noise floor
//   bobo_audio probe [vol] [hz] [path]    mic records while the speaker opens, plays a 300 ms tone, closes: start
//                                         transient (amplifier on), acoustic onset (command -> sound), stop transient
//                                         (amplifier off) against the room's baseline; optional WAV of the mic
//   bobo_audio cpu [ms]                   CPU load over a window (scheduler hook + DWT cycle counter): busy % and
//                                         the busiest threads
// Through BoBo's own services (feature/port code compiled unchanged: src/audio/LocalPlayback*.cpp, LocalMediaCatalog,
// src/ai/VoiceAudio.cpp on the bobo::audio SiFli backend):
//   bobo_audio cp <src> <dst>             copy a card file (test media from /bobo-m3-test into /Music/...)
//   bobo_audio lp <path> [vol]            S4 LocalPlayback: grantLocal + play (a /Music/ path) -> LocalPlaybackOutput ->
//                                         VoiceAudio (SystemPlayback) -> bobo::audio; vol = the speaker volume for this
//                                         session (SETTINGS.speakerVolume is restored right after the start)
//   bobo_audio lpstate | lpstop | lppause | lpresume
//   bobo_audio vrec <path> <s>            VoiceAudio's capture path (begin(Playback), setCapture, readMic) -> WAV
#include <bobo/mem.h>
#include <bobo/os.h>
#include <bobo/storage.h>
#include <finsh.h>
#include <rthw.h>
#include <rtthread.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "CrossPointSettings.h"
#include "ai/VoiceAudio.h"

namespace voice {
// SF-INT (snapshot 8394f753): voice tasks start through the shared PsramTask (bobo::os::spawn_static, priorities by
// role, SF-AUDIO A3) since app/psram_task_sifli.cpp is gone, so this only reports what was asked; `bobo_audio prio`
// still moves the running voice_rx / voice_tx threads.
uint8_t g_sifliRtPrioOverride = 0;
}
#include "audio/LocalDecoder.h"
#include "audio/LocalPlayback.h"
#include "audio_sifli.h"
#include "board.h"

namespace {

namespace hw = bobo::audio::sifli;
using bobo::audio::playback::Format;
using bobo::audio::playback::LocalDecoder;
using bobo::audio::playback::Result;  // LocalDecoder.h: bobo::svc::Result

constexpr double kPi = 3.14159265358979323846;  // M_PI is not declared under -std=c++20 (strict ANSI)

// ---- CPU load: per-thread cycles over a window -----------------------------------------------------------------
namespace cpu {
struct Slot {
  rt_thread_t th;
  uint32_t cycles;
};
constexpr int kSlots = 40;
Slot* g_slots = nullptr;  // PSRAM, allocated on first use
volatile uint32_t g_last = 0;
volatile uint32_t g_lost = 0;  // switches from threads that did not fit the table

void account(rt_thread_t th, uint32_t d) {
  for (int i = 0; i < kSlots; ++i) {
    if (g_slots[i].th == th) {
      g_slots[i].cycles += d;
      return;
    }
    if (!g_slots[i].th) {
      g_slots[i].th = th;
      g_slots[i].cycles = d;
      return;
    }
  }
  g_lost = g_lost + d;
}

void hook(rt_thread_t from, rt_thread_t) {
  const uint32_t now = DWT->CYCCNT;
  account(from, now - g_last);
  g_last = now;
}

struct Load {
  uint32_t ms, hzStart, hzEnd;
  uint64_t busy, idle;
  uint32_t busyPermille;
};

// Blocks for `ms`. Cycles stop while the core sleeps in WFI, so busy time is the non-idle threads' cycles against
// wall time x HCLK (interrupts count for whichever thread they interrupted).
Load measure(uint32_t ms, bool print) {
  if (!g_slots) g_slots = static_cast<Slot*>(bobo::mem::alloc(sizeof(Slot) * kSlots, bobo::mem::Psram));
  Load r{};
  if (!g_slots) return r;
  memset(g_slots, 0, sizeof(Slot) * kSlots);
  g_lost = 0;
  DCB->DEMCR |= DCB_DEMCR_TRCENA_Msk;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
  r.hzStart = HAL_RCC_GetHCLKFreq(CORE_ID_HCPU);
  const uint64_t t0 = bobo::os::now_us();
  rt_base_t irq = rt_hw_interrupt_disable();
  g_last = DWT->CYCCNT;
  rt_scheduler_sethook(hook);
  rt_hw_interrupt_enable(irq);
  rt_thread_mdelay(ms);
  irq = rt_hw_interrupt_disable();
  rt_scheduler_sethook(RT_NULL);
  account(rt_thread_self(), DWT->CYCCNT - g_last);
  rt_hw_interrupt_enable(irq);
  const uint64_t wallUs = bobo::os::now_us() - t0;
  r.ms = static_cast<uint32_t>(wallUs / 1000);
  r.hzEnd = HAL_RCC_GetHCLKFreq(CORE_ID_HCPU);
  for (int i = 0; i < kSlots && g_slots[i].th; ++i) {
    if (!strncmp(g_slots[i].th->name, "tidle", 5) || !strncmp(g_slots[i].th->name, "bobo_spi", 8))
      r.idle += g_slots[i].cycles;
    else
      r.busy += g_slots[i].cycles;
  }
  r.busy += g_lost;
  const uint64_t avail = wallUs * (uint64_t(r.hzStart + r.hzEnd) / 2) / 1000000;
  r.busyPermille = avail ? static_cast<uint32_t>(r.busy * 1000 / avail) : 0;
  if (print) {
    rt_kprintf("BOBO_AUDIO_CPU ms=%lu busy=%lu.%lu%% hclk=%lu->%lu MHz threads:", static_cast<unsigned long>(r.ms),
               static_cast<unsigned long>(r.busyPermille / 10), static_cast<unsigned long>(r.busyPermille % 10),
               static_cast<unsigned long>(r.hzStart / 1000000), static_cast<unsigned long>(r.hzEnd / 1000000));
    // The busiest six non-idle threads, in permille of the window.
    for (int k = 0; k < 6; ++k) {
      int best = -1;
      for (int i = 0; i < kSlots && g_slots[i].th; ++i)
        if (g_slots[i].cycles && strncmp(g_slots[i].th->name, "tidle", 5) && strncmp(g_slots[i].th->name, "bobo_spi", 8) &&
            (best < 0 || g_slots[i].cycles > g_slots[best].cycles))
          best = i;
      if (best < 0) break;
      const uint32_t pm = avail ? static_cast<uint32_t>(uint64_t(g_slots[best].cycles) * 1000 / avail) : 0;
      char name[RT_NAME_MAX + 1] = {};
      memcpy(name, g_slots[best].th->name, RT_NAME_MAX);
      rt_kprintf(" %s=%lu.%lu%%", name, static_cast<unsigned long>(pm / 10), static_cast<unsigned long>(pm % 10));
      g_slots[best].cycles = 0;
    }
    rt_kprintf("\n");
  }
  return r;
}
}  // namespace cpu

// ---- small helpers --------------------------------------------------------------------------------------------------
struct FileReader final : bobo::audio::playback::Reader {
  bobo::storage::File f;
  uint64_t cursor = UINT64_MAX;
  bool readAt(uint64_t pos, void* dst, size_t n) override {
    if ((pos != cursor && !f.seek64(pos)) || f.read(dst, n) != int(n)) return false;
    cursor = pos + n;
    return true;
  }
};

int16_t gain(int16_t s, uint32_t vol) {  // BoBo's squared curve, vol 0..100
  return static_cast<int16_t>(int32_t(s) * int32_t(vol * vol) / 10000);
}

// dBFS x10 of a 16-bit level (0 -> -999).
int dbfs10(double v) { return v < 1 ? -999 : static_cast<int>(std::lround(200.0 * std::log10(v / 32768.0))); }

void printDb(const char* key, double v) {
  const int d = dbfs10(v);
  rt_kprintf(" %s=%s%d.%d", key, d < 0 ? "-" : "", std::abs(d) / 10, std::abs(d) % 10);
}

void wavHeader(uint8_t* h, uint32_t rate, uint32_t dataBytes) {
  auto le32 = [](uint8_t* p, uint32_t v) {
    p[0] = v;
    p[1] = v >> 8;
    p[2] = v >> 16;
    p[3] = v >> 24;
  };
  memcpy(h, "RIFF", 4);
  le32(h + 4, 36 + dataBytes);
  memcpy(h + 8, "WAVEfmt ", 8);
  le32(h + 16, 16);
  h[20] = 1, h[21] = 0, h[22] = 1, h[23] = 0;  // PCM, mono
  le32(h + 24, rate);
  le32(h + 28, rate * 2);
  h[32] = 2, h[33] = 0, h[34] = 16, h[35] = 0;
  memcpy(h + 36, "data", 4);
  le32(h + 40, dataBytes);
}

void heapLine(const char* tag) {
  const auto in = bobo::mem::stats(bobo::mem::Internal);
  const auto ps = bobo::mem::stats(bobo::mem::Psram);
  rt_kprintf("BOBO_AUDIO_MEM %s sram_free=%lu sram_min=%lu sram_largest=%lu psram_free=%lu\n", tag,
             static_cast<unsigned long>(in.free), static_cast<unsigned long>(in.minFree),
             static_cast<unsigned long>(in.largest), static_cast<unsigned long>(ps.free));
}

// ---- the worker -----------------------------------------------------------------------------------------------------
enum class Kind : uint8_t { None, Tone, Play, Rec, Probe, VRec, Lp };
struct Job {
  Kind kind = Kind::None;
  char path[96] = {};
  uint32_t a = 0, b = 0, c = 0;
  uint64_t cmdUs = 0;
};
Job g_job;
volatile bool g_busy = false;
volatile bool g_stop = false;
rt_sem_t g_go = nullptr;
rt_thread_t g_worker = nullptr;

void runTone(const Job& j) {
  const uint32_t rate = 16000, hz = j.a, ms = j.b, vol = j.c;
  hw::Output out;
  if (!out.open(rate)) {
    rt_kprintf("BOBO_AUDIO_TONE FAIL open\n");
    return;
  }
  const uint32_t openMs = static_cast<uint32_t>((bobo::os::now_us() - j.cmdUs) / 1000);
  int16_t buf[160];
  uint32_t left = rate * ms / 1000, n = 0;
  double ph = 0, step = 2 * kPi * hz / rate;
  while (left && !g_stop) {
    const uint32_t k = std::min<uint32_t>(left, 160);
    for (uint32_t i = 0; i < k; ++i, ph += step) buf[i] = gain(static_cast<int16_t>(32000 * std::sin(ph)), vol);
    if (out.write(buf, k, 500) != k) break;
    left -= k;
    n += k;
  }
  out.close(true);
  rt_kprintf("BOBO_AUDIO_TONE hz=%lu ms=%lu vol=%lu level=%u open_ms=%lu written=%lu total_ms=%lu\n",
             static_cast<unsigned long>(hz), static_cast<unsigned long>(ms), static_cast<unsigned long>(vol),
             hw::level(), static_cast<unsigned long>(openMs), static_cast<unsigned long>(n),
             static_cast<unsigned long>((bobo::os::now_us() - j.cmdUs) / 1000));
}

void runPlay(const Job& j) {
  heapLine("before");
  FileReader in;
  in.f = bobo::storage::open(j.path);
  if (!in.f) {
    rt_kprintf("BOBO_AUDIO_PLAY FAIL open %s\n", j.path);
    return;
  }
  void* mem = bobo::mem::alloc(sizeof(LocalDecoder), bobo::mem::Psram);
  if (!mem) {
    rt_kprintf("BOBO_AUDIO_PLAY FAIL oom\n");
    return;
  }
  auto* dec = new (mem) LocalDecoder;
  const uint64_t t0 = bobo::os::now_us();
  Result rc = dec->open(in, in.f.fileSize64(), bobo::audio::playback::formatOf(j.path), 0);
  const uint32_t decOpenUs = static_cast<uint32_t>(bobo::os::now_us() - t0);
  hw::Output out;
  uint32_t outOpenMs = 0, firstMs = 0, frames = 0, starved = 0, decCycles = 0, maxDecUs = 0, wallMs = 0;
  uint32_t minSram = UINT32_MAX;
  bool stopped = false;
  if (rc != Result::Ok) {
    rt_kprintf("BOBO_AUDIO_PLAY FAIL decoder %d\n", static_cast<int>(rc));
  } else if (!out.open(dec->rate(), 120)) {
    rt_kprintf("BOBO_AUDIO_PLAY FAIL output %lu Hz\n", static_cast<unsigned long>(dec->rate()));
  } else {
    outOpenMs = static_cast<uint32_t>((bobo::os::now_us() - t0) / 1000) - decOpenUs / 1000;
    const uint32_t rate = dec->rate();
    const uint32_t limit = j.b ? j.b * rate : UINT32_MAX;
    DCB->DEMCR |= DCB_DEMCR_TRCENA_Msk;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    int16_t buf[1152];  // one MPEG-1 frame (mono after LocalDecoder's downmix); the PSRAM stack, not RAM0
    const uint64_t tPlay = bobo::os::now_us();
    for (;;) {
      size_t n = 0;
      const uint32_t c0 = DWT->CYCCNT;
      const uint64_t u0 = bobo::os::now_us();
      rc = dec->read(buf, sizeof(buf) / sizeof(buf[0]), n);
      decCycles += DWT->CYCCNT - c0;
      maxDecUs = std::max(maxDecUs, static_cast<uint32_t>(bobo::os::now_us() - u0));
      if (rc != Result::Ok || !n) break;
      const bool last = g_stop || frames + n >= limit;
      for (size_t i = 0; i < n; ++i) {
        int16_t s = gain(buf[i], j.a);
        if (last) s = static_cast<int16_t>(int32_t(s) * int32_t(n - 1 - i) / int32_t(n));  // fade to zero
        buf[i] = s;
      }
      if (frames && !out.queuedMs()) ++starved;
      if (out.write(buf, n, 1000) != n) {
        rt_kprintf("BOBO_AUDIO_PLAY write timeout/suspended at %lu\n", static_cast<unsigned long>(frames));
        break;
      }
      if (!frames) firstMs = static_cast<uint32_t>((bobo::os::now_us() - j.cmdUs) / 1000);
      frames += n;
      if ((frames / rate) != ((frames - n) / rate)) minSram = std::min<uint32_t>(minSram, bobo::mem::free_size(bobo::mem::Internal));
      if (last) {
        stopped = true;
        break;
      }
    }
    wallMs = static_cast<uint32_t>((bobo::os::now_us() - tPlay) / 1000);
    heapLine("playing");
    const uint64_t c0 = bobo::os::now_us();
    out.close(true);
    const uint32_t closeMs = static_cast<uint32_t>((bobo::os::now_us() - c0) / 1000);
    const uint32_t hz = HAL_RCC_GetHCLKFreq(CORE_ID_HCPU);
    const uint32_t audioMs = static_cast<uint32_t>(uint64_t(frames) * 1000 / rate);
    // Decoder share of one core: its cycles over the audio's duration at HCLK.
    const uint32_t decPermille = audioMs ? static_cast<uint32_t>(uint64_t(decCycles) * 1000 / (uint64_t(audioMs) * (hz / 1000))) : 0;
    rt_kprintf("BOBO_AUDIO_PLAY %s rate=%lu dur_ms=%lu dec_open_ms=%lu out_open_ms=%lu cmd->first_write_ms=%lu "
               "played_ms=%lu wall_ms=%lu dec_cpu=%lu.%lu%% max_dec_us=%lu starved=%lu close_ms=%lu stopped=%d "
               "sram_min_during=%lu vol=%lu level=%u\n",
               j.path, static_cast<unsigned long>(rate), static_cast<unsigned long>(dec->durationMs()),
               static_cast<unsigned long>(decOpenUs / 1000), static_cast<unsigned long>(outOpenMs),
               static_cast<unsigned long>(firstMs), static_cast<unsigned long>(audioMs),
               static_cast<unsigned long>(wallMs), static_cast<unsigned long>(decPermille / 10),
               static_cast<unsigned long>(decPermille % 10), static_cast<unsigned long>(maxDecUs),
               static_cast<unsigned long>(starved), static_cast<unsigned long>(closeMs), stopped ? 1 : 0,
               static_cast<unsigned long>(minSram == UINT32_MAX ? 0 : minSram), static_cast<unsigned long>(j.a),
               hw::level());
  }
  dec->~LocalDecoder();
  bobo::mem::free(mem);
  heapLine("after");
}

// Levels of 100 ms windows: noise floor = the quietest window's RMS.
struct Levels {
  double sum2 = 0, sum = 0;
  int32_t peak = 0;
  uint32_t n = 0;
  double minRms = 1e9, maxRms = 0;
  int32_t maxPeak = 0;
  double dcSum = 0;
  uint32_t dcN = 0;
  void add(const int16_t* p, size_t k, uint32_t window) {
    for (size_t i = 0; i < k; ++i) {
      sum2 += double(p[i]) * p[i];
      sum += p[i];
      dcSum += p[i];
      ++dcN;
      peak = std::max<int32_t>(peak, std::abs(int32_t(p[i])));
      if (++n == window) {
        const double mean = sum / n;
        const double rms = std::sqrt(std::max(0.0, sum2 / n - mean * mean));
        minRms = std::min(minRms, rms);
        maxRms = std::max(maxRms, rms);
        maxPeak = std::max(maxPeak, peak);
        sum2 = sum = 0;
        peak = 0;
        n = 0;
      }
    }
  }
};

void runRec(const Job& j) {
  const uint32_t rate = 16000, seconds = j.a;
  const int gainHalfDb = static_cast<int>(j.b);
  bobo::storage::File f = bobo::storage::open(j.path, O_WRONLY | O_CREAT | O_TRUNC);
  if (!f) {
    rt_kprintf("BOBO_AUDIO_REC FAIL create %s\n", j.path);
    return;
  }
  uint8_t h[44];
  wavHeader(h, rate, 0);
  f.write(h, sizeof(h));
  hw::Capture mic;
  if (!mic.open(rate, gainHalfDb)) {
    rt_kprintf("BOBO_AUDIO_REC FAIL mic\n");
    return;
  }
  const uint32_t openMs = static_cast<uint32_t>((bobo::os::now_us() - j.cmdUs) / 1000);
  int16_t buf[1600];  // the PSRAM stack, not RAM0
  Levels lv;
  uint32_t total = 0, maxWriteUs = 0, firstSampleMs = 0;
  const uint32_t want = seconds * rate;
  while (total < want && !g_stop) {
    const size_t n = mic.read(buf, std::min<uint32_t>(want - total, 1600), 500);
    if (!n) {
      rt_kprintf("BOBO_AUDIO_REC no data after %lu samples\n", static_cast<unsigned long>(total));
      break;
    }
    if (!total) firstSampleMs = static_cast<uint32_t>((bobo::os::now_us() - j.cmdUs) / 1000);
    lv.add(buf, n, rate / 10);
    const uint64_t w0 = bobo::os::now_us();
    f.write(buf, n * sizeof(int16_t));
    const int64_t wUs = static_cast<int64_t>(bobo::os::now_us() - w0);  // v703 printed 4294966952: now_us stepped back once
    if (wUs >= 0 && wUs < 10000000) maxWriteUs = std::max(maxWriteUs, static_cast<uint32_t>(wUs));
    total += n;
  }
  const uint32_t firstFrame = mic.firstFrameUs() / 1000, firstKept = mic.firstKeptUs() / 1000;
  const uint32_t overruns = mic.overruns(), frames = mic.frames();
  mic.close();
  wavHeader(h, rate, total * 2);
  f.seek64(0);
  f.write(h, sizeof(h));
  f.close();
  rt_kprintf("BOBO_AUDIO_REC %s samples=%lu open_ms=%lu first_frame_ms=%lu first_kept_ms=%lu cmd->first_sample_ms=%lu "
             "frames=%lu overruns=%lu max_sd_write_us=%lu gain=%d dc=%ld",
             j.path, static_cast<unsigned long>(total), static_cast<unsigned long>(openMs),
             static_cast<unsigned long>(firstFrame), static_cast<unsigned long>(firstKept),
             static_cast<unsigned long>(firstSampleMs), static_cast<unsigned long>(frames),
             static_cast<unsigned long>(overruns), static_cast<unsigned long>(maxWriteUs), gainHalfDb,
             static_cast<long>(lv.dcN ? std::lround(lv.dcSum / lv.dcN) : 0));
  printDb("floor_rms_dbfs", lv.minRms);
  printDb("max_rms_dbfs", lv.maxRms);
  printDb("peak_dbfs", lv.maxPeak);
  rt_kprintf("\n");
}

// The speaker heard by the mic: windows of 5 ms (80 samples at 16 kHz).
void runProbe(const Job& j) {
  constexpr uint32_t rate = 16000, win = 80;
  const uint32_t vol = j.a, hz = j.b;
  hw::Capture mic;
  if (!mic.open(rate, 24, 200, 6000)) {
    rt_kprintf("BOBO_AUDIO_PROBE FAIL mic\n");
    return;
  }
  while (!mic.received()) rt_thread_mdelay(5);
  rt_thread_mdelay(600);  // baseline
  const uint32_t mOpen = mic.received();
  const uint64_t tOpen = bobo::os::now_us();
  hw::Output out;
  if (!out.open(rate, 100)) {
    rt_kprintf("BOBO_AUDIO_PROBE FAIL output\n");
    return;
  }
  const uint32_t openMs = static_cast<uint32_t>((bobo::os::now_us() - tOpen) / 1000);
  const uint32_t mWrite = mic.received();
  int16_t buf[160];
  double ph = 0, step = 2 * kPi * hz / rate;
  for (uint32_t left = rate * 3 / 10; left;) {  // 300 ms tone
    for (int i = 0; i < 160; ++i, ph += step) buf[i] = gain(static_cast<int16_t>(32000 * std::sin(ph)), vol);
    out.write(buf, 160, 500);
    left -= 160;
  }
  memset(buf, 0, sizeof(buf));
  for (int k = 0; k < 20; ++k) out.write(buf, 160, 500);  // 200 ms silence, amplifier on
  while (out.queuedMs()) rt_thread_mdelay(5);
  rt_thread_mdelay(150);
  const uint32_t mClose = mic.received();
  const uint64_t tClose = bobo::os::now_us();
  out.close(false);  // the queue is already empty: only the amplifier/DAC shutdown
  const uint32_t closeMs = static_cast<uint32_t>((bobo::os::now_us() - tClose) / 1000);
  const uint32_t mClosed = mic.received();
  rt_thread_mdelay(500);
  const uint32_t mEnd = mic.received();
  // Everything recorded so far is in the ring (6 s): read it out.
  const uint32_t total = mEnd;
  auto* pcm = static_cast<int16_t*>(bobo::mem::alloc(total * sizeof(int16_t), bobo::mem::Psram));
  uint32_t got = 0;
  while (pcm && got < total) {
    const size_t n = mic.read(pcm + got, total - got, 200);
    if (!n) break;
    got += n;
  }
  mic.close();
  if (!pcm || got < mEnd) {
    rt_kprintf("BOBO_AUDIO_PROBE FAIL read %lu/%lu\n", static_cast<unsigned long>(got), static_cast<unsigned long>(mEnd));
    bobo::mem::free(pcm);
    return;
  }
  auto peakIn = [&](uint32_t a, uint32_t b) {
    int32_t p = 0;
    for (uint32_t i = a; i < b && i < got; ++i) p = std::max<int32_t>(p, std::abs(int32_t(pcm[i])));
    return p;
  };
  auto rmsIn = [&](uint32_t a, uint32_t b) {
    double s = 0, m = 0;
    uint32_t n = 0;
    for (uint32_t i = a; i < b && i < got; ++i, ++n) m += pcm[i];
    if (!n) return 0.0;
    m /= n;
    for (uint32_t i = a; i < b && i < got; ++i) s += (pcm[i] - m) * (pcm[i] - m);
    return std::sqrt(s / n);
  };
  const uint32_t base0 = rate / 10;  // skip the first 100 ms after the warm-up
  const double baseRms = rmsIn(base0, mOpen);
  const int32_t basePeak = peakIn(base0, mOpen);
  // Onset: the first 5 ms window after the first write whose RMS is 4x the baseline (and >= 30 LSB).
  uint32_t onset = 0;
  for (uint32_t w = mWrite; w + win <= mClose; w += win)
    if (rmsIn(w, w + win) > std::max(4 * baseRms, 30.0)) {
      onset = w;
      break;
    }
  const double toneRms = onset ? rmsIn(onset + win, onset + win + rate / 5) : 0;
  const uint32_t toneEnd = onset ? onset + rate * 3 / 10 : mWrite + rate * 3 / 10;
  rt_kprintf("BOBO_AUDIO_PROBE vol=%lu hz=%lu level=%u open_ms=%lu close_ms=%lu onset_after_open_ms=%ld "
             "onset_after_first_write_ms=%ld base_peak=%ld open_window_peak=%ld silence_on_peak=%ld close_window_peak=%ld "
             "after_peak=%ld",
             static_cast<unsigned long>(vol), static_cast<unsigned long>(hz), hw::level(),
             static_cast<unsigned long>(openMs), static_cast<unsigned long>(closeMs),
             onset ? static_cast<long>((int64_t(onset) - mOpen) * 1000 / rate) : -1L,
             onset ? static_cast<long>((int64_t(onset) - mWrite) * 1000 / rate) : -1L, static_cast<long>(basePeak),
             static_cast<long>(peakIn(mOpen, onset ? onset : mWrite)),
             static_cast<long>(peakIn(toneEnd + rate / 20, mClose)),
             static_cast<long>(peakIn(mClose, mClosed + rate / 5)), static_cast<long>(peakIn(mClosed + rate / 5, got)));
  printDb("base_rms_dbfs", baseRms);
  printDb("tone_rms_dbfs", toneRms);
  printDb("silence_on_rms_dbfs", rmsIn(toneEnd + rate / 20, mClose));
  rt_kprintf("\n");
  if (j.path[0]) {
    bobo::storage::File f = bobo::storage::open(j.path, O_WRONLY | O_CREAT | O_TRUNC);
    uint8_t h[44];
    wavHeader(h, rate, got * 2);
    if (f) {
      f.write(h, sizeof(h));
      f.write(pcm, got * sizeof(int16_t));
      f.close();
      rt_kprintf("BOBO_AUDIO_PROBE wav %s samples=%lu marks open=%lu write=%lu close=%lu closed=%lu\n", j.path,
                 static_cast<unsigned long>(got), static_cast<unsigned long>(mOpen), static_cast<unsigned long>(mWrite),
                 static_cast<unsigned long>(mClose), static_cast<unsigned long>(mClosed));
    }
  }
  bobo::mem::free(pcm);
}

// VoiceAudio's capture path, as the capsule recorder / voice chat use it (Purpose::Playback leases may capture).
void runVRec(const Job& j) {
  auto& va = voice::voiceAudio();
  const uint64_t t0 = bobo::os::now_us();
  if (!va.begin(voice::VoiceAudio::Purpose::Playback)) {
    rt_kprintf("BOBO_AUDIO_VREC FAIL begin\n");
    return;
  }
  const uint32_t beginMs = static_cast<uint32_t>((bobo::os::now_us() - t0) / 1000);
  va.setCapture(true);
  bobo::storage::File f = bobo::storage::open(j.path, O_WRONLY | O_CREAT | O_TRUNC);
  uint8_t h[44];
  wavHeader(h, va.sampleRate(), 0);
  if (f) f.write(h, sizeof(h));
  int16_t buf[320];
  Levels lv;
  uint32_t total = 0, firstMs = 0;
  const uint32_t want = j.a * va.sampleRate();
  while (total < want && !g_stop) {
    const size_t n = va.readMic(buf, std::min<uint32_t>(320, want - total), 500);
    if (!n) {
      rt_kprintf("BOBO_AUDIO_VREC no mic data after %lu samples\n", static_cast<unsigned long>(total));
      break;
    }
    if (!total) firstMs = static_cast<uint32_t>((bobo::os::now_us() - t0) / 1000);
    lv.add(buf, n, va.sampleRate() / 10);
    if (f) f.write(buf, n * sizeof(int16_t));
    total += n;
  }
  const uint32_t rate = va.sampleRate();
  va.setCapture(false);
  va.end(voice::VoiceAudio::Purpose::Playback);
  if (f) {
    wavHeader(h, rate, total * 2);
    f.seek64(0);
    f.write(h, sizeof(h));
    f.close();
  }
  rt_kprintf("BOBO_AUDIO_VREC %s rate=%lu samples=%lu begin_ms=%lu cmd->first_mic_ms=%lu peak_now=%u",
             j.path, static_cast<unsigned long>(rate), static_cast<unsigned long>(total),
             static_cast<unsigned long>(beginMs), static_cast<unsigned long>(firstMs), va.micPeak());
  printDb("floor_rms_dbfs", lv.minRms);
  printDb("max_rms_dbfs", lv.maxRms);
  printDb("peak_dbfs", lv.maxPeak);
  rt_kprintf("\n");
}

// S4 LocalPlayback (src/audio/LocalPlayback.cpp): the system's local-media service with its own worker.
namespace lp {
constexpr bobo::svc::OwnerId kOwner = 0x53464155;  // 'SFAU': the console's test owner
bobo::svc::PlaybackId g_id = 0;
const char* phaseName(bobo::svc::PlaybackPhase p) {
  using P = bobo::svc::PlaybackPhase;
  return p == P::Idle ? "idle" : p == P::Playing ? "playing" : p == P::Paused ? "paused" : "interrupted";
}
void state() {
  const auto s = bobo::audio::playback::snapshot();
  rt_kprintf("BOBO_AUDIO_LP state session=%lu phase=%s route=%u pos_ms=%lu dur_ms=%lu title=%s bg=%d\n",
             static_cast<unsigned long>(s.state.session), phaseName(s.state.phase),
             static_cast<unsigned>(s.state.route), static_cast<unsigned long>(s.positionMs),
             static_cast<unsigned long>(s.durationMs), s.title, bobo::audio::playback::backgroundPlaying() ? 1 : 0);
}
}  // namespace lp

void runLp(const Job& j) {
  using bobo::svc::Result;
  heapLine("before");
  bobo::svc::MediaRef ref = 0;
  const uint64_t t0 = bobo::os::now_us();
  Result rc = bobo::audio::playback::grantLocal(lp::kOwner, j.path, ref);
  const uint32_t grantMs = static_cast<uint32_t>((bobo::os::now_us() - t0) / 1000);
  if (rc != Result::Ok) {
    rt_kprintf("BOBO_AUDIO_LP FAIL grant %d\n", static_cast<int>(rc));
    return;
  }
  const uint8_t saved = SETTINGS.speakerVolume;
  SETTINGS.speakerVolume = static_cast<uint8_t>(j.a);  // VoiceAudio::begin reads it for this session
  const uint64_t t1 = bobo::os::now_us();
  rc = bobo::audio::playback::play(lp::kOwner, &ref, 1, lp::g_id);
  const uint32_t playMs = static_cast<uint32_t>((bobo::os::now_us() - t1) / 1000);
  SETTINGS.speakerVolume = saved;
  rt_kprintf("BOBO_AUDIO_LP %s play=%d id=%lu grant_ms=%lu play_ms(=first PCM delivered to the link)=%lu "
             "cmd->playing_ms=%lu vol=%lu level=%u\n",
             j.path, static_cast<int>(rc), static_cast<unsigned long>(lp::g_id), static_cast<unsigned long>(grantMs),
             static_cast<unsigned long>(playMs), static_cast<unsigned long>((bobo::os::now_us() - j.cmdUs) / 1000),
             static_cast<unsigned long>(j.a), hw::level());
  heapLine("playing");
  lp::state();
}

void worker(void*) {
  for (;;) {
    rt_sem_take(g_go, RT_WAITING_FOREVER);
    const Job j = g_job;
    switch (j.kind) {
      case Kind::Tone: runTone(j); break;
      case Kind::Play: runPlay(j); break;
      case Kind::Rec: runRec(j); break;
      case Kind::Probe: runProbe(j); break;
      case Kind::VRec: runVRec(j); break;
      case Kind::Lp: runLp(j); break;
      default: break;
    }
    g_busy = false;
  }
}

bool copyFile(const char* from, const char* to) {
  bobo::storage::File in = bobo::storage::open(from);
  if (!in) return false;
  const char* slash = strrchr(to, '/');
  if (slash && slash != to) {
    char dir[96] = {};
    memcpy(dir, to, std::min<size_t>(slash - to, sizeof(dir) - 1));
    bobo::storage::mkdir(dir, true);
  }
  bobo::storage::File out = bobo::storage::open(to, O_WRONLY | O_CREAT | O_TRUNC);
  if (!out) return false;
  auto* buf = static_cast<uint8_t*>(bobo::mem::alloc(8192, bobo::mem::Psram));
  if (!buf) return false;
  bool ok = true;
  for (int n; (n = in.read(buf, 8192)) > 0;)
    if (out.write(buf, n) != size_t(n)) {
      ok = false;
      break;
    }
  bobo::mem::free(buf);
  return out.close() && ok;
}

bool startJob(const Job& j) {
  if (g_busy) {
    rt_kprintf("BOBO_AUDIO busy (bobo_audio stop)\n");
    return false;
  }
  if (!g_worker) {
    constexpr uint32_t kStack = 32 * 1024;  // minimp3 frame scratch ~16.3 KB + a decoded frame + the job
    void* stack = bobo::mem::alloc(kStack, bobo::mem::Psram);
    auto* tcb = static_cast<rt_thread_t>(rt_malloc(sizeof(struct rt_thread)));
    g_go = rt_sem_create("aud_go", 0, RT_IPC_FLAG_PRIO);
    if (!stack || !tcb || !g_go || rt_thread_init(tcb, "bobo_aud", worker, nullptr, stack, kStack, 9, 10) != RT_EOK) {
      rt_kprintf("BOBO_AUDIO FAIL worker\n");
      return false;
    }
    rt_thread_startup(tcb);
    g_worker = tcb;
  }
  g_job = j;
  g_stop = false;
  g_busy = true;
  rt_sem_release(g_go);
  return true;
}

}  // namespace

static void usage() {
  rt_kprintf("bobo_audio stat | level [0..15] | tone <hz> <ms> [vol] | play <path> [vol] [s] | stop | "
             "rec <path> <s> [gain_half_db] | probe [vol] [hz] [path] | cpu [ms]\n");
}

static void bobo_audio(int argc, char** argv) {
  if (argc < 2) return usage();
  const char* cmd = argv[1];
  auto arg = [&](int i, uint32_t def) { return argc > i ? static_cast<uint32_t>(strtoul(argv[i], nullptr, 10)) : def; };
  Job j;
  j.cmdUs = bobo::os::now_us();
  if (!strcmp(cmd, "stat")) {
    hw::report();
    heapLine("now");
    rt_kprintf("BOBO_AUDIO job busy=%d\n", g_busy ? 1 : 0);
  } else if (!strcmp(cmd, "level")) {
    if (argc > 2 && !hw::setLevel(static_cast<uint8_t>(arg(2, 10)))) rt_kprintf("BOBO_AUDIO level FAIL\n");
    rt_kprintf("BOBO_AUDIO level=%u\n", hw::level());
  } else if (!strcmp(cmd, "tone")) {
    j.kind = Kind::Tone;
    j.a = std::clamp<uint32_t>(arg(2, 1000), 50, 7000);
    j.b = std::min<uint32_t>(arg(3, 500), 10000);
    j.c = std::min<uint32_t>(arg(4, 30), 100);
    startJob(j);
  } else if (!strcmp(cmd, "play") && argc > 2) {
    j.kind = Kind::Play;
    strncpy(j.path, argv[2], sizeof(j.path) - 1);
    j.a = std::min<uint32_t>(arg(3, 30), 100);
    j.b = arg(4, 0);
    startJob(j);
  } else if (!strcmp(cmd, "rec") && argc > 3) {
    j.kind = Kind::Rec;
    strncpy(j.path, argv[2], sizeof(j.path) - 1);
    j.a = std::clamp<uint32_t>(arg(3, 5), 1, 120);
    j.b = arg(4, 24);
    startJob(j);
  } else if (!strcmp(cmd, "probe")) {
    j.kind = Kind::Probe;
    j.a = std::min<uint32_t>(arg(2, 30), 100);
    j.b = std::clamp<uint32_t>(arg(3, 1000), 100, 4000);
    if (argc > 4) strncpy(j.path, argv[4], sizeof(j.path) - 1);
    startJob(j);
  } else if (!strcmp(cmd, "cp") && argc > 3) {
    const uint64_t t0 = bobo::os::now_us();
    const bool ok = copyFile(argv[2], argv[3]);
    rt_kprintf("BOBO_AUDIO cp %s -> %s %s (%lu ms)\n", argv[2], argv[3], ok ? "ok" : "FAILED",
               static_cast<unsigned long>((bobo::os::now_us() - t0) / 1000));
  } else if (!strcmp(cmd, "rm") && argc > 2) {
    // Test media clean-up: a file, or an (emptied) directory.
    bool ok = bobo::storage::remove(argv[2]);
    if (!ok) ok = bobo::storage::rmdir(argv[2]);
    rt_kprintf("BOBO_AUDIO rm %s %s (exists now: %d)\n", argv[2], ok ? "ok" : "FAILED",
               bobo::storage::exists(argv[2]) ? 1 : 0);
  } else if (!strcmp(cmd, "vrec") && argc > 3) {
    j.kind = Kind::VRec;
    strncpy(j.path, argv[2], sizeof(j.path) - 1);
    j.a = std::clamp<uint32_t>(arg(3, 5), 1, 60);
    startJob(j);
  } else if (!strcmp(cmd, "lp") && argc > 2) {
    j.kind = Kind::Lp;
    strncpy(j.path, argv[2], sizeof(j.path) - 1);
    j.a = std::min<uint32_t>(arg(3, 30), 100);
    startJob(j);
  } else if (!strcmp(cmd, "prio")) {
    // bobo_audio prio [voice_rt] [media_rt] [svr_rt]: 0 / missing = leave. voice_rt also applies to later sessions.
    const uint8_t voiceRt = static_cast<uint8_t>(arg(2, 0)), mediaRt = static_cast<uint8_t>(arg(3, 0)),
                  svrRt = static_cast<uint8_t>(arg(4, 0));
    if (argc > 2) voice::g_sifliRtPrioOverride = voiceRt;
    struct {
      const char* name;
      uint8_t to;
    } const threads[] = {{"main", 0},          {"tshell", 0},          {"audiosvr", svrRt}, {"bobo_aud", 0},
                         {"voice_rx", voiceRt}, {"voice_tx", voiceRt}, {"local_media", mediaRt}};
    rt_kprintf("BOBO_AUDIO prio voice_override=%u:", voice::g_sifliRtPrioOverride);
    for (const auto& t : threads) {
      rt_thread_t th = rt_thread_find(const_cast<char*>(t.name));
      if (!th) continue;
      if (t.to) {
        rt_uint8_t p = t.to;
        rt_thread_control(th, RT_THREAD_CTRL_CHANGE_PRIORITY, &p);
      }
      rt_kprintf(" %s=%u", t.name, th->current_priority);
    }
    rt_kprintf("\n");
  } else if (!strcmp(cmd, "lpstate")) {
    lp::state();
  } else if (!strcmp(cmd, "lpstop") || !strcmp(cmd, "lppause") || !strcmp(cmd, "lpresume")) {
    using C = bobo::svc::PlaybackCommand;
    const C c = !strcmp(cmd, "lpstop") ? C::Stop : !strcmp(cmd, "lppause") ? C::Pause : C::Resume;
    const uint64_t t0 = bobo::os::now_us();
    const auto rc = bobo::audio::playback::control(lp::kOwner, lp::g_id, c);
    rt_kprintf("BOBO_AUDIO_LP %s=%d (%lu ms)\n", cmd, static_cast<int>(rc),
               static_cast<unsigned long>((bobo::os::now_us() - t0) / 1000));
    lp::state();
  } else if (!strcmp(cmd, "stop")) {
    g_stop = true;
    rt_kprintf("BOBO_AUDIO stop requested (busy=%d)\n", g_busy ? 1 : 0);
  } else if (!strcmp(cmd, "cpu")) {
    cpu::measure(std::clamp<uint32_t>(arg(2, 2000), 100, 20000), true);
  } else {
    usage();
  }
}
MSH_CMD_EXPORT(bobo_audio, audio checks: stat / level / tone / play / stop / rec / probe / cpu);
