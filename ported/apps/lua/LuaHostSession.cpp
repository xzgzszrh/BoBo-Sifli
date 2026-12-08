// PORTED for bobo-sifli (M2, 2026-11-21).
// Original: src/activities/apps/LuaAppActivity.cpp (LuaSession), BoBoOS
// feature/26-appcore @ 19729489. See LuaHostSession.h for what changed. The
// session/task/arena/commit flow and the limits are the original's:
// one light-app task (48 KiB stack in PSRAM) runs sessions in turn, the VM heap
// is a private 1 MiB + 192 KiB arena in PSRAM, a ghost-clearing (half) refresh
// follows 30 fast ones, files are written through a temp file + replace.
#include "LuaHostSession.h"

#include <bobo/fs.h>
#include <bobo/log.h>
#include <bobo/time.h>

#include <cstdio>
#include <cstring>
#include <ctime>

namespace apps::lua {
namespace {

constexpr const char* kTag = "LUA";
constexpr uint32_t kStackBytes = 48 * 1024;               // PSRAM: deep parser nesting never reaches internal RAM
constexpr size_t kArenaBytes = 1024 * 1024 + 192 * 1024;  // 1 MiB VM cap + allocator overhead
constexpr int kFastPerHalf = 30;  // host ghost cleanup: a HALF refresh after this many FAST ones

// The one task light apps run on: created on the first launch and kept (its
// stack in PSRAM, its control block on the heap), so no task is ever deleted
// while it might still be running a script.
bobo::os::QueueHandle g_sessions = nullptr;

// app.json: "runtime" must be "lua"; "permissions" names (strings or {"name": ...}).
bool manifestRuntimeIsLua(const std::string& json) {
  const size_t k = json.find("\"runtime\"");
  if (k == std::string::npos) return false;
  const size_t q = json.find('"', json.find(':', k) + 1);
  return q != std::string::npos && json.compare(q, 5, "\"lua\"") == 0;
}

uint32_t manifestPermissions(const std::string& json) {
  uint32_t perms = 0;
  const size_t k = json.find("\"permissions\"");
  if (k == std::string::npos) return 0;
  const size_t open = json.find('[', k), close = json.find(']', k);
  if (open == std::string::npos || close == std::string::npos || close < open) return 0;
  size_t i = open;
  while (i < close) {
    const size_t a = json.find('"', i);
    if (a == std::string::npos || a >= close) break;
    const size_t b = json.find('"', a + 1);
    if (b == std::string::npos || b > close) break;
    const std::string word = json.substr(a + 1, b - a - 1);
    perms |= bobolua::permissionBit(word.c_str());
    i = b + 1;
  }
  return perms;
}

const char* eventName(const bobolua::Event& e) {
  using T = bobolua::Event::Type;
  switch (e.type) {
    case T::Key:
      return e.longPress ? "key-long" : "key";
    case T::Tap:
      return "tap";
    case T::LongTap:
      return "long-tap";
    case T::Swipe:
      return "swipe";
    case T::Redraw:
      return "redraw";
    case T::Resume:
      return "resume";
    case T::Suspend:
      return "suspend";
    default:
      return "event";
  }
}

}  // namespace

LuaHostSession::LuaHostSession(bobolua::Canvas& canvas, DisplaySink& sink)
    : canvas_(canvas), sink_(sink), vm_(*this, canvas) {}

LuaHostSession::~LuaHostSession() {
  if (source_) bobo::mem::free(source_);
  if (events_) bobo::os::queue_destroy(events_);
}

bool LuaHostSession::begin(const AppSource& app, const char* locale, std::string& error) {
  if (!manifestRuntimeIsLua(app.appJson)) {
    error = "app.json: runtime is not lua";
    return false;
  }
  if (!app.source || app.sourceLen == 0 || app.sourceLen > bobolua::kMaxSourceBytes) {
    error = "main.lua: 1..65536 bytes";
    return false;
  }
  manifest_.id = app.id;
  manifest_.permissions = manifestPermissions(app.appJson);
  manifest_.dataDir = app.dataDir.empty() ? "(ram)" : app.dataDir;
  dataDir_ = app.dataDir;
  locale_ = locale ? locale : "zh_CN";
  source_ = static_cast<char*>(bobo::mem::alloc(app.sourceLen, bobo::mem::Psram));
  if (source_) memcpy(source_, app.source, app.sourceLen);
  sourceLen_ = app.sourceLen;
  events_ = bobo::os::queue_create(16, sizeof(bobolua::Event));
  if (!source_ || !events_ || !arena_.create(kArenaBytes, bobo::mem::Psram, "lua_vm")) {
    BOBO_LOGE(kTag, "%s: no memory (source %p, arena %d)", app.id.c_str(), source_, arena_.ok());
    error = "no memory";
    return false;
  }
  if (!g_sessions) {
    g_sessions = bobo::os::queue_create(1, sizeof(LuaHostSession*));
    auto* stack = static_cast<bobo::os::StackWord*>(bobo::mem::alloc(kStackBytes, bobo::mem::Psram));
    auto* tcb = static_cast<bobo::os::StaticTask*>(bobo::mem::alloc(sizeof(bobo::os::StaticTask), bobo::mem::Internal));
    // Same spec as the original: priority 1 (a background worker), the app core.
    const bobo::os::TaskSpec spec{"lua_app", kStackBytes, 1, bobo::os::Core::App};
    if (!g_sessions || !stack || !tcb || !bobo::os::spawn_static(spec, taskMain, nullptr, stack, tcb)) {
      BOBO_LOGE(kTag, "light-app task could not start");
      error = "task";
      return false;
    }
  }
  LuaHostSession* self = this;
  if (!bobo::os::queue_send(g_sessions, &self, bobo::os::kNoWait)) {  // the previous session is still finishing
    error = "busy";
    return false;
  }
  const auto ps = bobo::mem::stats(bobo::mem::Psram);
  BOBO_LOGI(kTag, "%s: %u B source, perms 0x%x, data %s, arena %u B, PSRAM free %u", app.id.c_str(),
            static_cast<unsigned>(sourceLen_), static_cast<unsigned>(manifest_.permissions),
            manifest_.dataDir.c_str(), static_cast<unsigned>(arena_.capacity()), static_cast<unsigned>(ps.free));
  return true;
}

void LuaHostSession::post(const bobolua::Event& e) {
  if (events_) bobo::os::queue_send(events_, &e, bobo::os::kNoWait);
}

void LuaHostSession::askExit() {
  exit_.store(true);
  post(bobolua::Event{});  // wake the task
}

void LuaHostSession::taskMain(void*) {
  for (;;) {
    LuaHostSession* s = nullptr;
    if (bobo::os::queue_recv(g_sessions, &s, bobo::os::kForever) && s) s->run();
  }
}

void LuaHostSession::timedDispatch(const bobolua::Event& ev, const char* what) {
  commits_ = 0;
  commitUs_ = 0;
  const uint64_t t0 = bobo::os::now_us();
  if (what)
    vm_.dispatch(ev);
  else
    vm_.runTimers();
  const uint32_t totalMs = static_cast<uint32_t>((bobo::os::now_us() - t0) / 1000u);
  if (onCallback && commits_) {
    CallbackTiming t;
    t.seq = ++seq_;
    t.what = what ? what : "timer";
    t.totalMs = totalMs;
    t.commits = commits_;
    t.commitMs = commitUs_ / 1000u;
    t.instructions = vm_.stats().lastInstructions;
    onCallback(t, onCallbackCtx);
  }
}

void LuaHostSession::run() {
  {
    const uint64_t t0 = bobo::os::now_us();
    commits_ = 0;
    commitUs_ = 0;
    vm_.start(manifest_, source_, sourceLen_);
    const uint32_t ms = static_cast<uint32_t>((bobo::os::now_us() - t0) / 1000u);
    if (onCallback) {
      CallbackTiming t;
      t.seq = ++seq_;
      t.what = "start";
      t.totalMs = ms;
      t.commits = commits_;
      t.commitMs = commitUs_ / 1000u;
      t.instructions = vm_.stats().lastInstructions;
      onCallback(t, onCallbackCtx);
    }
  }
  bobo::mem::free(source_);
  source_ = nullptr;
  while (vm_.running() && !exit_.load()) {
    const int32_t wait = vm_.nextTimerMs();
    bobolua::Event ev;
    // No timer: sleep until input (askExit() posts a wake-up event too). A
    // chain of after(0) slices still gives the idle task a tick between slices.
    if (wait == 0) bobo::os::sleep_ms(1);
    const bobo::os::Ticks ticks = wait < 0 ? bobo::os::kForever : bobo::os::ms(static_cast<uint32_t>(wait));
    if (bobo::os::queue_recv(events_, &ev, ticks) && !exit_.load()) timedDispatch(ev, eventName(ev));
    if (vm_.running() && !exit_.load() && vm_.nextTimerMs() == 0) timedDispatch(ev, nullptr);
  }
  const bool hostExit = vm_.running();
  if (hostExit) vm_.stop();  // leaving: stop() gets its chance to save
  const bobolua::Stats st = vm_.stats();
  const bobolua::Vm::ErrorKind kind = vm_.errorKind();
  snprintf(errorText_, sizeof(errorText_), "%s", vm_.error());
  result_ = kind != bobolua::Vm::ErrorKind::None ? Result::Failed : Result::Exited;
  BOBO_LOGI(kTag, "%s: ended (%s), %u callbacks, max %u instr / %u ms, heap peak %u B of %u", manifest_.id.c_str(),
            result_ == Result::Failed ? errorText_ : hostExit ? "host exit" : "app exit", st.callbacks,
            st.maxInstructions, st.maxMs, static_cast<unsigned>(st.heapPeak), static_cast<unsigned>(st.heapLimit));
  arena_.destroy();
  state_.store(kDone);  // the owner may delete the session from here on
}

void LuaHostSession::commit(const bobolua::Rect*, int, const bobolua::Refresh mode) {
  bool half = mode == bobolua::Refresh::Half || fullPending_ || ++fastSinceHalf_ >= kFastPerHalf;
  if (half) {
    fullPending_ = false;
    fastSinceHalf_ = 0;
  }
  const uint64_t t0 = bobo::os::now_us();
  sink_.commit(half);
  commitUs_ += static_cast<uint32_t>(bobo::os::now_us() - t0);
  ++commits_;
}

bool LuaHostSession::utcSeconds(int64_t& out) { return bobo::time::utcSeconds(out); }

// As the original: the local zone of libc (BoBo sets a POSIX TZ rule; bobo-sifli leaves libc at UTC).
int32_t LuaHostSession::tzOffsetSeconds() {
  const time_t now = ::time(nullptr);
  struct tm local {};
  struct tm utc {};
  localtime_r(&now, &local);
  gmtime_r(&now, &utc);
  int days = local.tm_yday - utc.tm_yday;
  if (local.tm_year != utc.tm_year) days = local.tm_year > utc.tm_year ? 1 : -1;
  return ((days * 24 + local.tm_hour - utc.tm_hour) * 60 + local.tm_min - utc.tm_min) * 60 + local.tm_sec - utc.tm_sec;
}

void LuaHostSession::log(const char* line) { BOBO_LOGI(kTag, "%s", line); }

bobolua::System::FileResult LuaHostSession::readFile(const char* name, char* buf, const size_t cap, size_t& len) {
  len = 0;
  if (dataDir_.empty()) {
    for (const auto& f : ramFiles_)
      if (f.name == name) {
        if (f.data.size() > cap) return FileResult::Error;
        memcpy(buf, f.data.data(), f.data.size());
        len = f.data.size();
        return FileResult::Ok;
      }
    return FileResult::Missing;
  }
  using bobo::fs::ReadResult;
  switch (bobo::fs::readAll(bobo::fs::Volume::Sd, path(name).c_str(), buf, cap, len)) {
    case ReadResult::Ok:
      return FileResult::Ok;
    case ReadResult::Missing:
      return FileResult::Missing;
    default:
      return FileResult::Error;
  }
}

bool LuaHostSession::writeFile(const char* name, const char* data, const size_t len) {
  if (dataDir_.empty()) {
    RamFile* slot = nullptr;
    for (auto& f : ramFiles_)
      if (f.name == name || (!slot && f.name.empty())) slot = &f;
    if (!slot) return false;
    slot->name = name;
    slot->data.assign(data, len);
    return true;
  }
  if (!bobo::fs::makeDirs(bobo::fs::Volume::Sd, dataDir_.c_str())) return false;
  return bobo::fs::writeAll(bobo::fs::Volume::Sd, path(name).c_str(), data, len);
}

}  // namespace apps::lua
