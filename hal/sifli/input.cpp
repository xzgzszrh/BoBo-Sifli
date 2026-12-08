// bobo::input on the SiFli EPD board (port/step5-input bobo/input.h; SF-M6). See bobo_backend/input.h.
//
// Drivers -> one queue of raw events (os::queue, 48 slots):
//   touch   FT5446 through the SDK "touch" device (bsp_touch_ft5446.c: IRQ pin 2 on I2C2; DOWN with the
//           contact position while touched, UP with the last position). Our thread wakes on the device's
//           rx indication; the first DOWN of a contact is Down, later ones Move.
//   keys    SF-INPUT (U9/U11): the one key line PA34 (KEY1/KEY2/KEY3 through an ADC ladder, channel 6) is decoded by
//           key_ladder.h on our own thread - the line interrupt only wakes it; reads are repeated until they agree,
//           KEY2 + KEY3 together is Up + Down (the platform's buttons.c named it KEY1 = power: U9), and a press ends
//           from the line level (no stuck key). Press / Release, as before.
// poll() = the portable EventPump (KeyClassifier: Short on the press edge unless the key has a long-press
// policy; TouchClassifier: Tap / LongPress / Swipe) over that queue.
// The frame layer (EventFrame g_frame) is fed by dispatch() and by its own update() (poll(e, 0)).
// SF-INPUT (U13): an observer sees every raw touch event as poll() hands it out (app/edge_nav_sifli.cpp: the edge
// gestures); claimTouchContact() hides the rest of a contact from the frame (EventFrame::suppressTouchContact).
#include <rtdevice.h>
#include <rthw.h>
#include <rtthread.h>

#include <bobo/input.h>
#include <bobo/log.h>
#include <bobo/os.h>
#include <bobo/power.h>

#include <cstdlib>
#include <cstring>

#include "adc_share.h"
#include "board.h"
#include "drv_gpio.h"
#include "drv_touch.h"
#include "key_ladder.h"

namespace bobo::sifli {
namespace {
struct rt_mutex g_adcMutex;
bool g_adcMutexReady = false;
}  // namespace
void adcLock() {
  if (g_adcMutexReady) rt_mutex_take(&g_adcMutex, RT_WAITING_FOREVER);
}
void adcUnlock() {
  if (g_adcMutexReady) rt_mutex_release(&g_adcMutex);
}
}  // namespace bobo::sifli

static int bobo_adc_share_init() {
  rt_mutex_init(&bobo::sifli::g_adcMutex, "bobo_adc", RT_IPC_FLAG_PRIO);
  bobo::sifli::g_adcMutexReady = true;
  return 0;
}
INIT_PREV_EXPORT(bobo_adc_share_init);

namespace bobo::input::sifli {

EventFrame g_frame;

namespace {

constexpr const char* kTag = "input";
// Portrait (what the FT5446 / the platform report: 684 x 1216) -> panel-native (1216 x 684, the Mono1
// frame): native x = portrait y, native y = 683 - portrait x (display.cpp maps frames the same way).
constexpr int kPortraitW = LCD_HOR_RES_MAX;
constexpr int kNativeW = LCD_VER_RES_MAX, kNativeH = LCD_HOR_RES_MAX;

os::QueueHandle g_queue = nullptr;
os::SemaphoreHandle g_touchReady = nullptr;
rt_device_t g_touch = nullptr;
bool g_touching = false;
bool g_keys = false;
bool g_trace = false;
uint32_t g_dropped = 0;
EventPump g_pump;
volatile uint32_t g_touchDowns = 0;  // contacts from the touch IC (never from post())
TouchObserver g_touchObserver = nullptr;
volatile bool g_claim = false;
uint32_t g_claims = 0;

rt_err_t touchIndicate(rt_device_t, rt_size_t) {
  if (g_touchReady) os::sem_give(g_touchReady);
  return RT_EOK;
}

void push(const Event& e) {
  if (g_queue && !os::queue_send(g_queue, &e, os::kNoWait)) ++g_dropped;
}

void touchTask(void*) {
  for (;;) {
    os::sem_take(g_touchReady, os::kForever);
    struct touch_message msg;
    while (rt_device_read(g_touch, 0, &msg, 1) == 1) {
      Event e;
      e.tMs = os::now_ms();
      e.kind = Kind::Touch;
      e.x = static_cast<int16_t>(msg.y);
      e.y = static_cast<int16_t>(kPortraitW - 1 - msg.x);
      if (msg.event == TOUCH_EVENT_DOWN) {
        e.action = g_touching ? Action::Move : Action::Down;
        if (!g_touching) {
          ++g_touchDowns;
          bobo::power::sifli::noteTouchDown();  // 超省电模式: did this contact wake DEEP itself? (power_backend)
        }
        g_touching = true;
      } else if (msg.event == TOUCH_EVENT_UP) {
        e.action = Action::Up;
        g_touching = false;
      } else {
        continue;
      }
      push(e);
    }
  }
}

// ---- keys (SF-INPUT) ------------------------------------------------------------------------------------------
namespace keys {

constexpr int kPin = BSP_KEY1_PIN;  // PA34: KEY1/KEY2/KEY3 all pull it up (board.conf BSP_KEY1_ACTIVE_HIGH)
constexpr uint32_t kChannel = 6;    // board.conf ADC_BUTTON_GROUP1_ADC_DEV_CHANNEL
constexpr uint32_t kPadSettleUs = 250;  // SDK button.c waits 100 us after the pad switch; low reads seen with that

struct rt_semaphore g_sem;
bool g_ready = false;
rt_device_t g_adc = nullptr;
ladder::Decoder g_dec;
volatile uint32_t g_lastMv = 0;
uint32_t g_adcErrors = 0;

// Console line simulation (bobo_keys sim): the decoder reads a scripted voltage instead of the ADC.
struct SimStep {
  uint32_t fromMs;
  uint32_t mv;
};
struct Sim {
  volatile bool active = false;
  uint32_t start = 0, holdMs = 0;
  SimStep steps[4]{};
  int n = 0;
} g_sim;

bool simLevelAt(uint32_t now, uint32_t& mv) {
  const uint32_t t = now - g_sim.start;
  if (t >= g_sim.holdMs) {
    mv = 0;
    return false;
  }
  mv = g_sim.steps[0].mv;
  for (int i = 0; i < g_sim.n; ++i)
    if (t >= g_sim.steps[i].fromMs) mv = g_sim.steps[i].mv;
  return mv > 1500;
}

struct Trace {
  uint32_t t, mv;
  uint8_t bit;
  bool pressed, sim;
  const char* why;
};
Trace g_log[24];
uint32_t g_logN = 0;

void isr(void*) {
  if (g_ready) rt_sem_release(&g_sem);
}

void padDigital() {
  const int pad = PAD_PA00 + kPin;
  HAL_PIN_Set(pad, static_cast<pin_function>(GPIO_A0 + kPin), PIN_NOPULL, 1);
  HAL_PIN_SetMode(pad, 1, PIN_DIGITAL_IO_NORMAL);
}

// One ADC read of the line, as SDK middleware/button/button.c button_find_adc_button_id() does it (pad to analog,
// channel on, read, channel off, pad back), with a longer settle; the interrupt is off only inside the ADC lock.
uint32_t readOnce() {
  rt_adc_cmd_read_arg_t arg;
  arg.channel = kChannel;
  arg.value = 0;
  bobo::sifli::AdcGuard guard;
  rt_pin_irq_enable(kPin, PIN_IRQ_DISABLE);
  HAL_PIN_Set_Analog(PAD_PA00 + kPin, 1);
  rt_adc_enable(reinterpret_cast<rt_adc_device_t>(g_adc), kChannel);
  HAL_Delay_us(kPadSettleUs);
  const rt_err_t r = rt_device_control(g_adc, RT_ADC_CMD_READ, &arg);
  rt_adc_disable(reinterpret_cast<rt_adc_device_t>(g_adc), kChannel);
  padDigital();
  rt_pin_irq_enable(kPin, PIN_IRQ_ENABLE);
  if (r != RT_EOK) {
    ++g_adcErrors;
    return 0;
  }
  return arg.value / 10;  // 0.1 mV -> mV
}

struct Io {
  bool level() {
    if (g_sim.active) {
      uint32_t mv = 0;
      return simLevelAt(os::now_ms(), mv);
    }
    return rt_pin_read(kPin) == PIN_HIGH;
  }
  // Two reads, the higher one: the error seen on this board is one-sided (low, settling).
  uint32_t millivolts() {
    uint32_t v;
    if (g_sim.active) {
      simLevelAt(os::now_ms(), v);
    } else {
      const uint32_t a = readOnce(), b = readOnce();
      v = a > b ? a : b;
    }
    g_lastMv = v;
    return v;
  }
};

volatile uint32_t g_realKeyEvents = 0;  // decoded from the physical line (not a simulation)

struct Out {
  void key(uint8_t bit, bool pressed, uint32_t t, uint32_t mv, const char* why) {
    if (!g_sim.active) ++g_realKeyEvents;
    Event e;
    e.tMs = t;
    e.kind = Kind::Key;
    e.action = pressed ? Action::Press : Action::Release;
    e.code = bit == ladder::kPower ? BTN_POWER : bit == ladder::kUp ? BTN_UP : BTN_DOWN;
    push(e);
    const bool sim = g_sim.active;
    g_log[g_logN % (sizeof(g_log) / sizeof(g_log[0]))] = Trace{t, mv, bit, pressed, sim, why};
    ++g_logN;
    rt_kprintf("BOBO_KEY %s %s t=%lu mv=%lu why=%s%s\n", bit == ladder::kPower ? "power" : bit == ladder::kUp ? "up" : "down",
               pressed ? "press" : "release", static_cast<unsigned long>(t), static_cast<unsigned long>(mv), why,
               sim ? " sim" : "");
  }
};

void thread(void*) {
  Io io;
  Out out;
  for (;;) {
    const uint32_t now = os::now_ms();
    const uint32_t due = g_dec.due();
    rt_int32_t ticks = RT_WAITING_FOREVER;
    if (due != ladder::kNever) {
      const int32_t ms = static_cast<int32_t>(due - now);
      ticks = ms <= 0 ? 0 : static_cast<rt_int32_t>(rt_tick_from_millisecond(ms));
    }
    if (rt_sem_take(&g_sem, ticks) == RT_EOK) {
      while (rt_sem_trytake(&g_sem) == RT_EOK) {
      }
      g_dec.onEdge(os::now_ms());
    }
    g_dec.tick(os::now_ms(), io, out);
    if (g_sim.active && g_dec.idle() && os::now_ms() - g_sim.start >= g_sim.holdMs) g_sim.active = false;
  }
}

bool begin() {
  g_adc = rt_device_find("bat1");
  if (!g_adc) {
    BOBO_LOGE(kTag, "adc \"bat1\" missing: keys off");
    return false;
  }
  if (rt_sem_init(&g_sem, "bobo_key", 0, RT_IPC_FLAG_FIFO) != RT_EOK) return false;
  padDigital();
  rt_pin_mode(kPin, PIN_MODE_INPUT);
  if (rt_pin_attach_irq(kPin, PIN_IRQ_MODE_RISING_FALLING, isr, nullptr) != RT_EOK) {
    BOBO_LOGE(kTag, "PA%d irq attach failed: keys off", kPin);
    return false;
  }
  rt_thread_t th = rt_thread_create("bobo_key", thread, nullptr, 3072, RT_THREAD_PRIORITY_HIGH + 1, 5);
  if (!th || rt_thread_startup(th) != RT_EOK) return false;
  g_ready = true;
  rt_pin_irq_enable(kPin, PIN_IRQ_ENABLE);
  if (rt_pin_read(kPin) == PIN_HIGH) rt_sem_release(&g_sem);  // a key already down at start
  return true;
}

}  // namespace keys

bool recv(Event& e, uint32_t waitMs) {
  return g_queue && os::queue_recv(g_queue, &e, waitMs == kForever ? os::kForever : os::ms(waitMs));
}

}  // namespace

bool begin() {
  if (g_queue) return true;
  g_queue = os::queue_create(48, sizeof(Event));
  g_touchReady = os::sem_create_binary();
  if (!g_queue || !g_touchReady) return false;
  g_touch = rt_device_find("touch");
  if (g_touch && rt_device_open(g_touch, RT_DEVICE_OFLAG_RDONLY) == RT_EOK) {
    rt_device_set_rx_indicate(g_touch, touchIndicate);
    // FreeRTOS-scale priority 12: above the UI loop (main thread) and the light-app task.
    const os::TaskSpec spec{"bobo_tp", 2048, 12, os::Core::Any};
    os::spawn(spec, touchTask, nullptr);
  } else {
    g_touch = nullptr;
    BOBO_LOGW(kTag, "no touch device");
  }
  g_keys = keys::begin();
  EventFrame::Config c;
  c.caps = caps();
  c.touch = g_pump.touch.config();
  // The board's key roles (feature/port 4cf34755 / 14458579, the board default, <bobo/input_frame.h>): KEY1
  // (BTN_POWER) = Confirm/Power shared (short = lock/wake while shortPwrBtn is Sleep, set by bobo_app_sifli.cpp),
  // KEY2 (BTN_UP) = Up, held 500 ms = BTN_CONFIRM (the AI-key router's hold: voice capsule), KEY3 = Down;
  // Confirm also from a touch tap.
  g_frame.configure(boardKeyMapSifliGyd7n6(c));
  BOBO_LOGI(kTag, "input ready: touch %s, keys %s (ladder decoder on PA%d, ADC ch %lu)", g_touch ? "yes" : "no",
            g_keys ? "yes" : "no", keys::kPin, static_cast<unsigned long>(keys::kChannel));
  return true;
}

bool poll(Event& e, uint32_t waitMs) {
  if (g_claim) g_frame.suppressTouchContact();  // the claimed contact stays hidden from pages until it is over
  const bool got = g_pump.poll(e, waitMs, recv, [] { return os::now_ms(); });
  if (got && e.kind == Kind::Touch && !(e.flags & kDerived)) {
    if (e.action == Action::Down) g_claim = false;  // a new contact: nobody owns it yet
    if (g_touchObserver) g_touchObserver(e);
  }
  if (got && g_trace && !(e.flags & kDerived) && e.action != Action::Move)
    rt_kprintf("BOBO_INPUT kind=%u action=%u code=%u x=%d y=%d t=%lu polled=%lu\n", static_cast<unsigned>(e.kind),
               static_cast<unsigned>(e.action), e.code, e.x, e.y, static_cast<unsigned long>(e.tMs),
               static_cast<unsigned long>(os::now_ms()));
  return got;
}

bool post(const Event& event) {
  if (!g_queue) return false;
  Event e = event;
  e.flags = static_cast<uint8_t>(e.flags | kInjected);
  if (!e.tMs) e.tMs = os::now_ms();
  return os::queue_send(g_queue, &e, os::ms(100));
}

void setKeyPolicy(uint8_t key, KeyPolicy policy) { g_pump.keys.setPolicy(key, policy); }
KeyPolicy keyPolicy(uint8_t key) { return g_pump.keys.policy(key); }

uint32_t nextSampleMs() {
  const uint32_t a = g_frame.nextSampleMs(), b = g_pump.nextDueMs(os::now_ms());
  return a < b ? a : b;
}

Caps caps() {
  Caps c;
  c.keys = g_keys ? static_cast<uint8_t>((1u << BTN_POWER) | (1u << BTN_UP) | (1u << BTN_DOWN)) : 0;
  c.touch = g_touch != nullptr;
  c.multiTouch = false;
  c.homeKey = false;
  c.edgeSideButtons = false;
  c.usbDetect = false;  // VBUS detect (PA6) is not wired into events yet (step 6, power)
  c.lid = false;
  c.events = true;
  c.touchWidth = static_cast<uint16_t>(kNativeW);
  c.touchHeight = static_cast<uint16_t>(kNativeH);
  return c;
}

void setTrace(bool on) { g_trace = on; }

void setTouchObserver(TouchObserver f) { g_touchObserver = f; }

void claimTouchContact() {
  if (!g_claim) ++g_claims;
  g_claim = true;
  g_frame.suppressTouchContact();
}

void kickKeys() {
  if (keys::g_ready) rt_sem_release(&keys::g_sem);
}

uint8_t keysHeld() { return keys::g_dec.held(); }

bool simulateLine(uint32_t holdMs, const uint32_t* mv, const uint32_t* fromMs, int n) {
  if (!keys::g_ready || keys::g_sim.active || !keys::g_dec.idle() || n < 1) return false;
  keys::g_sim.holdMs = holdMs;
  keys::g_sim.n = 0;
  for (int i = 0; i < n && i < 4; ++i) keys::g_sim.steps[keys::g_sim.n++] = keys::SimStep{fromMs ? fromMs[i] : 0, mv[i]};
  keys::g_sim.start = os::now_ms();
  keys::g_sim.active = true;
  kickKeys();
  return true;
}

bool simulateKey(uint32_t mv, uint32_t holdMs) { return simulateLine(holdMs, &mv, nullptr, 1); }

bool keyLineIdle() { return !keys::g_sim.active && keys::g_dec.idle(); }

uint32_t realInputCount() { return keys::g_realKeyEvents + g_touchDowns; }

}  // namespace bobo::input::sifli

// ---- console ------------------------------------------------------------------------------------------------------
// bobo_keys            decoder state, counters, the last decoded key events (mV, why)
// bobo_keys adc [n]    n reads of the key line now (idle: ~0 mV)
// bobo_keys sim <hold_ms> <mv>[@<from_ms>] ...   the decoder reads this scripted line instead of the ADC (the events
//                      go the real way: queue -> frame -> power key / pages); e.g. U9: bobo_keys sim 150 2804
static void bobo_keys(int argc, char** argv) {
  namespace k = bobo::input::sifli::keys;
  namespace in = bobo::input;
  const char* c = argc > 1 ? argv[1] : "stat";
  if (!strcmp(c, "adc")) {
    const int n = argc > 2 ? atoi(argv[2]) : 1;
    for (int i = 0; i < n && i < 50; ++i) {
      const uint32_t mv = k::readOnce();
      rt_kprintf("BOBO_KEYS adc %lu mV class=%s level=%d\n", static_cast<unsigned long>(mv),
                 bobo::input::sifli::ladder::className(bobo::input::sifli::ladder::classify(k::g_dec.config(), mv)),
                 rt_pin_read(k::kPin) == PIN_HIGH ? 1 : 0);
      rt_thread_mdelay(20);
    }
    return;
  }
  if (!strcmp(c, "sim") && argc > 3) {
    uint32_t mv[4] = {}, from[4] = {};
    int n = 0;
    for (int i = 3; i < argc && n < 4; ++i, ++n) {
      char* at = nullptr;
      mv[n] = static_cast<uint32_t>(strtoul(argv[i], &at, 10));
      from[n] = (at && *at == '@') ? static_cast<uint32_t>(strtoul(at + 1, nullptr, 10)) : 0;
    }
    const uint32_t hold = static_cast<uint32_t>(strtoul(argv[2], nullptr, 10));
    if (!bobo::input::sifli::simulateLine(hold, mv, from, n)) {
      rt_kprintf("BOBO_KEYS sim refused: the line is busy\n");
      return;
    }
    rt_kprintf("BOBO_KEYS sim hold=%lu ms first=%lu mV steps=%d\n", static_cast<unsigned long>(hold),
               static_cast<unsigned long>(mv[0]), n);
    return;
  }
  rt_kprintf("BOBO_KEYS ready=%d held=0x%x edges=%lu reads=%lu drops=%lu adc_errors=%lu last_mv=%lu level=%d frame: "
             "power=%d up=%d down=%d\n",
             k::g_ready ? 1 : 0, k::g_dec.held(), static_cast<unsigned long>(k::g_dec.edges()),
             static_cast<unsigned long>(k::g_dec.reads()), static_cast<unsigned long>(k::g_dec.drops()),
             static_cast<unsigned long>(k::g_adcErrors), static_cast<unsigned long>(k::g_lastMv),
             rt_pin_read(k::kPin) == PIN_HIGH ? 1 : 0, in::isPressed(in::BTN_POWER) ? 1 : 0,
             in::isPressed(in::BTN_UP) ? 1 : 0, in::isPressed(in::BTN_DOWN) ? 1 : 0);
  const uint32_t n = k::g_logN, cap = sizeof(k::g_log) / sizeof(k::g_log[0]);
  for (uint32_t i = n > cap ? n - cap : 0; i < n; ++i) {
    const auto& t = k::g_log[i % cap];
    rt_kprintf("BOBO_KEYS  t=%lu %s %s mv=%lu why=%s%s\n", static_cast<unsigned long>(t.t),
               t.bit == bobo::input::sifli::ladder::kPower ? "power" : t.bit == bobo::input::sifli::ladder::kUp ? "up" : "down",
               t.pressed ? "press" : "release", static_cast<unsigned long>(t.mv), t.why, t.sim ? " sim" : "");
  }
}
MSH_CMD_EXPORT(bobo_keys, key line decoder: bobo_keys [stat] | adc [n] | sim <hold_ms> <mv>[@<from_ms>] ...);
