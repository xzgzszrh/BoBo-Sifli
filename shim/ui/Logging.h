// bobo-sifli shim (SF-M4): BoBo's lib/Logging/Logging.h without its Arduino serial part.
// The real header = <bobo/log.h> (LOG_ERR/INF/DBG, logPrintf - SiFli backend in
// hal/sifli/sys_log_backend.cpp) + Arduino.h/HardwareSerial.h/HWCDC.h and the `Serial` redirect
// class. Files that only log need nothing else; files that still use Serial / getLastLogs()
// fail to compile here, which is what the port wants to see (port step 7).
#pragma once
#include <bobo/log.h>
