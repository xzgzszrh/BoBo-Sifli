// bobo-hal SiFli backend for <bobo/storage.h> (feature/port @ 37112a53 interface, step 4): RT-Thread DFS.
// Card = the TF card (SDMMC2, ELM FAT) mounted on "/sd" (SF-M6; card paths stay card-rooted, the backend puts
// "/sd" in front); Internal = the LittleFS on the 128 KiB "settings" partition mounted on "/" (paths used as
// they are, never into /sd). Functions are one-line forwarders to hal/sifli/storage_backend.cpp; File is a
// small class over a DFS file descriptor / DIR*. Thread safety as the contract says: one recursive lock
// (rt_mutex) around every call and File member except size()/fileSize()/isDirectory()/isOpen(), and the
// holder yields after its outermost unlock when the lock went to a waiting task.
// SF-M6: File is an Arduino Stream (final; ESP32's HalFile is one too) and the Arduino-typed members (readFile ->
// String, writeFile(String), readFileToStream(Print&), listFiles) exist, over bobo-sifli's String/Print/Stream
// (shim/m6) - the shared sources still pass File to ArduinoJson and write Strings until step 7.
// Calls on a File object are direct (final class): the vtable only serves Print&/Stream& users.
#pragma once

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <Stream.h>
#include <WString.h>

namespace bobo::storage {

using OpenFlags = int;  // the POSIX O_* of <fcntl.h>, untranslated
enum class UsbDriveState : uint8_t { Unsupported, WaitingForHost, Connected, Ejected, Disconnected, IoError };
using ChangeFilter = bool (*)(const char* path);

class File final : public Stream {
 public:
  File() = default;
  ~File() { close(); }
  File(File&& o) noexcept { take(o); }
  File& operator=(File&& o) noexcept {
    if (this != &o) {
      close();
      take(o);
    }
    return *this;
  }
  File(const File&) = delete;
  File& operator=(const File&) = delete;

  explicit operator bool() const { return isOpen(); }
  bool isOpen() const { return fd_ >= 0 || dir_ != nullptr; }
  int read(void* buf, size_t n);
  int read() override;
  int peek() override;
  using Stream::readBytes;
  size_t readBytes(char* buf, size_t n) override {
    const int r = read(buf, n);
    return r > 0 ? static_cast<size_t>(r) : 0;
  }
  size_t write(const void* buf, size_t n);
  size_t write(const uint8_t* buf, size_t n) override { return write(static_cast<const void*>(buf), n); }
  size_t write(uint8_t b) override { return write(&b, 1); }
  size_t write(const char* s) { return Print::write(s); }
  size_t write(const char* s, size_t n) { return write(static_cast<const void*>(s), n); }
  void flush() override;
  bool close();
  size_t size() const { return static_cast<size_t>(size_); }
  size_t fileSize() const { return static_cast<size_t>(size_); }
  uint64_t fileSize64() const { return size_; }
  size_t position() const;
  int available() const;
  int available() override { return static_cast<const File*>(this)->available(); }
  bool seek(size_t pos) { return seek64(pos); }
  bool seek64(uint64_t pos);
  bool seekSet(size_t pos) { return seek64(pos); }
  bool seekCur(int64_t delta);
  bool truncate(uint64_t length);
  size_t getName(char* name, size_t len);
  uint32_t modificationTime();
  bool rename(const char* newPath);
  bool isDirectory() const { return dir_ != nullptr; }
  File openNextFile();
  void rewindDirectory();

  // Backend use (storage_backend.cpp).
  static File openPath(Volume v, const char* path, OpenFlags flags);  // volume path
  static File openDfs(const char* dfsPath, OpenFlags flags);           // full DFS path

 private:
  void take(File& o);
  int fd_ = -1;
  void* dir_ = nullptr;  // DIR*
  // SF-USERFIX (U18): a directory's position = entries read since it was opened / rewound (SdFat's directory
  // position/seekSet, which BoBo阅读's library walk uses to resume a folder it closed to walk a subfolder).
  uint32_t dirIndex_ = 0;
  uint64_t size_ = 0;
  bool written_ = false;
  char path_[256] = {};  // full DFS path ("/sd/...")
};

namespace sifli {
bool begin();
bool ready();
bool mounted(Volume v);
uint64_t freeBytes();
uint32_t cardSectors();
bool format(uint32_t expectSectors, uint32_t* sectors);
bool exists(Volume v, const char* path);
bool mkdir(Volume v, const char* path, bool parents);
bool remove(Volume v, const char* path);
bool rename(Volume v, const char* from, const char* to);
bool replaceFile(const char* tmpPath, const char* path);
bool rmdir(Volume v, const char* path);
bool removeDir(const char* path);
bool readFileToString(const char* moduleName, const std::string& path, size_t cap, std::string& out);
size_t readFileToBuffer(const char* path, char* buffer, size_t bufferSize, size_t maxBytes);
uint32_t changeCount();
void setChangeFilter(ChangeFilter filter);
bool openFor(const char* moduleName, const char* path, File& file, bool write);
String readFile(const char* path);
bool writeFile(const char* path, const String& content);
bool readFileToStream(const char* path, Print& out, size_t chunkSize);
std::vector<String> listFiles(const char* path, int maxFiles);
// SF-BTUSB: the USB drive (hal/sifli/usb_drive_backend.cpp) and the two storage_backend.cpp helpers it uses.
bool usbDriveBegin();
bool usbDriveDisconnectHost();
void usbDriveEnd();
UsbDriveState usbDriveState();
bool usbDriveHostSuspended();
void usbDrivePrintStats();
void withCardLock(void (*fn)(void*), void* ctx);  // fn under the storage lock
void noteCardReplaced();                          // a change the filter cannot see (the host had the card)
}  // namespace sifli

// ---- the card -----------------------------------------------------------------------------------------
BOBO_INLINE bool begin() { return sifli::begin(); }
BOBO_INLINE bool ready() { return sifli::ready(); }
BOBO_INLINE void prepareForDeepSleep() {}
BOBO_INLINE uint64_t freeBytes() { return sifli::freeBytes(); }
BOBO_INLINE uint32_t cardSectors() { return sifli::cardSectors(); }
// The progress sink is Arduino Print on ESP32; callers pass nullptr (FactoryReset), so any pointer goes.
BOBO_INLINE bool format(uint32_t expectSectors, const void* /*progress*/, uint32_t* sectors = nullptr) {
  return sifli::format(expectSectors, sectors);
}

// ---- files and directories ----------------------------------------------------------------------------
BOBO_INLINE File open(const char* path, const OpenFlags flags = O_RDONLY) {
  return File::openPath(Volume::Card, path, flags);
}
BOBO_INLINE bool openFileForRead(const char* moduleName, const char* path, File& file) {
  return sifli::openFor(moduleName, path, file, false);
}
BOBO_INLINE bool openFileForRead(const char* moduleName, const std::string& path, File& file) {
  return sifli::openFor(moduleName, path.c_str(), file, false);
}
BOBO_INLINE bool openFileForWrite(const char* moduleName, const char* path, File& file) {
  return sifli::openFor(moduleName, path, file, true);
}
BOBO_INLINE bool openFileForWrite(const char* moduleName, const std::string& path, File& file) {
  return sifli::openFor(moduleName, path.c_str(), file, true);
}
BOBO_INLINE bool exists(const char* path) { return sifli::exists(Volume::Card, path); }
BOBO_INLINE bool mkdir(const char* path, const bool parents = true) {
  return sifli::mkdir(Volume::Card, path, parents);
}
BOBO_INLINE bool remove(const char* path) { return sifli::remove(Volume::Card, path); }
BOBO_INLINE bool rename(const char* oldPath, const char* newPath) {
  return sifli::rename(Volume::Card, oldPath, newPath);
}
BOBO_INLINE bool replaceFile(const char* tmpPath, const char* path) { return sifli::replaceFile(tmpPath, path); }
BOBO_INLINE bool rmdir(const char* path) { return sifli::rmdir(Volume::Card, path); }
BOBO_INLINE bool removeDir(const char* path) { return sifli::removeDir(path); }
BOBO_INLINE bool ensureDirectoryExists(const char* path) { return sifli::mkdir(Volume::Card, path, true); }

// ---- whole files --------------------------------------------------------------------------------------
BOBO_INLINE bool readFileToString(const char* moduleName, const std::string& path, size_t cap, std::string& out) {
  return sifli::readFileToString(moduleName, path, cap, out);
}
BOBO_INLINE size_t readFileToBuffer(const char* path, char* buffer, size_t bufferSize, size_t maxBytes = 0) {
  return sifli::readFileToBuffer(path, buffer, bufferSize, maxBytes);
}

// ---- Arduino-typed (String / Print): until step 7, as on ESP32 ------------------------------------------
BOBO_INLINE String readFile(const char* path) { return sifli::readFile(path); }
BOBO_INLINE bool writeFile(const char* path, const String& content) { return sifli::writeFile(path, content); }
BOBO_INLINE bool readFileToStream(const char* path, Print& out, size_t chunkSize = 256) {
  return sifli::readFileToStream(path, out, chunkSize);
}
BOBO_INLINE std::vector<String> listFiles(const char* path = "/", int maxFiles = 200) {
  return sifli::listFiles(path, maxFiles);
}
BOBO_INLINE bool openFileForRead(const char* moduleName, const String& path, File& file) {
  return sifli::openFor(moduleName, path.c_str(), file, false);
}
BOBO_INLINE bool openFileForWrite(const char* moduleName, const String& path, File& file) {
  return sifli::openFor(moduleName, path.c_str(), file, true);
}

// ---- USB drive: the card as a USB mass-storage device (SF-BTUSB: CherryUSB MSC on the SoC's native USB) ----
BOBO_INLINE bool beginUsbDrive() { return sifli::usbDriveBegin(); }
BOBO_INLINE bool disconnectUsbDriveHost() { return sifli::usbDriveDisconnectHost(); }
BOBO_INLINE void endUsbDrive() { sifli::usbDriveEnd(); }
BOBO_INLINE UsbDriveState usbDriveState() { return sifli::usbDriveState(); }
BOBO_INLINE bool usbDriveHostSuspended() { return sifli::usbDriveHostSuspended(); }

// ---- change counter -----------------------------------------------------------------------------------
BOBO_INLINE uint32_t changeCount() { return sifli::changeCount(); }
BOBO_INLINE void setChangeFilter(const ChangeFilter filter) { sifli::setChangeFilter(filter); }

// ---- volumes ------------------------------------------------------------------------------------------
BOBO_INLINE bool mounted(const Volume v) { return sifli::mounted(v); }
BOBO_INLINE File open(const Volume v, const char* path, const OpenFlags flags = O_RDONLY) {
  return File::openPath(v, path, flags);
}
BOBO_INLINE bool exists(const Volume v, const char* path) { return sifli::exists(v, path); }
BOBO_INLINE bool mkdir(const Volume v, const char* path, const bool parents = true) {
  return sifli::mkdir(v, path, parents);
}
BOBO_INLINE bool remove(const Volume v, const char* path) { return sifli::remove(v, path); }
BOBO_INLINE bool rename(const Volume v, const char* oldPath, const char* newPath) {
  return sifli::rename(v, oldPath, newPath);
}
BOBO_INLINE bool rmdir(const Volume v, const char* path) { return sifli::rmdir(v, path); }

}  // namespace bobo::storage