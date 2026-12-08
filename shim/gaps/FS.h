// bobo-sifli SF-GAPS: the declarations of arduino-esp32's FS.h that arduino-esp32's WebServer names (serveStatic,
// StaticRequestHandler, the ETag callback). BoBo never serves a directory through serveStatic (its pages are
// compiled-in, its files go through bobo::storage in CrossPointWebServer*.cpp / WebDAVHandler.cpp), so there is no
// filesystem behind this FS: open() returns a closed File, exists() is false - a serveStatic() route would answer
// 404, which is what it answers on ESP32 for a missing file. Global FS / File names as arduino-esp32 exports them.
#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>

#include "Stream.h"
#include "WString.h"
#include "pgmspace.h"

namespace fs {

enum SeekMode { SeekSet = 0, SeekCur = 1, SeekEnd = 2 };

class File : public Stream {
 public:
  File() = default;
  size_t write(uint8_t) override { return 0; }
  size_t write(const uint8_t*, size_t) override { return 0; }
  using Print::write;
  int available() override { return 0; }
  int read() override { return -1; }
  size_t read(uint8_t*, size_t) { return 0; }
  int peek() override { return -1; }
  void flush() override {}
  bool seek(uint32_t, SeekMode = SeekSet) { return false; }
  size_t position() const { return 0; }
  size_t size() const { return 0; }
  void close() {}
  operator bool() const { return false; }
  time_t getLastWrite() { return 0; }
  const char* path() const { return ""; }
  const char* name() const { return ""; }
  bool isDirectory() { return false; }
  File openNextFile(const char* = "r") { return File(); }
  void rewindDirectory() {}
};

class FS {
 public:
  virtual ~FS() = default;
  virtual File open(const char*, const char* = "r", const bool = false) { return File(); }
  File open(const String& path, const char* mode = "r", const bool create = false) {
    return open(path.c_str(), mode, create);
  }
  virtual bool exists(const char*) { return false; }
  bool exists(const String& path) { return exists(path.c_str()); }
};

}  // namespace fs

using fs::File;
using fs::FS;
using fs::SeekMode;
