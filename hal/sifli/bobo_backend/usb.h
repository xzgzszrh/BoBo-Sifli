// bobo-hal SiFli backend for <bobo/usb.h> (port/audio-usb 626cb32b interface; contract: "bobo::audio /
// bobo::usb"). Included at the end of <bobo/usb.h>.
// Not done yet (SF-AUDIO 11-22): the card as a USB drive (CherryUSB device MSC, PKG_CHERRYUSB_DEVICE_MSC, the
// platform's EPD_USB_CARD_READER) - the drive functions forward to bobo::storage's USB-drive functions, which on SiFli
// report Unsupported (hal/sifli/bobo_backend/storage.h), so UsbDriveActivity shows its unsupported state and the
// "card free" checks (AgentContext, Secretary, PetStore, ReadingStats) see no session. The console is UART1 (CH343),
// not a USB CDC function of the SoC: CdcConsole is never started or connected here.
#pragma once

#include <bobo/storage.h>

namespace bobo::usb {

using DriveState = storage::UsbDriveState;

BOBO_INLINE bool start(Function f) { return f == Function::MassStorageSd && storage::beginUsbDrive(); }
BOBO_INLINE void stop(Function f) {
  if (f == Function::MassStorageSd) storage::endUsbDrive();
}
BOBO_INLINE DriveState driveState() { return storage::usbDriveState(); }
BOBO_INLINE bool disconnectHost() { return storage::disconnectUsbDriveHost(); }
BOBO_INLINE bool hostSuspended() { return storage::usbDriveHostSuspended(); }
BOBO_INLINE bool hostConnected(Function f) {
  return f == Function::MassStorageSd && storage::usbDriveState() == DriveState::Connected;
}

}  // namespace bobo::usb
