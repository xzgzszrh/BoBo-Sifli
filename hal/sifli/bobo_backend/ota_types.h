// bobo-hal SiFli backend (SF-NET, step 8): <bobo/ota.h> types for the A/B record of bobo-sifli's patched
// bootloader (bootloader/include/bobo_bootsel.h). Error values are
// ESP-IDF's numbers (as the host backend: one log vocabulary on all chips); State values are the record's own
// BOBO_ST_*. Beyond the interface (SiFli only, for the console, the status document and the measurements): the
// record's lengths/CRCs/sequence, Update::written() and the phase timings.
#pragma once

#include <cstddef>
#include <cstdint>

namespace bobo::ota {

using Error = int;
inline constexpr Error kOk = 0;
inline constexpr Error kNotConfirmed = 0x150A;  // ESP_ERR_OTA_ROLLBACK_INVALID_STATE: the running image is on trial
inline constexpr Error kTooBig = 0x104;         // ESP_ERR_INVALID_SIZE: larger than a slot (7.75 MiB)
inline constexpr Error kBusy = 0x1502;          // ESP_ERR_OTA_PARTITION_CONFLICT: another update is open
inline constexpr Error kFlash = 0x6001;         // ESP_ERR_FLASH_OP_FAIL: erase / program / record write
inline constexpr Error kVerify = 0x1503;        // ESP_ERR_OTA_VALIDATE_FAILED: read-back CRC differs
inline constexpr Error kSequence = 0x102;       // ESP_ERR_INVALID_ARG: write/finish without begin, size mismatch
inline constexpr Error kNoTarget = 0x105;       // ESP_ERR_NOT_FOUND: rollback target not valid

enum State : uint8_t { kNew = 1, kPending = 2, kValid = 3, kInvalid = 4, kUnknown = 0xFF };

struct Status {
  Slot running = Slot::A;  // where this image executes from (the MPI2 alias register)
  Slot next = Slot::A;     // what the bootloader starts on the next reset
  State state[2] = {kValid, kUnknown};
  bool rolledBack = false;  // this boot is a fallback: the update before it failed
  // SiFli: the record
  bool badImage = false;    // ... because the new image failed the bootloader's CRC check
  bool hasRecord = false;   // false = factory state (nothing written yet: A valid)
  uint32_t length[2] = {0, 0};
  uint32_t crc32[2] = {0, 0};
  uint32_t seq = 0, rollbacks = 0;
  uint32_t slotSize = 0;
};

// One update of the inactive slot (one at a time).
class Update {
 public:
  Update() = default;
  ~Update() { abort(); }
  Update(const Update&) = delete;
  Update& operator=(const Update&) = delete;

  // imageSize 0: unknown (the image ends where finish() is called; at most a slot).
  Error begin(size_t imageSize = 0);
  Error write(const void* data, size_t len);
  Error finish();  // verifies, records New and makes it the next boot (the caller reboots)
  void abort();    // the target stays Invalid; nothing else changes
  Slot target() const { return target_; }

  // SiFli: finish() in its two steps, for the slot-level layer (endWrite = verify, setBootPartition = commit)
  Error verify();  // closes the write; slot B: read-back CRC
  Error commit();  // after verify(): records New + boot = target
  bool verified() const { return verified_; }

  // SiFli: progress and timings of the last begin..finish (microseconds)
  uint32_t written() const { return written_; }
  uint32_t crc32() const { return crc_; }  // CRC-32 of what write() took so far (what the record gets)
  uint64_t eraseUs = 0, programUs = 0, verifyUs = 0, recordUs = 0;

 private:
  bool open_ = false, verified_ = false;
  Slot target_ = Slot::B;
  uint32_t size_ = 0, written_ = 0, erasedTo_ = 0, crc_ = 0;
  uint8_t head_[8] = {};  // U-12: the image's vector table as written (verify() refuses a non-slot image)
};

// ---- slot-level layer (<bobo/ota.h>, port/ota 83f8ca12: what BoBo's own update paths call) -------------------
// A Partition is a slot of the A/B layout - the call sites read label, address, size (esp_partition_t's names);
// a Handle is an open beginWrite (one write at a time, shared with Update).
struct Partition {
  char label[17];
  uint32_t address;  // physical NOR address of the slot
  uint32_t size;     // the slot, 7.75 MiB
  Slot slot;
};
using Handle = uint32_t;
inline constexpr size_t kSizeUnknown = 0xFFFFFFFFu;  // beginWrite: the image ends at endWrite (ESP: OTA_SIZE_UNKNOWN)
inline constexpr size_t kEraseUnit = 0x1000;         // eraseRaw granularity: a 4 KiB NOR sector

namespace sifli_detail {
Status status();
Error confirmRunning();
Error rollback();
void reboot();
const char* errorName(Error e);
const Partition* nextPartition();
const Partition* runningPartition();
Error beginWrite(const Partition* p, size_t imageSize, Handle* h);
Error writeData(Handle h, const void* data, size_t len);
Error endWrite(Handle h);
Error abortWrite(Handle h);
Error setBootPartition(const Partition* p);
Error readRaw(const Partition* p, size_t offset, void* dst, size_t len);
Error eraseRaw(const Partition* p, size_t offset, size_t len);
Error writeRaw(const Partition* p, size_t offset, const void* src, size_t len);
bool switchBoot(const Partition* p);
}  // namespace sifli_detail

// SiFli: the record's name for a state (logs).
const char* stateName(State s);

}  // namespace bobo::ota
