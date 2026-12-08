// bobo-sifli shim (SF-M6): esp_timer_get_time on bobo::os::now_us.
#pragma once

#include <bobo/os.h>

#include <cstdint>

inline int64_t esp_timer_get_time() { return static_cast<int64_t>(bobo::os::now_us()); }
