#ifndef SD_TF_GUARD_H
#define SD_TF_GUARD_H

/* bobo-sifli USERFIX2 (12-03): the TF card's data transfers - retry, controller recovery, clock downshift
 * (sd_tf_guard.c). Hooks for the SDIO/DMA wrappers in wlan_radio_power.c, which own the --wrap symbols
 * (wlan/SConscript); only the requests that are not the Wi-Fi radio's reach them. */

#include "wlan_radio_power.h"

#if WLAN_RADIO_DEEP_SLEEP_SUPPORTED
#include <stdbool.h>
#include <stdint.h>
#include <drivers/mmcsd_core.h>
#include "bf0_hal.h"

/* __wrap_mmcsd_send_request, a request the radio track ignores: the SD memory card's data transfers go through the
 * retry/recovery layer, anything else straight to the SDK. */
void sd_tf_send_request(struct rt_mmcsd_host *host, struct rt_mmcsd_req *req);

/* __wrap_mmcsd_set_clock: the TF host's clock after a downshift; any other host: unchanged. */
rt_uint32_t sd_tf_clock_limit(struct rt_mmcsd_host *host, rt_uint32_t clock);

/* __wrap_HAL_DMA_Start after a successful start on an SDMMC FIFO: the handle, so a channel the SDK leaves running
 * after a failed transfer can be stopped. */
void sd_tf_note_dma_start(DMA_HandleTypeDef *dma, uint32_t src, uint32_t dst);

/* __wrap_HAL_DMA_PollForTransfer, a DMA on the TF controller's FIFO timed out: true when this thread is inside
 * sd_tf_send_request for that controller - the attempt is then failed (error bit or not), the controller reset and
 * the read sent again. */
bool sd_tf_claim_dma_timeout(SD_TypeDef *controller);

/* Stops a DMA channel that still moves this controller's FIFO. A poll that timed out has already released the
 * channel in the HAL's pool without disabling it, so HAL_DMA_Abort refuses it ("not the owner"). */
bool sd_tf_stop_dma(DMA_HandleTypeDef *dma, SD_TypeDef *controller);

/* The DMA poll wrapper turned a TF DMA timeout into a failed transfer; returns the running count. */
unsigned sd_tf_note_poll_recovery(void);

/* Console (hal/sifli/sd_mount.cpp, weak there): bobo_sd bus [slow|fast]. set_slow: 1 = downshift now, 0 = undo;
 * -1 = no TF transfer seen yet, -2 = not from a thread. */
void bobo_sd_bus_print(void);
int bobo_sd_bus_set_slow(int slow);
#endif

#endif
