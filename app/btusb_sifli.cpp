// bobo-sifli SF-BTUSB: BoBo-side glue for the USB drive (and, later in this file, the Bluetooth headset path).
//
// restartToHomeAfterStorageHandoff(): SilentRestart.h's "the storage went to the USB host and back" exit, as main.cpp
// does it on ESP32: the loading popup, then a software reboot to Home. The card's FAT is already back on /sd
// (bobo::storage::endUsbDrive remounts it), but BoBo's caches (fonts read from the card, the library, open
// handles of modules that were stopped) assume a fresh start, the same reason ESP32 reboots. SiFli boots to Home
// (bobo_app_begin: goHome), so no RTC routing is needed; the panel finishes its refresh before the reset.
//
// Console (UI-loop actions are queued and run by bobo_btusb_poll_ui() from bobo_app_sifli_poll_console()):
//   bobo_usb drive   open BoBo's own USB drive screen (UsbDriveActivity), as 文件传输 -> USB 磁盘 does on ESP32
//   bobo_usb stat    the drive session: state, host events, bytes and SD time
#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <bobo/display.h>
#include <bobo/storage.h>
#include <bobo/sys.h>
#include <finsh.h>
#include <rtthread.h>

#include <cstring>

#include "activities/Activity.h"
#include "activities/ActivityManager.h"
#include "components/UITheme.h"
#include "reading/library/LibraryBuilder.h"

extern GfxRenderer renderer;  // app/bobo_app_sifli.cpp

void restartToHomeAfterStorageHandoff() {
  LOG_INF("MAIN", "Restart after storage handoff (target=home)");
  // SF-USERFIX (U18): the host may have added, removed or moved books: BoBo阅读's index is stale, so the app rescans
  // the card when it opens after the restart (also with 自动扫描 off).
  if (bobo::storage::ready()) library::markLibraryIndexDirty();
  GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
  bobo::display::waitIdle();  // no reset in the middle of a waveform
  bobo::sys::restart();
}

namespace {
volatile bool g_openUsbDrive = false;
}  // namespace

void bobo_btusb_poll_ui() {
  if (!g_openUsbDrive) return;
  g_openUsbDrive = false;
  activityManager.goToUsbDrive();
}

static void bobo_usb(int argc, char** argv) {
  const char* cmd = argc > 1 ? argv[1] : "stat";
  if (!strcmp(cmd, "drive")) {
    g_openUsbDrive = true;
    rt_kprintf("BOBO_USB opening the USB drive screen\n");
  } else if (!strcmp(cmd, "stat")) {
    bobo::storage::sifli::usbDrivePrintStats();
  } else if (!strcmp(cmd, "exists") && argc > 2) {
    rt_kprintf("BOBO_USB exists %s = %d\n", argv[2], bobo::storage::exists(argv[2]) ? 1 : 0);
  } else if (!strcmp(cmd, "clean")) {
    // Test cleanup only: the drive test's own folder, and the folder Windows may create on a removable FAT volume
    // (only when the test log shows it was not there before the session). Nothing else on the card.
    const char* path = argc > 2 && !strcmp(argv[2], "svi") ? "/System Volume Information" : "/bobo-usb-test";
    const bool had = bobo::storage::exists(path);
    const bool ok = !had || bobo::storage::removeDir(path);
    rt_kprintf("BOBO_USB clean %s existed=%d removed=%d exists_now=%d\n", path, had ? 1 : 0, ok ? 1 : 0,
               bobo::storage::exists(path) ? 1 : 0);
  } else {
    rt_kprintf("usage: bobo_usb drive|stat|exists <path>|clean [svi]\n");
  }
}
MSH_CMD_EXPORT(bobo_usb, BoBo USB drive: bobo_usb drive|stat|exists|clean);
