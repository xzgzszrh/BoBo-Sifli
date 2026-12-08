// CherryUSB configuration for bobo-sifli (SF-BTUSB): the TF card as a USB mass-storage device on the SF32LB57's native
// USB (MUSB, full speed). Same choices as SiFli-EPD-Platform 74d2daf src/services/usb_config.h (its TF card reader),
// except: 32-byte alignment (one D-cache line: the MSC block buffer is in PSRAM and the SD driver's DMA cleans /
// invalidates it by address) and BoBo's strings. The SDK's CherryUSB sources include this header by name; it is on
// the global include path through hal/SConscript (hal/sifli).
#ifndef BOBO_SIFLI_USB_CONFIG_H
#define BOBO_SIFLI_USB_CONFIG_H
#include <rtthread.h>

#define CONFIG_USB_PRINTF(...) rt_kprintf(__VA_ARGS__)
#define CONFIG_USB_DBG_LEVEL USB_DBG_WARNING
#define CONFIG_USB_ALIGN_SIZE 32
#define USB_NOCACHE_RAM_SECTION
#ifndef CONFIG_USBDEV_REQUEST_BUFFER_LEN
#define CONFIG_USBDEV_REQUEST_BUFFER_LEN 512
#endif
#define CONFIG_USBDEV_ADVANCE_DESC
#define CONFIG_USBDEV_MAX_BUS 1
#define CONFIG_USBDEV_MSC_MAX_LUN 1
// Sectors per bulk chunk = MAX_BUFSIZE / 512 (proj.conf CONFIG_CONFIG_USBDEV_MSC_MAX_BUFSIZE; the buffer lives in
// PSRAM, link.lds). A write chunk is one multi-block SD write, so larger chunks write faster.
#ifndef CONFIG_USBDEV_MSC_MAX_BUFSIZE
#define CONFIG_USBDEV_MSC_MAX_BUFSIZE 16384
#endif
#define CONFIG_USBDEV_MSC_MANUFACTURER_STRING "BoBo"
#define CONFIG_USBDEV_MSC_PRODUCT_STRING "TF Card"
#define CONFIG_USBDEV_MSC_VERSION_STRING "1.00"
// Completion callbacks (interrupt) only flag the work; the drive's worker thread runs the SCSI data stage.
#define CONFIG_USBDEV_MSC_POLLING
#define CONFIG_USB_MUSB_EP_NUM 8
#define CONFIG_USB_MUSB_SIFLI
// The SDK's shared SiFli glue (usb_glue_sifli.c) also includes the host type declarations.
#define CONFIG_USBHOST_MAX_ENDPOINTS 4
#define CONFIG_USBHOST_DEV_NAMELEN 16
#define CONFIG_USBHOST_MAX_INTF_ALTSETTINGS 2
#define CONFIG_USBHOST_MAX_INTERFACES 8
#define CONFIG_USBHOST_MAX_EHPORTS 4
#endif
