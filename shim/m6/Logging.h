// bobo-sifli shim (SF-M6): BoBo's lib/Logging/Logging.h for the app sources on SiFli. LOG_ERR/INF/DBG come from
// <bobo/log.h> (SiFli backend: hal/sifli/sys_log_backend.cpp, the RT-Thread console). logSerial / Serial = the
// console UART as an Arduino Stream (writes through rt_kprintf's device; reads return nothing - the SiFli console
// input belongs to msh). getLastLogs(): no RAM log ring on SiFli yet (crash reports, step 6+), returns "".
#pragma once

#include <bobo/log.h>

#include <string>

#include "Stream.h"

class SifliConsole final : public Stream {
 public:
  void begin(unsigned long) {}
  void end() {}
  void setTxTimeoutMs(uint32_t) {}
  explicit operator bool() const { return true; }
  size_t write(uint8_t c) override;
  size_t write(const uint8_t* buf, size_t n) override;
  using Print::write;
  int available() override { return 0; }
  int availableForWrite() override { return 256; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}
};

extern SifliConsole sifliConsole;
static SifliConsole& logSerial = sifliConsole;
#ifndef Serial
#define Serial sifliConsole
#endif

std::string getLastLogs();
void clearLastLogs();
inline bool lastLogsCorrupt() { return false; }
