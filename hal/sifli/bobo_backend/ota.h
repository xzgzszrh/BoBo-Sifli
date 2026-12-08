// bobo-hal SiFli backend for <bobo/ota.h> (SF-NET, step 8): the patched bootloader's A/B record
// (hal/sifli/ota.cpp). Mapping (the interface's table):
//   Update::begin   requires the running image VALID; records the target INVALID before the first erase; an alias
//                   probe when the target is A (running from B)
//   Update::write   64 KiB erase ahead + program, running CRC-32; any source buffer (SRAM directly, anything else
//                   through a static 256 B SRAM page buffer: no allocation on the write path, U-12)
//   Update::finish  refuses an image without a slot vector table (kVerify); slot B: whole-slot read-back CRC;
//                   slot A: the bootloader's CRC check before it starts it; records NEW + boot = target
//   confirmRunning  PENDING -> VALID and the bootloader's trial watchdog (IWDT, ~23 s) stopped
//   status          the record at 0x12FF0000 (newest valid of two sectors) + the MPI2 alias register
//   rollback        boot = the other slot (it must be VALID)        reboot  rt_hw_cpu_reset()
// Included at the end of <bobo/ota.h>.
#pragma once

namespace bobo::ota {

BOBO_INLINE Status status() { return sifli_detail::status(); }
BOBO_INLINE Error confirmRunning() { return sifli_detail::confirmRunning(); }
BOBO_INLINE Error rollback() { return sifli_detail::rollback(); }
BOBO_INLINE void reboot() { sifli_detail::reboot(); }
BOBO_INLINE const char* errorName(Error e) { return sifli_detail::errorName(e); }

// ---- slot-level layer (types in ota_types.h; hal/sifli/ota.cpp) ----------------------------------------------
//   nextPartition / runningPartition   the inactive / the running slot (MPI2 alias register)
//   beginWrite..endWrite               Update::begin / write / verify (slot B: read-back CRC)
//   setBootPartition                   after endWrite: records NEW + boot = it (Update::commit); else a VALID slot
//   readRaw                            the running slot, or the inactive one when it is not behind the alias
//   eraseRaw / writeRaw                the inactive slot only; the first erase records it INVALID (running VALID
//                                      required); sequential writes keep a running CRC-32
//   switchBoot                         the card flasher's switch: NEW (length + CRC of the sequential writes, the
//                                      bootloader checks it before starting) + boot = it; refused without a slot
//                                      vector table at offset 0
BOBO_INLINE const Partition* nextPartition() { return sifli_detail::nextPartition(); }
BOBO_INLINE const Partition* runningPartition() { return sifli_detail::runningPartition(); }
BOBO_INLINE Error beginWrite(const Partition* p, const size_t imageSize, Handle* h) {
  return sifli_detail::beginWrite(p, imageSize, h);
}
BOBO_INLINE Error writeData(const Handle h, const void* data, const size_t len) {
  return sifli_detail::writeData(h, data, len);
}
BOBO_INLINE Error endWrite(const Handle h) { return sifli_detail::endWrite(h); }
BOBO_INLINE Error abortWrite(const Handle h) { return sifli_detail::abortWrite(h); }
BOBO_INLINE Error setBootPartition(const Partition* p) { return sifli_detail::setBootPartition(p); }
BOBO_INLINE Error readRaw(const Partition* p, const size_t offset, void* dst, const size_t len) {
  return sifli_detail::readRaw(p, offset, dst, len);
}
BOBO_INLINE Error eraseRaw(const Partition* p, const size_t offset, const size_t len) {
  return sifli_detail::eraseRaw(p, offset, len);
}
BOBO_INLINE Error writeRaw(const Partition* p, const size_t offset, const void* src, const size_t len) {
  return sifli_detail::writeRaw(p, offset, src, len);
}
BOBO_INLINE bool switchBoot(const Partition* p) { return sifli_detail::switchBoot(p); }

}  // namespace bobo::ota
