// PORTED for bobo-sifli (M2, 2026-11-21).
// Original: src/activities/apps/LuaAppActivity.cpp (class LuaSession, the
// bobolua::System of the boards), BoBoOS feature/26-appcore @ 19729489.
// Change: every platform call goes through bobo-hal (feature/26-hal bobo/os.h mem.h log.h
// time.h @ 5754660c + the bobo-sifli proposals fs.h arena.h sys.h) instead of FreeRTOS / heap_caps / esp_random / HalStorage, and
// the Activity / GfxRenderer / ArduinoJson / I18n / BoBoCloud ties are cut:
// the session gets its app folder, data folder, locale and a display sink from
// the embedding (on SiFli: src/app_shell.cpp). The ESP32 side can adopt this
// file once bobo-hal's ESP32 backend exists (port steps 1-2), keeping
// LuaAppActivity as the screen around it.
#pragma once

#include <BoboLua.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

#include <bobo/arena.h>
#include <bobo/mem.h>
#include <bobo/os.h>
#include <bobo/sys.h>

namespace apps::lua {

// Where a session's pixels go (the screen owner implements it).
class DisplaySink {
 public:
  virtual ~DisplaySink() = default;
  // Shows what the canvas drew since the last commit. half = ghost-clearing pass.
  virtual void commit(bool half) = 0;
};

// Where the app's files live.
struct AppSource {
  std::string id;
  std::string appJson;  // contents of app.json
  const char* source = nullptr;  // main.lua (copied into PSRAM by begin())
  size_t sourceLen = 0;
  // Private data folder on the TF card ("" = keep the app's files in RAM only).
  std::string dataDir;
};

struct CallbackTiming {
  uint32_t seq = 0;
  const char* what = "";
  uint32_t totalMs = 0;   // the whole callback, commits included
  uint32_t commits = 0;
  uint32_t commitMs = 0;  // time spent inside commit() (panel refresh)
  uint32_t instructions = 0;
};

class LuaHostSession final : public bobolua::System {
 public:
  enum class Result : uint8_t { Running, Exited, Failed };

  LuaHostSession(bobolua::Canvas& canvas, DisplaySink& sink);
  ~LuaHostSession() override;

  // Reads the manifest, reserves memory and starts the app's task.
  bool begin(const AppSource& app, const char* locale, std::string& error);
  void post(const bobolua::Event& e);
  void askExit();
  bool done() const { return state_.load() != kRunning; }
  Result result() const { return result_; }
  const char* errorText() const { return errorText_; }
  const char* id() const { return manifest_.id.c_str(); }
  // Called by the session (its task) after each callback: per-frame timing.
  void (*onCallback)(const CallbackTiming&, void* ctx) = nullptr;
  void* onCallbackCtx = nullptr;

  // --- bobolua::System (all on the light-app task) ---
  void* heapRealloc(void* ptr, size_t bytes) override { return arena_.realloc(ptr, bytes); }
  void heapFree(void* ptr) override { arena_.free(ptr); }
  void commit(const bobolua::Rect* rects, int count, bobolua::Refresh mode) override;
  void requestFullRefresh() override { fullPending_ = true; }
  uint32_t monotonicMs() override { return bobo::os::now_ms(); }
  bool utcSeconds(int64_t& out) override;
  int32_t tzOffsetSeconds() override;
  uint64_t entropy64() override { return bobo::sys::random64() ^ (bobo::os::now_us() << 17); }
  const char* locale() override { return locale_; }
  void log(const char* line) override;
  FileResult readFile(const char* name, char* buf, size_t cap, size_t& len) override;
  bool writeFile(const char* name, const char* data, size_t len) override;
  void requestExit() override { exit_.store(true); }
  bool exitRequested() override { return exit_.load(); }

 private:
  enum : int { kRunning = 0, kDone = 1 };
  static void taskMain(void*);
  void run();
  void timedDispatch(const bobolua::Event& ev, const char* what);
  std::string path(const char* name) const { return dataDir_ + "/" + name; }

  bobolua::Canvas& canvas_;
  DisplaySink& sink_;
  bobolua::Vm vm_;
  bobolua::Manifest manifest_;
  const char* locale_ = "zh_CN";
  std::string dataDir_;
  char* source_ = nullptr;
  size_t sourceLen_ = 0;
  bobo::mem::Arena arena_;
  bobo::os::QueueHandle events_ = nullptr;
  std::atomic<bool> exit_{false};
  std::atomic<int> state_{kRunning};
  bool fullPending_ = false;
  int fastSinceHalf_ = 0;
  Result result_ = Result::Running;
  char errorText_[192] = {};
  // RAM store when there is no data folder: name -> contents (kv.txt etc.).
  struct RamFile {
    std::string name, data;
  };
  RamFile ramFiles_[4];
  // Per-callback accounting.
  uint32_t seq_ = 0, commits_ = 0, commitUs_ = 0;
};

}  // namespace apps::lua
