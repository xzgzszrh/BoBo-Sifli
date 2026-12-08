// bobo-sifli SF-GAPS: arduino-esp32's pgmspace.h (flash and RAM share one address space there, as on SiFli: XIP).
// For the Arduino libraries compiled unchanged on SiFli (WebServer's send_P / FPSTR, mimetable).
#pragma once

#include <cstdio>
#include <cstring>
#include <strings.h>

#include "WString.h"

#ifndef PROGMEM
#define PROGMEM
#endif
#ifndef PGM_P
#define PGM_P const char*
#endif
#ifndef PGM_VOID_P
#define PGM_VOID_P const void*
#endif
#ifndef PSTR
#define PSTR(s) (s)
#endif
#ifndef FPSTR
#define FPSTR(p) (reinterpret_cast<const __FlashStringHelper*>(p))
#endif
#ifndef pgm_read_byte
#define pgm_read_byte(p) (*reinterpret_cast<const uint8_t*>(p))
#define pgm_read_word(p) (*reinterpret_cast<const uint16_t*>(p))
#define pgm_read_dword(p) (*reinterpret_cast<const uint32_t*>(p))
#define pgm_read_ptr(p) (*reinterpret_cast<void* const*>(p))
#endif
#ifndef strlen_P
#define strlen_P(s) strlen(s)
#define strnlen_P(s, n) strnlen((s), (n))
#define strcpy_P(d, s) strcpy((d), (s))
#define strncpy_P(d, s, n) strncpy((d), (s), (n))
#define strcat_P(d, s) strcat((d), (s))
#define strncat_P(d, s, n) strncat((d), (s), (n))
#define strcmp_P(a, b) strcmp((a), (b))
#define strncmp_P(a, b, n) strncmp((a), (b), (n))
#define strcasecmp_P(a, b) strcasecmp((a), (b))
#define strncasecmp_P(a, b, n) strncasecmp((a), (b), (n))
#define strstr_P(a, b) strstr((a), (b))
#define memcpy_P(d, s, n) memcpy((d), (s), (n))
#define memccpy_P(d, s, c, n) memccpy((d), (s), (c), (n))
#define memcmp_P(a, b, n) memcmp((a), (b), (n))
#define sprintf_P(...) sprintf(__VA_ARGS__)
#define snprintf_P(...) snprintf(__VA_ARGS__)
#define vsnprintf_P(...) vsnprintf(__VA_ARGS__)
#endif
