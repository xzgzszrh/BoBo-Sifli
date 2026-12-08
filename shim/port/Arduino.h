// bobo-sifli shim (SF-M5): lib/EpdFont/FontDecompressor.cpp includes <Arduino.h> only for millis() /
// micros(). NOT an Arduino layer: String, Serial, Print, pins stay absent on purpose (step 7). Same
// definitions as the GfxRenderer-group prelude (shim/port/sifli_port_prelude.h).
#pragma once
#include "sifli_port_prelude.h"
