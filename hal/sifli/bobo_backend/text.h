// bobo-hal SiFli backend for <bobo/text.h> (step 7 (2), feature/port 7737ecd7): the platform port's String / Print /
// Printable / Stream - the classes bobo-sifli already gives BoBo's shared code (shim/arduino: WString.h, Print.h,
// Printable.h, Stream.h; the storage File and the Arduino shim use the same ones), unwrapped, as the interface asks.
#pragma once

#include <Print.h>
#include <Printable.h>
#include <Stream.h>
#include <WString.h>
