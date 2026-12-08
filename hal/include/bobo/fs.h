// bobo-hal: files on removable and internal storage.
// Paths are volume-relative ("/apps/x/main.lua"); the backend maps them onto
// its mount points. ESP32 backend (later): HalStorage (SdFat) for Sd, LittleFS
// for Internal. SiFli backend: hal/sifli/fs.cpp (DFS POSIX on the TF card, ELM
// FAT). In bobo-sifli M2 the Internal volume (fs_root LittleFS, user data) is
// deliberately never mounted: every call on it fails with mounted() == false.
#pragma once

#include <cstddef>
#include <cstdint>

namespace bobo::fs {

enum class Volume : uint8_t { Sd, Internal };

enum OpenFlags : uint32_t {
  Read = 1u << 0,
  Write = 1u << 1,     // create or truncate
  Append = 1u << 2,
};

bool mounted(Volume v);

class File {
 public:
  File() = default;
  ~File() { close(); }
  File(const File&) = delete;
  File& operator=(const File&) = delete;
  bool open(Volume v, const char* path, uint32_t flags);
  bool isOpen() const { return fd_ >= 0; }
  int read(void* buf, size_t len);         // bytes read, 0 at end, <0 error
  int write(const void* buf, size_t len);  // bytes written, <0 error
  bool seek(int64_t offset);
  int64_t size();
  bool sync();
  bool close();  // true when everything written reached the medium

 private:
  int fd_ = -1;
  bool failed_ = false;
};

bool exists(Volume v, const char* path);
bool isDirectory(Volume v, const char* path);
bool makeDirs(Volume v, const char* path);  // like mkdir -p
bool remove(Volume v, const char* path);    // a file or an empty directory
bool removeTree(Volume v, const char* path);
// Replaces `to` with `from` (FAT has no atomic replace: the old file is removed first).
bool replace(Volume v, const char* from, const char* to);

enum class ReadResult : uint8_t { Ok, Missing, TooBig, Error };
// Reads a whole file into buf (cap bytes); len = bytes read.
ReadResult readAll(Volume v, const char* path, void* buf, size_t cap, size_t& len);
// Writes through "<path>.tmp" then replace().
bool writeAll(Volume v, const char* path, const void* data, size_t len);

struct DirEntry {
  char name[64];
  bool directory;
  uint32_t size;
};
// Calls fn for each entry of a directory; returns the number listed, -1 on error.
int list(Volume v, const char* path, void (*fn)(const DirEntry&, void*), void* ctx);

}  // namespace bobo::fs
