// bobo-sifli SF-GAPS: arduino-esp32's log_x macros for the Arduino libraries compiled unchanged on SiFli (WebServer).
// BoBo's ESP32 builds leave the core log level at 0 (no CORE_DEBUG_LEVEL in platformio.ini), so these print nothing
// there; on SiFli errors and warnings go to BoBo's log (<bobo/log.h>, tag "HTTPD") so a failed request can be
// diagnosed from the console, the rest compiles away as on ESP32. The library logs no request bodies.
#pragma once

#include <bobo/log.h>

#define log_e(fmt, ...) LOG_ERR("HTTPD", fmt, ##__VA_ARGS__)
#define log_w(fmt, ...) LOG_INF("HTTPD", fmt, ##__VA_ARGS__)
#define log_i(fmt, ...) \
  do {                  \
  } while (0)
#define log_d(fmt, ...) \
  do {                  \
  } while (0)
#define log_v(fmt, ...) \
  do {                  \
  } while (0)
#define log_n(fmt, ...) \
  do {                  \
  } while (0)
