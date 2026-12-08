// bobo-sifli SF-LIGHT: HalFrontlight (shim/m6/HalFrontlight.h) on the gyd7n6 board's AW99703.
//
// Hardware (SiFli-EPD-Platform 74d2daf boards/sf32lb57-epd-gyd7n6/bsp_frontlight.c, read-only): AW99703 at 0x36 on
// i2c1, HWEN = PA53 (low = chip off and reset). Registers the vendor driver writes: MODE 0x02 (0x14 = I2C linear
// dimming, PWM input unconnected; | 0x01 = backlight on), LEDCUR 0x03 (bits 7..3 full-scale current code, 19 = 20 mA;
// bits 2..0 = string enables: 0x04 HVLED3 = the cool string, 0x02 HVLED2 = the warm string), BSTCTR2 0x05 (0x40: 10 uH
// boost inductor), LEDLSB 0x06 (bits 2..0) + LEDMSB 0x07 (the 11-bit brightness, latched on the MSB write).
// One brightness code drives every enabled string: the chip has no per-string current, so warmth is three states -
// cool (cool string only), mixed (both), warm (warm string only) - not a continuous mix. BoBo's 0..100 warmth maps
// 0..33 -> cool, 34..66 -> mixed, 67..100 -> warm, and mixed halves the per-string code so the total light stays
// about the same as one string (ESP32's dual-PWM boards also keep the total and split it).
// Brightness: ESP32's perceptual curve (FrontlightManager: duty = full * (pct/100)^1.6554, 1 % = the smallest
// non-zero step) over the vendor's range (0..100 % = codes 0..1023, the lower half of the 11-bit range at 20 mA
// full scale, i.e. at most ~10 mA per string). No fades: ESP32 applies each change at once.
// Sleep: LIGHT (page-turn T1) leaves HWEN and the chip alone (the AW99703 keeps its registers while HWEN is high).
// Lock (T2) and power-off (T3): suspend() drops HWEN; resume() brings it back (app/power_sifli.cpp).
#include "HalFrontlight.h"

#include <finsh.h>
#include <rtdevice.h>
#include <rtthread.h>

#include <Logging.h>
#include <bobo/os.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
constexpr uint16_t kAddr = 0x36;
constexpr rt_base_t kHwenPin = 53;  // PA53
constexpr uint8_t kMode = 0x02, kLedCur = 0x03, kBstCtr2 = 0x05, kLedLsb = 0x06, kLedMsb = 0x07;
constexpr uint8_t kModeLinearI2c = 0x14, kModeBacklightOn = 0x01;
constexpr uint8_t kFullScale20mA = 19 << 3;
constexpr uint8_t kCool = 0x04, kWarm = 0x02;
constexpr uint16_t kMaxCode = 1023;  // vendor: logical 100 % = the lower half of the 11-bit range

rt_i2c_bus_device* g_bus = nullptr;
bool g_chipUp = false;  // HWEN high and the init registers written
uint8_t g_channels = 0;
uint16_t g_code = 0;  // per-string code last written
uint32_t g_lastApplyUs = 0, g_applies = 0, g_errors = 0;
int g_id = -1;        // register 0x00 as read at begin()
rt_mutex_t g_lock = nullptr;

rt_i2c_msg msgOf(uint16_t flags, uint8_t* buf, uint16_t len) {
  rt_i2c_msg m;
  memset(&m, 0, sizeof(m));
  m.addr = kAddr;
  m.flags = flags;
  m.len = len;
  m.buf = buf;
  return m;
}

bool wr(uint8_t reg, uint8_t value) {
  uint8_t data[2] = {reg, value};
  rt_i2c_msg msg = msgOf(RT_I2C_WR, data, sizeof(data));
  const bool ok = rt_i2c_transfer(g_bus, &msg, 1) == 1;
  if (!ok) ++g_errors;
  return ok;
}

int rd(uint8_t reg) {
  uint8_t value = 0;
  rt_i2c_msg msgs[2] = {msgOf(RT_I2C_WR, &reg, 1), msgOf(RT_I2C_RD, &value, 1)};
  return rt_i2c_transfer(g_bus, msgs, 2) == 2 ? value : -1;
}

uint8_t channelsFor(uint8_t warmth) { return warmth <= 33 ? kCool : warmth >= 67 ? kWarm : kCool | kWarm; }

uint16_t codeFor(uint8_t percent, uint8_t channels) {
  if (!percent) return 0;
  if (percent > 100) percent = 100;
  uint32_t code = static_cast<uint32_t>(std::lround(kMaxCode * std::pow(percent / 100.0, 1.6554)));
  if (!code) code = 1;
  if (channels == (kCool | kWarm)) code = (code + 1) / 2;  // two strings: the same total light
  return static_cast<uint16_t>(code ? code : 1);
}

void chipOff() {
  rt_pin_write(kHwenPin, PIN_LOW);
  g_chipUp = false;
  g_code = 0;
}

// Brings the light to (channels, code); code 0 = off (HWEN low, as the vendor driver).
bool drive(uint8_t channels, uint16_t code) {
  if (!g_bus) return false;
  if (!code) {
    chipOff();
    return true;
  }
  if (!g_chipUp) {
    rt_pin_write(kHwenPin, PIN_HIGH);
    rt_thread_mdelay(1);  // HWEN to I2C ready: at least 250 us
    if (!wr(kMode, kModeLinearI2c) || !wr(kLedCur, kFullScale20mA | channels) || !wr(kBstCtr2, 0x40)) {
      chipOff();
      return false;
    }
    g_chipUp = true;
    g_channels = channels;
  } else if (channels != g_channels) {
    if (!wr(kLedCur, kFullScale20mA | channels)) return false;
    g_channels = channels;
  }
  if (code != g_code || !(rd(kMode) & kModeBacklightOn)) {
    if (!wr(kLedLsb, code & 0x07) || !wr(kLedMsb, static_cast<uint8_t>(code >> 3)) ||
        !wr(kMode, kModeLinearI2c | kModeBacklightOn))
      return false;
    g_code = code;
  }
  return true;
}
}  // namespace

HalFrontlight& HalFrontlight::getInstance() {
  static HalFrontlight instance;
  return instance;
}

void HalFrontlight::begin(uint8_t brightness, uint8_t warmth, bool on) {
  lastBrightness = brightness > 100 ? 100 : brightness;
  warmth_ = warmth > 100 ? 100 : warmth;
  if (!g_lock) g_lock = rt_mutex_create("bobo_fl", RT_IPC_FLAG_PRIO);
  g_bus = rt_i2c_bus_device_find("i2c1");
  if (g_bus) {
    rt_pin_mode(kHwenPin, PIN_MODE_OUTPUT);
    rt_pin_write(kHwenPin, PIN_HIGH);
    rt_thread_mdelay(1);
    g_id = rd(0x00);  // any answer at 0x36 = the driver is fitted
    chipOff();
  }
  present_ = g_bus && g_id >= 0;
  lit = on && present_;
  suspended_ = false;
  apply();
  LOG_INF("LIGHT", "Frontlight up: %u%% warm=%u%% %s (AW99703 %s, reg0=0x%02x)", lastBrightness, warmth_,
          lit ? "on" : "off", present_ ? "found" : "missing", g_id < 0 ? 0 : g_id);
}

void HalFrontlight::apply() {
  if (!present_) return;
  const uint64_t t0 = bobo::os::now_us();
  rt_mutex_take(g_lock, RT_WAITING_FOREVER);
  const uint8_t ch = channelsFor(warmth_);
  drive(ch, lit && !suspended_ ? codeFor(lastBrightness, ch) : 0);
  rt_mutex_release(g_lock);
  g_lastApplyUs = static_cast<uint32_t>(bobo::os::now_us() - t0);
  ++g_applies;
}

void HalFrontlight::setBrightness(uint8_t percent) {
  lastBrightness = percent > 100 ? 100 : percent;
  if (lit) apply();
}

void HalFrontlight::setWarmth(uint8_t warmPercent) {
  warmth_ = warmPercent > 100 ? 100 : warmPercent;
  if (lit) apply();
}

void HalFrontlight::setOn(bool on) {
  if (on == lit) return;
  lit = on;
  apply();
}

void HalFrontlight::suspend() {
  if (suspended_) return;
  suspended_ = true;
  apply();
  rt_kprintf("BOBO_LIGHT suspend lit=%d pa53=%d apply_us=%lu\n", lit ? 1 : 0,
             g_bus ? static_cast<int>(rt_pin_read(kHwenPin)) : -1, static_cast<unsigned long>(g_lastApplyUs));
}

// 超省电模式 (app/power_sifli.cpp, after the system slept DEEP with the light on): HWEN low resets the AW99703, so a
// chip still holding the mode, current and brightness written last never lost HWEN - the light stayed on. A reset chip
// is brought back at once (false: the caller stops sleeping DEEP while the light is on).
bool HalFrontlight::checkChip() {
  if (!present_ || !lit || suspended_ || !g_bus) return true;
  rt_mutex_take(g_lock, RT_WAITING_FOREVER);
  bool ok = true;
  if (g_chipUp && g_code) {
    const int mode = rd(kMode), cur = rd(kLedCur), msb = rd(kLedMsb);
    ok = mode >= 0 && (mode & kModeBacklightOn) && cur == (kFullScale20mA | g_channels) &&
         msb == static_cast<uint8_t>(g_code >> 3);
    if (!ok) {
      rt_kprintf("BOBO_LIGHT chip lost its state: mode=0x%02x cur=0x%02x msb=0x%02x (want code %u ch 0x%x) pa53=%d\n",
                 mode, cur, msb, g_code, g_channels, static_cast<int>(rt_pin_read(kHwenPin)));
      g_chipUp = false;  // the next drive() writes the init registers again
      g_code = 0;
    }
  }
  rt_mutex_release(g_lock);
  if (!ok) apply();
  return ok;
}

void HalFrontlight::resume(bool on) {
  suspended_ = false;
  lit = on && present_;
  apply();
  rt_kprintf("BOBO_LIGHT resume on=%d brightness=%u warmth=%u code=%u channels=0x%x apply_us=%lu\n", lit ? 1 : 0,
             lastBrightness, warmth_, g_code, g_chipUp ? g_channels : 0, static_cast<unsigned long>(g_lastApplyUs));
}

// ---- console ----------------------------------------------------------------------------------------------------
//   bobo_light                  state + AW99703 registers 0x00..0x0F + PA53
//   bobo_light on|off           Frontlight.setOn
//   bobo_light b <0..100>       Frontlight.setBrightness;  bobo_light w <0..100>  Frontlight.setWarmth
//   bobo_light sweep [ms]       brightness 1,2,5,10,20,35,50,75,100 then back to the setting (ms per step, 1500)
static void bobo_light(int argc, char** argv) {
  auto& fl = Frontlight;
  if (argc > 1 && !strcmp(argv[1], "on")) fl.setOn(true);
  if (argc > 1 && !strcmp(argv[1], "off")) fl.setOn(false);
  if (argc > 2 && !strcmp(argv[1], "b")) fl.setBrightness(static_cast<uint8_t>(atoi(argv[2])));
  if (argc > 2 && !strcmp(argv[1], "w")) fl.setWarmth(static_cast<uint8_t>(atoi(argv[2])));
  if (argc > 1 && !strcmp(argv[1], "sweep")) {
    const int ms = argc > 2 ? atoi(argv[2]) : 1500;
    const uint8_t keep = fl.brightness();
    const bool wasOn = fl.isOn();
    fl.setOn(true);
    for (const uint8_t p : {1, 2, 5, 10, 20, 35, 50, 75, 100}) {
      fl.setBrightness(p);
      rt_kprintf("BOBO_LIGHT sweep %u%% code=%u channels=0x%x apply_us=%lu\n", p, g_code, g_channels,
                 static_cast<unsigned long>(g_lastApplyUs));
      rt_thread_mdelay(ms);
    }
    fl.setBrightness(keep);
    fl.setOn(wasOn);
  }
  rt_kprintf("BOBO_LIGHT present=%d on=%d suspended=%d brightness=%u warmth=%u channels=0x%x code=%u pa53=%d "
             "applies=%lu last_apply_us=%lu i2c_errors=%lu\n",
             fl.present() ? 1 : 0, fl.isOn() ? 1 : 0, fl.suspended() ? 1 : 0, fl.brightness(), fl.warmth(),
             g_chipUp ? g_channels : 0, g_code, g_bus ? static_cast<int>(rt_pin_read(kHwenPin)) : -1,
             static_cast<unsigned long>(g_applies), static_cast<unsigned long>(g_lastApplyUs),
             static_cast<unsigned long>(g_errors));
  if (g_bus && g_chipUp) {
    rt_mutex_take(g_lock, RT_WAITING_FOREVER);
    char line[96];
    int n = snprintf(line, sizeof(line), "BOBO_LIGHT regs");
    for (uint8_t r = 0; r < 0x10; ++r) {
      const int v = rd(r);
      n += snprintf(line + n, sizeof(line) - n, v < 0 ? " --" : " %02x", v);
    }
    rt_mutex_release(g_lock);
    rt_kprintf("%s\n", line);
  } else {
    rt_kprintf("BOBO_LIGHT regs: chip off (HWEN low)\n");
  }
}
MSH_CMD_EXPORT(bobo_light, frontlight: state + AW99703 regs / on / off / b <pct> / w <pct> / sweep [ms]);
