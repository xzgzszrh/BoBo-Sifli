// bobo-hal SiFli backend (SF-M6): <bobo/kv.h> types. Values as the storage contract
// (port step 4) asks: ESP-IDF's numbers, so logs and tests read the same on every board.
#pragma once

#include <cstdint>

namespace bobo::storage::kv {

using Handle = uint32_t;
enum Mode : int { ReadOnly = 0, ReadWrite = 1 };
using Err = int;
inline constexpr Err kOk = 0;
inline constexpr Err kNotFound = 0x1102;  // ESP_ERR_NVS_NOT_FOUND
inline constexpr Err kNoSpace = 0x1105;   // ESP_ERR_NVS_NOT_ENOUGH_SPACE

}  // namespace bobo::storage::kv
