// bobo-sifli SF-GAPS: forced include (-include) of arduino-esp32's WebServer.cpp on SiFli (third_party, unchanged).
// Its digest authentication hashes `String(a) + ':' + b` through `static String md5str(String &in)`: Arduino's
// concatenation yields an lvalue (StringSumHelper&), the SiFli String shim a value. This declares the library's own
// function and adds an rvalue overload that forwards to it, so the file compiles as is. (BoBo never enables the
// server's authentication; the code is compiled because it is in the same file.) Not for any other file.
#pragma once

#include <inttypes.h>  // PRIx32 (arduino-esp32's Arduino.h brings it)

#include "WString.h"
#include "arduino_empty_string_tu.h"

static String md5str(String& in);
static inline String md5str(String&& in) { return md5str(in); }
