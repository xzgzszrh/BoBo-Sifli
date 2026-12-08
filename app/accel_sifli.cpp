// bobo-sifli SF-INPUT (U19, user 11-23: "the SiFli board has a 3-axis accelerometer that BoBo doesn't use"): a
// read-mostly probe for the gyd7n6 board's accelerometer. Nothing here runs unless the console asks; BoBo's
// HalTiltSensor stays the stub (shim/m6/HalTiltSensor.h) until the feature is chosen.
//
// Why a probe: neither the board files (SiFli-EPD-Platform 74d2daf boards/sf32lb57-epd-gyd7n6: bsp_pinmux.c,
// hcpu/board.conf, Kconfig.board) nor the SDK HDK board (customer/boards/dpi-hdk_lb57gyd7n6_epd) nor the official
// firmware's sources name a motion sensor; the official firmware never touches one. Known parts on the buses:
// i2c1 (PA20 SCL / PA21 SDA): AW99703 frontlight 0x36 (only with HWEN = PA53 high), TPS65185/TPS651851 EPD PMIC 0x68;
// i2c2 (PA04 SCL / PA03 SDA, pull-ups on the switched CTP_3.3V): FT5446 touch 0x38.
//
//   bobo_accel scan                  1-byte read at every 7-bit address 0x08..0x77 on i2c1 and i2c2 -> who answers
//   bobo_accel id                    every answering address that is not a known part: registers 0x00..0x0F, 0x70,
//                                    0x75 (register-pointer write + read only) and the family guess
//   bobo_accel r <1|2> <addr> <reg> [n]   raw register reads (n <= 16)
//   bobo_accel xyz [n=5] [ms=200]    the found ST-register-compatible part (SC7A20/SC7A20H 0x11, SC7A22 0x13,
//                                    LIS2DH/LIS3DH 0x33 at 0x18/0x19): 100 Hz +-2 g, n samples (raw, mg, |a|), then
//                                    its CTRL registers are written back as they were (power-down at boot)
//   bobo_accel pins                  INT line search: the part's INT polarity bit (CTRL_REG6 0x25 bit 1) flipped, the
//                                    levels of PA00..PA59 read before / after (rt_pin_read only, no pinmux change)
//   bobo_accel w <reg> <val>         a register write to the found accelerometer only (never 0x36 / 0x38 / 0x68)
#include <finsh.h>
#include <rtdevice.h>
#include <rtthread.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

constexpr uint8_t kNoAddr = 0xFF;

struct Found {
  uint8_t bus = 0;  // 1 or 2
  uint8_t addr = kNoAddr;
  uint8_t who = 0;  // WHO_AM_I (0x0F)
  const char* name = "";
};
Found g_acc;  // what `bobo_accel id` found (ST-register-compatible parts only)

rt_i2c_bus_device* busOf(int bus) { return rt_i2c_bus_device_find(bus == 2 ? "i2c2" : "i2c1"); }

const char* knownPart(int bus, uint8_t addr) {
  if (bus == 1 && addr == 0x36) return "AW99703 frontlight";
  if (bus == 1 && addr == 0x68) return "TPS65185 EPD PMIC";
  if (bus == 2 && addr == 0x38) return "FT5446 touch";
  return nullptr;
}

rt_i2c_msg msg(uint8_t addr, uint16_t flags, uint8_t* buf, uint16_t len) {
  rt_i2c_msg m;
  memset(&m, 0, sizeof(m));
  m.addr = addr;
  m.flags = flags;
  m.buf = buf;
  m.len = len;
  return m;
}

bool ping(rt_i2c_bus_device* b, uint8_t addr) {
  uint8_t v = 0;
  rt_i2c_msg m = msg(addr, RT_I2C_RD, &v, 1);
  return rt_i2c_transfer(b, &m, 1) == 1;
}

int rd(rt_i2c_bus_device* b, uint8_t addr, uint8_t reg) {
  uint8_t v = 0;
  rt_i2c_msg m[2] = {msg(addr, RT_I2C_WR, &reg, 1), msg(addr, RT_I2C_RD, &v, 1)};
  return rt_i2c_transfer(b, m, 2) == 2 ? v : -1;
}

bool rdn(rt_i2c_bus_device* b, uint8_t addr, uint8_t reg, uint8_t* dst, uint16_t n) {
  rt_i2c_msg m[2] = {msg(addr, RT_I2C_WR, &reg, 1), msg(addr, RT_I2C_RD, dst, n)};
  return rt_i2c_transfer(b, m, 2) == 2;
}

bool wr(rt_i2c_bus_device* b, uint8_t addr, uint8_t reg, uint8_t val) {
  uint8_t d[2] = {reg, val};
  rt_i2c_msg m = msg(addr, RT_I2C_WR, d, 2);
  return rt_i2c_transfer(b, &m, 1) == 1;
}

// Family guess from the ID registers (datasheet / SDK driver values).
const char* guess(uint8_t addr, int r00, int r01, int r0f, int r70, int r75) {
  if (addr == 0x18 || addr == 0x19) {
    if (r0f == 0x11) return r70 == 0x28 ? "SC7A20H (Silan)" : "SC7A20 (Silan)";
    if (r0f == 0x13) return "SC7A22 (Silan)";
    if (r0f == 0x33) return "LIS2DH12 / LIS3DH (ST)";
    if (r00 == 0x87) return "STK8BA58 (Sensortek)";
    if (r00 == 0xF9 || r00 == 0xFA || r00 == 0xFB) return "BMA25x / BMA280 (Bosch)";
    if (r00 == 0x90) return "BMA400 (Bosch)";
    if (r00 == 0x13 || r00 == 0x16) return "BMA42x / BMA456 (Bosch)";
  }
  if ((addr == 0x0F || addr == 0x1F) && (r00 == 0x25 || r00 == 0x23 || r00 == 0x26)) return "STK832x (Sensortek)";
  if ((addr == 0x0E || addr == 0x0F) && r0f == 0x35) return "KXTJ3 (Kionix)";
  if ((addr == 0x12 || addr == 0x13) && r00 == 0x90) return "QMA6100P (QST)";
  if ((addr == 0x12 || addr == 0x13) && r00 == 0xE7) return "QMA7981 (QST)";
  if ((addr == 0x26 || addr == 0x27) && r01 == 0x13) return "DA215 / DA217 / DA218 (MiraMEMS)";
  if (addr == 0x15) return "MXC400x (MEMSIC)? check reg 0x0E";
  if ((addr == 0x6A || addr == 0x6B) && r0f == 0x6A) return "LSM6DSL / LSM6DS3TR-C (ST)";
  if ((addr == 0x6A || addr == 0x6B) && r0f == 0x69) return "LSM6DS3 (ST)";
  if ((addr == 0x6A || addr == 0x6B) && r0f == 0x6C) return "LSM6DSO (ST)";
  if ((addr == 0x6A || addr == 0x6B) && r00 == 0x05) return "QMI8658 (QST)";
  if ((addr == 0x68 || addr == 0x69) && r75 == 0x68) return "MPU6050 (InvenSense)";
  return "unknown";
}

void scan() {
  for (int bus = 1; bus <= 2; ++bus) {
    rt_i2c_bus_device* b = busOf(bus);
    if (!b) {
      rt_kprintf("BOBO_ACCEL scan i2c%d: no bus\n", bus);
      continue;
    }
    char line[160];
    int n = snprintf(line, sizeof(line), "BOBO_ACCEL scan i2c%d:", bus);
    int found = 0;
    const uint32_t t0 = rt_tick_get();
    for (uint8_t a = 0x08; a <= 0x77; ++a) {
      if (!ping(b, a)) continue;
      ++found;
      const char* nm = knownPart(bus, a);
      n += snprintf(line + n, sizeof(line) - n, " 0x%02x%s%s", a, nm ? "=" : "", nm ? nm : "");
      if (n > static_cast<int>(sizeof(line)) - 40) {
        rt_kprintf("%s\n", line);
        n = snprintf(line, sizeof(line), "BOBO_ACCEL scan i2c%d (cont):", bus);
      }
    }
    rt_kprintf("%s (%d answered, %lu ms)\n", line, found, static_cast<unsigned long>(rt_tick_get() - t0));
  }
}

void ident() {
  g_acc = Found{};
  int candidates = 0;
  for (int bus = 1; bus <= 2; ++bus) {
    rt_i2c_bus_device* b = busOf(bus);
    if (!b) continue;
    for (uint8_t a = 0x08; a <= 0x77; ++a) {
      if (knownPart(bus, a) || !ping(b, a)) continue;
      ++candidates;
      char line[120];
      int n = snprintf(line, sizeof(line), "BOBO_ACCEL id i2c%d 0x%02x regs00-0f", bus, a);
      int r[16];
      for (uint8_t i = 0; i < 16; ++i) {
        r[i] = rd(b, a, i);
        n += snprintf(line + n, sizeof(line) - n, r[i] < 0 ? " --" : " %02x", r[i]);
      }
      const int r70 = rd(b, a, 0x70), r75 = rd(b, a, 0x75);
      const char* fam = guess(a, r[0], r[1], r[15], r70, r75);
      rt_kprintf("%s r70=%02x r75=%02x -> %s\n", line, r70 < 0 ? 0 : r70, r75 < 0 ? 0 : r75, fam);
      const bool st = (a == 0x18 || a == 0x19) && (r[15] == 0x11 || r[15] == 0x13 || r[15] == 0x33);
      if (st && g_acc.addr == kNoAddr) {
        g_acc.bus = static_cast<uint8_t>(bus);
        g_acc.addr = a;
        g_acc.who = static_cast<uint8_t>(r[15]);
        g_acc.name = fam;
      }
    }
  }
  if (g_acc.addr != kNoAddr)
    rt_kprintf("BOBO_ACCEL found %s at i2c%u 0x%02x (who 0x%02x)\n", g_acc.name, g_acc.bus, g_acc.addr, g_acc.who);
  else
    rt_kprintf("BOBO_ACCEL found no ST-register-compatible accelerometer (%d unknown address(es) answered)\n",
               candidates);
}

bool needAcc() {
  if (g_acc.addr == kNoAddr) ident();
  return g_acc.addr != kNoAddr;
}

void xyz(int count, int periodMs) {
  if (!needAcc()) return;
  rt_i2c_bus_device* b = busOf(g_acc.bus);
  const uint8_t a = g_acc.addr;
  const bool sc7h = g_acc.who == 0x11;  // SC7A20(H): HR is CTRL0 0x1F bit 0 (freeink Imu.cpp)
  const int c0 = sc7h ? rd(b, a, 0x1F) : 0, c1 = rd(b, a, 0x20), c4 = rd(b, a, 0x23);
  rt_kprintf("BOBO_ACCEL before: ctrl0=%02x ctrl1=%02x ctrl4=%02x\n", c0 < 0 ? 0 : c0, c1 < 0 ? 0 : c1,
             c4 < 0 ? 0 : c4);
  if (c1 < 0 || c4 < 0) return;
  bool ok = wr(b, a, 0x20, 0x07) && (!sc7h || wr(b, a, 0x1F, 0x01)) && wr(b, a, 0x23, 0x80) && wr(b, a, 0x20, 0x57);
  rt_thread_mdelay(40);  // the first samples after power-up
  for (int i = 0; ok && i < count; ++i) {
    uint8_t d[6];
    if (!rdn(b, a, 0x28 | 0x80, d, 6)) {
      rt_kprintf("BOBO_ACCEL xyz #%d: read failed\n", i + 1);
      ok = false;
      break;
    }
    const int16_t x = static_cast<int16_t>(d[0] | d[1] << 8), y = static_cast<int16_t>(d[2] | d[3] << 8),
                  z = static_cast<int16_t>(d[4] | d[5] << 8);
    // +-2 g, left-justified: 16384 = 1 g (SC7A20H datasheet 13.13; LIS2DH the same scale in 16-bit terms)
    const int mx = x * 1000 / 16384, my = y * 1000 / 16384, mz = z * 1000 / 16384;
    const int norm = static_cast<int>(std::lround(std::sqrt(static_cast<double>(mx) * mx + 1.0 * my * my + 1.0 * mz * mz)));
    rt_kprintf("BOBO_ACCEL xyz #%d raw %6d %6d %6d  mg %5d %5d %5d  |a| %d mg\n", i + 1, x, y, z, mx, my, mz, norm);
    if (i + 1 < count) rt_thread_mdelay(periodMs);
  }
  // back as it was (the boot state: power-down)
  const bool back = wr(b, a, 0x20, static_cast<uint8_t>(c1)) && wr(b, a, 0x23, static_cast<uint8_t>(c4)) &&
                    (!sc7h || wr(b, a, 0x1F, static_cast<uint8_t>(c0)));
  rt_kprintf("BOBO_ACCEL after: ctrl1=%02x ctrl4=%02x restored=%d\n", rd(b, a, 0x20), rd(b, a, 0x23), back ? 1 : 0);
}

void pins() {
  if (!needAcc()) return;
  rt_i2c_bus_device* b = busOf(g_acc.bus);
  const uint8_t a = g_acc.addr;
  const int c6 = rd(b, a, 0x25);
  if (c6 < 0) return;
  constexpr int kPins = 60;
  uint8_t lv0[kPins], lv1[kPins];
  for (int p = 0; p < kPins; ++p) lv0[p] = static_cast<uint8_t>(rt_pin_read(p));
  wr(b, a, 0x25, static_cast<uint8_t>(c6 ^ 0x02));  // INT1/INT2 polarity flipped: the idle level flips
  rt_thread_mdelay(5);
  for (int p = 0; p < kPins; ++p) lv1[p] = static_cast<uint8_t>(rt_pin_read(p));
  wr(b, a, 0x25, static_cast<uint8_t>(c6));
  rt_thread_mdelay(5);
  char line[160];
  int n = snprintf(line, sizeof(line), "BOBO_ACCEL pins ctrl6=%02x->%02x followed:", c6, c6 ^ 0x02);
  int hits = 0;
  for (int p = 0; p < kPins; ++p) {
    if (lv0[p] == lv1[p]) continue;
    const int back = rt_pin_read(p);
    n += snprintf(line + n, sizeof(line) - n, " PA%02d(%d->%d->%d)", p, lv0[p], lv1[p], back);
    ++hits;
  }
  rt_kprintf("%s%s\n", line, hits ? "" : " none (INT not wired, or its pad has no input enabled)");
  n = snprintf(line, sizeof(line), "BOBO_ACCEL pins levels PA00-59:");
  for (int p = 0; p < kPins; ++p) n += snprintf(line + n, sizeof(line) - n, "%s%d", p % 10 ? "" : " ", lv0[p]);
  rt_kprintf("%s\n", line);
}

}  // namespace

static void bobo_accel(int argc, char** argv) {
  const char* cmd = argc > 1 ? argv[1] : "";
  if (!strcmp(cmd, "scan")) {
    scan();
  } else if (!strcmp(cmd, "id")) {
    ident();
  } else if (!strcmp(cmd, "r") && argc > 4) {
    const int bus = atoi(argv[2]);
    const uint8_t addr = static_cast<uint8_t>(strtoul(argv[3], nullptr, 0));
    const uint8_t reg = static_cast<uint8_t>(strtoul(argv[4], nullptr, 0));
    int n = argc > 5 ? atoi(argv[5]) : 1;
    if (n < 1) n = 1;
    if (n > 16) n = 16;
    rt_i2c_bus_device* b = busOf(bus);
    char line[96];
    int k = snprintf(line, sizeof(line), "BOBO_ACCEL r i2c%d 0x%02x reg 0x%02x:", bus, addr, reg);
    for (int i = 0; b && i < n; ++i) {
      const int v = rd(b, addr, static_cast<uint8_t>(reg + i));
      k += snprintf(line + k, sizeof(line) - k, v < 0 ? " --" : " %02x", v);
    }
    rt_kprintf("%s\n", b ? line : "BOBO_ACCEL r: no bus");
  } else if (!strcmp(cmd, "w") && argc > 3) {
    if (!needAcc()) return;
    const uint8_t reg = static_cast<uint8_t>(strtoul(argv[2], nullptr, 0));
    const uint8_t val = static_cast<uint8_t>(strtoul(argv[3], nullptr, 0));
    rt_i2c_bus_device* b = busOf(g_acc.bus);
    const bool ok = wr(b, g_acc.addr, reg, val);
    rt_kprintf("BOBO_ACCEL w i2c%u 0x%02x reg 0x%02x = 0x%02x -> %s (reads 0x%02x)\n", g_acc.bus, g_acc.addr, reg, val,
               ok ? "ok" : "failed", rd(b, g_acc.addr, reg));
  } else if (!strcmp(cmd, "xyz")) {
    int n = argc > 2 ? atoi(argv[2]) : 5;
    int ms = argc > 3 ? atoi(argv[3]) : 200;
    if (n < 1) n = 1;
    if (n > 50) n = 50;
    if (ms < 10) ms = 10;
    xyz(n, ms);
  } else if (!strcmp(cmd, "pins")) {
    pins();
  } else {
    rt_kprintf("BOBO_ACCEL found=%d", g_acc.addr != kNoAddr ? 1 : 0);
    if (g_acc.addr != kNoAddr) rt_kprintf(" %s i2c%u 0x%02x who 0x%02x", g_acc.name, g_acc.bus, g_acc.addr, g_acc.who);
    rt_kprintf("\nusage: bobo_accel scan | id | r <1|2> <addr> <reg> [n] | xyz [n] [ms] | pins | w <reg> <val>\n");
  }
}
MSH_CMD_EXPORT(bobo_accel, accelerometer probe (U19): scan | id | r <bus> <addr> <reg> [n] | xyz [n] [ms] | pins | w);
