#include "wlan_radio_power.h"
#include "wlan_trace.h"

#include "wifi_port.h"
#include "sys_api.h"

/* bobo-sifli SF-WIFI: counters for the join trace (include/wlan_trace.h); the adapter fills its part. */
struct wlan_trace_counters wlan_trace_state;
/* v1715: on by default - board 11-23 07:30 (log wifi\27 vs wifi\26, page auto-connect from a cold radio, network A,
 * 5 + 5): the driver's connect 1.17-1.20 s with the hint vs 3.91-3.93 s without (its own 38-channel scan skipped),
 * association 7.0 s vs 9.8 s after WiFi.begin. The hint is the channel of the AP in our scan of the last 15 s. */
volatile int wlan_trace_chan_hint = 1;
char wlan_scan_probe_ssid[33];
char wlan_scan_probe_ssid2[33];
volatile int wlan_scan_probe_mode = 2;
void wlan_trace_get(struct wlan_trace_counters *out)
{
    if (!out) return;
    rt_enter_critical();
    *out = wlan_trace_state;
    rt_exit_critical();
}

/* wifi_port.c exports this entry without a public function declaration. */
extern void wifi_driver_action(unsigned int act);

/* Official wifi_port_priv.h operation values; 0x05/0x06 are PD/PU. */
enum
{
    WLAN_DRIVER_OPEN = 0x01,
    WLAN_DRIVER_CLOSE = 0x02,
    WLAN_RADIO_TIMEOUT_MS = 10000,
    WLAN_RADIO_POLL_MS = 20
};

struct radio_snapshot
{
    uint32_t operation;
    uint32_t init_status;
    int initialized;
    int queued;
    AIC_WIFI_MODE mode;
    bool chip_active;
    bool manager_ready;
};

static bool radio_busy;
static bool radio_enabled;

#if WLAN_RADIO_DEEP_SLEEP_SUPPORTED
#include <string.h>
#include <rthw.h>
#include <drivers/mmcsd_core.h>
#include <drivers/sdio.h>
#include <drivers/sd.h>
#include <drivers/pin.h>
#include "bf0_hal.h"
#include "sd_tf_guard.h"  /* USERFIX2: the TF card's retry / recovery / downshift layer behind these wrappers */

extern rt_int32_t __real_mmcsd_send_cmd(struct rt_mmcsd_host *, struct rt_mmcsd_cmd *, int);
extern void __real_mmcsd_send_request(struct rt_mmcsd_host *, struct rt_mmcsd_req *);
extern void __real_mmcsd_set_clock(struct rt_mmcsd_host *, rt_uint32_t);
extern rt_int32_t __real_sdio_detach_irq(struct rt_sdio_function *);
extern HAL_StatusTypeDef __real_HAL_DMA_PollForTransfer(DMA_HandleTypeDef *,
                                                       HAL_DMA_LevelCompleteTypeDef, uint32_t);
extern HAL_StatusTypeDef __real_HAL_DMA_Start(DMA_HandleTypeDef *, uint32_t, uint32_t, uint32_t);

enum { RADIO_SEEN_CMD = 1, RADIO_SEEN_DATA = 2, RADIO_SEEN_DETACH = 4,
       RADIO_SEEN_DMA = 8, RADIO_SEEN_ALL = 15,
       RADIO_IGNORE = 0, RADIO_TRACK = 1, RADIO_BLOCK = 2 };

static struct
{
    struct rt_mmcsd_host *host;
    struct rt_mmcsd_card *card;
    unsigned in_flight;
    unsigned seen;
    rt_err_t cycle_error;
    bool dma_uncertain;
    bool closing;
    bool detached;
    bool closed;
    bool sealed;
    bool nvic_was_enabled;
} radio_bus;

static SD_TypeDef *radio_controller(IRQn_Type *irqn);
static rt_err_t radio_bus_reselect(void);
/* Protected by the public host bus mutex, including the error cleanup. */
static struct
{
    rt_thread_t owner;
    SD_TypeDef *controller;
    DMA_HandleTypeDef *dma;
    uintptr_t channel;
    uint32_t index;
    bool dma_pending;
} radio_transfer;

/* SDIO requests are serialized by the SDK host mutex. Other DMA users must
 * not replace this context while Start performs its cache writeback. */
struct sdio_dma_start_context
{
    rt_thread_t owner;
    DMA_HandleTypeDef *dma;
    uint32_t fifo;
    bool receive;
};
static struct sdio_dma_start_context sdio_dma_starts[2];

extern int __real_mpu_dcache_clean(void *, uint32_t);
int __wrap_mpu_dcache_clean(void *address, uint32_t size)
{
    int result = __real_mpu_dcache_clean(address, size);
    struct sdio_dma_start_context *context = RT_NULL;
    if (rt_interrupt_get_nest() == 0 && rt_thread_self() != RT_NULL)
        for (unsigned i = 0; i < 2; ++i)
            if (sdio_dma_starts[i].owner == rt_thread_self())
                context = &sdio_dma_starts[i];
    DMA_HandleTypeDef *dma = context == RT_NULL ? RT_NULL : context->dma;
    if (dma != RT_NULL &&
        dma->State == HAL_DMA_STATE_BUSY && dma->SrcAddress == (uintptr_t)address &&
        (context->receive ? dma->SrcAddress : dma->DstAddress) == context->fifo &&
        dma->TransCounts != 0 &&
        size == (dma->TransCounts << dma->SrcWidth) && dma->IsGPDMA && dma->OrgChannelIndex < 2)
    {
        /* HAL has allocated the channel and configured this segment, but has
         * not enabled it yet. Keep memory bursts; a fixed peripheral address
         * uses single beats. Also discard FIX bits left by a previous owner.
         * Do not mask interrupts during the original cache writeback above. */
        rt_base_t level = rt_hw_interrupt_disable();
        if ((dma->Instance->CCR & DMAC_CCR1_EN) == 0)
        {
            dma->Instance->CCR &= ~(GPDMA_CCR1_SFIX | GPDMA_CCR1_DFIX |
                (context->receive ? GPDMA_CCR1_SBURST_Msk : GPDMA_CCR1_DBURST_Msk));
        }
        rt_hw_interrupt_enable(level);
    }
    return result;
}

HAL_StatusTypeDef __wrap_HAL_DMA_Start(DMA_HandleTypeDef *dma, uint32_t src,
                                      uint32_t dst, uint32_t count)
{
    bool receive = dma->Init.Direction == DMA_PERIPH_TO_MEMORY;
    bool track_sdio = ((receive &&
         (src == (uint32_t)(uintptr_t)&SDIO1->FIFO || src == (uint32_t)(uintptr_t)&SDIO2->FIFO)) ||
        (!receive && dma->Init.Direction == DMA_MEMORY_TO_PERIPH &&
         (dst == (uint32_t)(uintptr_t)&SDIO1->FIFO || dst == (uint32_t)(uintptr_t)&SDIO2->FIFO))) &&
        dma->Init.PeriphInc == DMA_PINC_DISABLE &&
        dma->Init.MemInc == DMA_MINC_ENABLE && dma->Init.Mode == DMA_NORMAL &&
        dma->Init.MemDataAlignment == DMA_MDATAALIGN_WORD &&
        dma->Init.PeriphDataAlignment == DMA_PDATAALIGN_WORD && rt_interrupt_get_nest() == 0;
    struct sdio_dma_start_context *context = &sdio_dma_starts[
        (receive ? src : dst) == (uint32_t)(uintptr_t)&SDIO2->FIFO ? 1 : 0];
    if (track_sdio)
    {
        context->dma = dma;
        context->fifo = receive ? src : dst;
        context->receive = receive;
        context->owner = rt_thread_self();
    }
    HAL_StatusTypeDef result = __real_HAL_DMA_Start(dma, src, dst, count);
    if (track_sdio)
    {
        context->owner = RT_NULL;
        context->dma = RT_NULL;
        /* USERFIX2: the handle, so the TF recovery can stop a channel the SDK leaves running (sd_tf_guard.c). */
        if (result == HAL_OK)
            sd_tf_note_dma_start(dma, src, dst);
    }
    if (result == HAL_OK && rt_interrupt_get_nest() == 0 && radio_transfer.owner != RT_NULL &&
        radio_transfer.owner == rt_thread_self() &&
        (src == (uint32_t)(uintptr_t)&radio_transfer.controller->FIFO ||
         dst == (uint32_t)(uintptr_t)&radio_transfer.controller->FIFO))
    {
        radio_transfer.dma = dma;
        radio_transfer.channel = (uintptr_t)dma->Instance;
        radio_transfer.index = dma->ChannelIndex;
        radio_transfer.dma_pending = true;
    }
    return result;
}

static bool radio_wifi_host(const struct rt_mmcsd_host *host)
{
    const struct rt_mmcsd_card *card = host == RT_NULL ? RT_NULL : host->card;
    /* Public CIS IDs from the official sdio_def.h, D40-N/LN/WN only. */
    return card != RT_NULL && card->card_type == CARD_TYPE_SDIO &&
           card->cis.manufacturer == 0xc8a1 &&
           (card->cis.product == 0x9084 || card->cis.product == 0x9085 ||
            card->cis.product == 0x9086);
}

void __wrap_mmcsd_set_clock(struct rt_mmcsd_host *host, rt_uint32_t clock)
{
    /* Use the board's default-speed ceiling until high speed is negotiated. */
    if (radio_wifi_host(host) && !(host->card->flags & CARD_FLAG_HIGHSPEED) &&
        clock > 24000000)
        clock = 24000000;
    /* USERFIX2: the TF card's host after a downshift (a re-probe asks for 50 MHz again); other hosts unchanged. */
    clock = sd_tf_clock_limit(host, clock);
    __real_mmcsd_set_clock(host, clock);
}

static unsigned radio_bus_begin(struct rt_mmcsd_host *host, unsigned seen)
{
    rt_base_t level = rt_hw_interrupt_disable();
    unsigned track = RADIO_IGNORE;
    if ((host != RT_NULL && host == radio_bus.host) || radio_wifi_host(host))
    {
        if (radio_bus.host == RT_NULL)
        {
            radio_bus.host = host;
            radio_bus.card = host->card;
        }
        if (host != radio_bus.host || host->card != radio_bus.card)
        {
            radio_bus.cycle_error = -RT_EIO;
            track = RADIO_BLOCK;
        }
        else if (radio_bus.sealed)
            track = RADIO_BLOCK;
        else
        {
            ++radio_bus.in_flight;
            radio_bus.seen |= seen;
            track = RADIO_TRACK;
        }
    }
    rt_hw_interrupt_enable(level);
    return track;
}

static void radio_bus_end(bool failed, bool dma_uncertain)
{
    rt_base_t level = rt_hw_interrupt_disable();
    if (failed)
    {
        radio_bus.cycle_error = -RT_EIO;
        if (dma_uncertain)
            radio_bus.dma_uncertain = true;
    }
    --radio_bus.in_flight;
    rt_hw_interrupt_enable(level);
}

static bool radio_command_failed(const struct rt_mmcsd_cmd *cmd)
{
    return cmd != RT_NULL && (cmd->err != RT_EOK ||
           (resp_type(cmd) == RESP_R5 && R5_STATUS(cmd->resp[0]) != 0));
}

rt_int32_t __wrap_mmcsd_send_cmd(struct rt_mmcsd_host *host,
                               struct rt_mmcsd_cmd *cmd, int retries)
{
    unsigned track = radio_bus_begin(host, RADIO_SEEN_CMD);
    rt_int32_t result;
    if (track == RADIO_BLOCK)
    {
        ++wlan_trace_state.sdio_blocked;
        return cmd->err = -RT_EBUSY;
    }
    result = __real_mmcsd_send_cmd(host, cmd, retries);
    if (track == RADIO_TRACK)
    {
        ++wlan_trace_state.sdio_requests;
        if (result != RT_EOK || radio_command_failed(cmd)) ++wlan_trace_state.sdio_failed;
        if (cmd->retries < retries - 1) ++wlan_trace_state.sdio_retried;
    }
    if (track == RADIO_TRACK)
        radio_bus_end(result != RT_EOK || radio_command_failed(cmd) ||
                      cmd->retries < retries - 1, false);
    return result;
}

void __wrap_mmcsd_send_request(struct rt_mmcsd_host *host, struct rt_mmcsd_req *req)
{
    unsigned track = radio_bus_begin(host, req->data != RT_NULL ? RADIO_SEEN_DATA : 0);
    rt_int32_t retries = req->cmd->retries;
    IRQn_Type irqn;
    SD_TypeDef *controller = track == RADIO_TRACK ? radio_controller(&irqn) : RT_NULL;
    bool guarded = controller != RT_NULL && req->data != RT_NULL &&
                   req->cmd->cmd_code == SD_IO_RW_EXTENDED;
    bool dma_uncertain = req->data != RT_NULL;
    if (track == RADIO_BLOCK)
    {
        ++wlan_trace_state.sdio_blocked;
        req->cmd->err = -RT_EBUSY;
        if (req->data != RT_NULL)
            req->data->err = -RT_EBUSY;
        if (req->stop != RT_NULL)
            req->stop->err = -RT_EBUSY;
        return;
    }
    if (guarded)
    {
        /* The SDK request takes this recursive mutex internally, but releases
         * it before returning. Retain one level until DMA cleanup is complete. */
        if (rt_mutex_take(&host->bus_lock, RT_WAITING_FOREVER) != RT_EOK)
        {
            req->cmd->err = req->data->err = -RT_EBUSY;
            radio_bus_end(true, false);
            return;
        }
        memset(&radio_transfer, 0, sizeof(radio_transfer));
        radio_transfer.owner = rt_thread_self();
        radio_transfer.controller = controller;
    }
    /* USERFIX2: a request the radio track ignores - the TF card's data transfers get the retry / recovery layer
     * (sd_tf_guard.c; anything else passes straight through). The radio's requests: unchanged. */
    if (track == RADIO_IGNORE)
        sd_tf_send_request(host, req);
    else
        __real_mmcsd_send_request(host, req);
    if (guarded)
    {
        DMA_HandleTypeDef *dma = radio_transfer.dma;
        bool failed = radio_command_failed(req->cmd) || radio_command_failed(req->stop) ||
                      req->data->err != RT_EOK;
        if (failed && radio_transfer.dma_pending && dma && dma->State == HAL_DMA_STATE_BUSY &&
            (uintptr_t)dma->Instance == radio_transfer.channel &&
            dma->ChannelIndex == radio_transfer.index)
        {
            /* CMD53 errors skip the SDK's DMA completion wait. Stop the
             * original channel before the caller releases its data buffer. */
            HAL_StatusTypeDef stopped = HAL_DMA_Abort(dma);
            if (stopped == HAL_OK)
                radio_transfer.dma_pending = false;
            rt_kprintf("wlan: failed CMD53 DMA abort=%d\n", stopped);
        }
        dma_uncertain = radio_transfer.dma_pending;
        memset(&radio_transfer, 0, sizeof(radio_transfer));
        rt_mutex_release(&host->bus_lock);
    }
    if (track == RADIO_TRACK)
    {
        ++wlan_trace_state.sdio_requests;
        if (radio_command_failed(req->cmd) || radio_command_failed(req->stop) ||
            (req->data != RT_NULL && req->data->err != RT_EOK))
            ++wlan_trace_state.sdio_failed;
        if (req->cmd->retries < retries - 1) ++wlan_trace_state.sdio_retried;
    }
    if (track == RADIO_TRACK)
        radio_bus_end(radio_command_failed(req->cmd) || radio_command_failed(req->stop) ||
                      (req->data != RT_NULL && req->data->err != RT_EOK) ||
                      req->cmd->retries < retries - 1, dma_uncertain);
}

rt_int32_t __wrap_sdio_detach_irq(struct rt_sdio_function *func)
{
    unsigned track = radio_bus_begin(func->card->host, RADIO_SEEN_DETACH);
    rt_int32_t result;
    if (track == RADIO_BLOCK)
        return -RT_EBUSY;
    result = __real_sdio_detach_irq(func);
    if (track == RADIO_TRACK)
    {
        rt_base_t level = rt_hw_interrupt_disable();
        if (radio_bus.closing && func->num == 1 && result == RT_EOK)
            radio_bus.detached = true;
        rt_hw_interrupt_enable(level);
        radio_bus_end(result != RT_EOK, false);
    }
    return result;
}

/* Public SF32LB57x sdio_config.h maps sd0/sd1 to these controllers. */
static SD_TypeDef *radio_controller(IRQn_Type *irqn)
{
    if (radio_bus.host == RT_NULL)
        return RT_NULL;
#ifdef BSP_USING_SDMMC1
    if (strcmp(radio_bus.host->name, "sd0") == 0)
    {
        *irqn = SDMMC1_IRQn;
        return SDIO1;
    }
#endif
#ifdef BSP_USING_SDMMC2
    if (strcmp(radio_bus.host->name, "sd1") == 0)
    {
        *irqn = SDMMC2_IRQn;
        return SDIO2;
    }
#endif
    return RT_NULL;
}

/* bobo-sifli USERFIX2 (12-03): the TF card's controller, i.e. an SDMMC whose FIFO the DMA moves and which is not the
 * radio's. drv_sdio.c (rthw_sdio_send_command) asserts when a data transfer's DMA does not finish within 1 s
 * (RT_ASSERT(0) after HAL_DMA_PollForTransfer): a data CRC error or data timeout on the card stops the controller's
 * data path, the DMA never completes, and the whole system restarted - user 12-03, turning a page in a large EPUB:
 * "card: read of 1 sector(s) at 1559155 failed" (SR 0x2), then BOBO_FAULT assert at rthw_sdio_send_command:699.
 * When that controller reports an error, the DMA is aborted and the poll answers HAL_OK: the driver goes on to its own
 * status check (HW_SDIO_ERRORS), fails the request with -RT_ERROR, and the block read fails - BoBo's TF layer counts
 * it and reads again. With no error bit set the transfer's state is unknown, so the driver still asserts as before.
 * (In that log "0x00000002" is block_dev's data.flags = DATA_DIR_READ, not SR: cmd -1 / data -1 is the IRQ's data CRC,
 * and the assert came 5 s later, on the next read.)
 * USERFIX2 TF retry layer (sd_tf_guard.c): a timeout inside that layer's request is failed with or without an error
 * bit - the layer forces the data error, resets the controller and reads again. Outside it: unchanged (no error bit:
 * assert).
 * The channel is stopped by sd_tf_stop_dma: the timed-out poll has already released it in the HAL's channel pool
 * without disabling it, so HAL_DMA_Abort refused it ("not the owner") and the channel stayed enabled. */
#define TF_SDMMC_ERRORS (SD_IER_CMD_RSP_CRC_MASK | SD_IER_CMD_TIMEOUT_MASK | SD_IER_DATA_CRC_MASK | \
                         SD_IER_DATA_TIMEOUT_MASK | SD_IER_FIFO_OVERRUN_MASK | SD_IER_FIFO_UNDERRUN_MASK)

static SD_TypeDef *tf_controller(const DMA_HandleTypeDef *hdma, const SD_TypeDef *radio)
{
    SD_TypeDef *candidates[2] = {RT_NULL, RT_NULL};
#ifdef BSP_USING_SDMMC1
    candidates[0] = SDIO1;
#endif
#ifdef BSP_USING_SDMMC2
    candidates[1] = SDIO2;
#endif
    for (int i = 0; i < 2; i++)
    {
        SD_TypeDef *c = candidates[i];
        if (c == RT_NULL || c == radio)
            continue;
        if ((uintptr_t)hdma->SrcAddress == (uintptr_t)&c->FIFO || (uintptr_t)hdma->DstAddress == (uintptr_t)&c->FIFO)
            return c;
    }
    return RT_NULL;
}

HAL_StatusTypeDef __wrap_HAL_DMA_PollForTransfer(DMA_HandleTypeDef *hdma,
                                                HAL_DMA_LevelCompleteTypeDef complete,
                                                uint32_t timeout)
{
    IRQn_Type irqn;
    SD_TypeDef *instance = radio_controller(&irqn);
    unsigned track = RADIO_IGNORE;
    HAL_StatusTypeDef result;
    /* SF32LB57x uses dynamic DMA allocation. These HAL fields retain the
     * non-incrementing peripheral address; no rthw_sdio layout is involved. */
    if (instance != RT_NULL &&
        ((uintptr_t)hdma->SrcAddress == (uintptr_t)&instance->FIFO ||
         (uintptr_t)hdma->DstAddress == (uintptr_t)&instance->FIFO))
        track = radio_bus_begin(radio_bus.host, RADIO_SEEN_DMA);
    if (track == RADIO_BLOCK)
        return HAL_ERROR;
    result = __real_HAL_DMA_PollForTransfer(hdma, complete, timeout);
    if (track == RADIO_TRACK)
    {
        bool guarded = radio_transfer.owner == rt_thread_self() && radio_transfer.dma == hdma;
        bool stopped = complete == HAL_DMA_FULL_TRANSFER && hdma->State == HAL_DMA_STATE_READY &&
            ((result == HAL_OK && hdma->LeftCounts == 0) || hdma->ErrorCode == HAL_DMA_ERROR_TE);
        if (guarded && stopped)
            radio_transfer.dma_pending = false;
        radio_bus_end(result != HAL_OK || complete != HAL_DMA_FULL_TRANSFER ||
                      hdma->State != HAL_DMA_STATE_READY || hdma->ErrorCode != HAL_DMA_ERROR_NONE ||
                      hdma->LeftCounts != 0, !guarded && !stopped);
    }
    else if (result != HAL_OK && complete == HAL_DMA_FULL_TRANSFER)
    {
        SD_TypeDef *tf = tf_controller(hdma, instance);
        uint32_t sr = tf != RT_NULL ? HAL_SDMMC_GET_STA(tf) : 0;
        bool card_error = tf != RT_NULL && (sr & TF_SDMMC_ERRORS) != 0;
        /* inside the TF retry layer: it fails this attempt either way (it does not rely on SR still showing it) */
        bool claimed = tf != RT_NULL && sd_tf_claim_dma_timeout(tf);
        if (card_error || claimed)
        {
            bool stopped = sd_tf_stop_dma(hdma, tf);
            unsigned n = sd_tf_note_poll_recovery();
            rt_kprintf("BOBO_SD dma did not finish %s (SR 0x%08x, left %u, #%u): %s, the transfer fails instead of "
                       "a restart\n", card_error ? "on a card error" : "(no error bit, TF retry layer)", (unsigned)sr,
                       (unsigned)hdma->LeftCounts, n, stopped ? "channel stopped" : "channel already idle");
            /* drv_sdio's status check sees the error bit and fails the request; with none, sd_tf_send_request does */
            return HAL_OK;
        }
    }
    return result;
}

/* Called under the scheduler lock, before submitting a fresh operation. */
static void radio_bus_operation(bool enabled)
{
    if (enabled)
    {
        IRQn_Type irqn;
        if (radio_bus.sealed && radio_controller(&irqn) != RT_NULL)
        {
            radio_bus.sealed = false;
            if (radio_bus.nvic_was_enabled)
                HAL_NVIC_EnableIRQ(irqn);
        }
    }
    /* A completed CLOSE is a fresh quiescence check, independent of an
     * earlier transfer error. Unconfirmed DMA shutdown remains latched. */
    radio_bus.cycle_error = RT_EOK;
    radio_bus.closing = !enabled;
    radio_bus.closed = false;
    radio_bus.detached = false;
}

/* Caller owns the host mutex and holds the scheduler lock. */
static rt_err_t radio_bus_seal_locked(void)
{
    struct rt_mmcsd_host *host = radio_bus.host;
    SD_TypeDef *instance;
    IRQn_Type irqn;
    rt_err_t result = RT_EOK;
    unsigned i;
    bool nvic_enabled;

    if (radio_bus.dma_uncertain)
        return -RT_EIO;
    if (radio_bus.cycle_error != RT_EOK)
        return radio_bus.cycle_error;
    if (host == RT_NULL || radio_bus.seen != RADIO_SEEN_ALL ||
        (instance = radio_controller(&irqn)) == RT_NULL)
        return -RT_ENOSYS;
    if (!radio_bus.closed || !radio_bus.detached || radio_bus.in_flight != 0)
        return -RT_EBUSY;
    if (host->card != radio_bus.card || !radio_wifi_host(host))
        return -RT_EIO;
    if (host->sdio_irq_num != 0 || host->sdio_irq_thread != RT_NULL ||
        host->sdio_irq_sem != RT_NULL)
        return -RT_EBUSY;
    for (i = 0; i <= SDIO_MAX_FUNCTIONS; ++i)
        if (host->card->sdio_function[i] != RT_NULL &&
            host->card->sdio_function[i]->irq_handler != RT_NULL)
            return -RT_EBUSY;
    if (host->ops == RT_NULL || host->ops->enable_sdio_irq == RT_NULL)
        return -RT_ENOSYS;
    /* No worker can start a request while this scheduler lock is held.
     * Mask NVIC too: a previously pending DATAEND ISR can re-enable DAT1. */
    nvic_enabled = HAL_NVIC_GetEnableIRQ(irqn) != 0;
    HAL_NVIC_DisableIRQ(irqn);
    host->ops->enable_sdio_irq(host, 0);
    if (HAL_SDMMC_GET_IRQ_MASK(instance) != 0 ||
        (HAL_SDMMC_GET_STA(instance) & (SD_SR_CMD_BUSY | SD_SR_DATA_BUSY)) != 0 ||
        HAL_NVIC_GetEnableIRQ(irqn) != 0)
        result = -RT_EBUSY;
    else
    {
        HAL_NVIC_ClearPendingIRQ(irqn);
        if (!radio_bus.sealed)
            radio_bus.nvic_was_enabled = nvic_enabled;
        radio_bus.sealed = true;
    }
    if (result != RT_EOK && nvic_enabled)
        HAL_NVIC_EnableIRQ(irqn);
    return result;
}

static rt_err_t radio_bus_seal(void)
{
    struct rt_mmcsd_host *host = radio_bus.host;
    rt_err_t result;
    if (host == RT_NULL)
        return -RT_ENOSYS;
    /* RT-Thread forbids mutex operations while scheduling is locked, even
     * for a zero-timeout acquisition. Recheck all bus state after locking. */
    if (rt_mutex_take(&host->bus_lock, 0) != RT_EOK)
        return -RT_EBUSY;
    rt_enter_critical();
    result = radio_bus_seal_locked();
    rt_exit_critical();
    rt_mutex_release(&host->bus_lock);
    return result;
}

static rt_err_t radio_bus_power_down(void)
{
#if defined(AIC8800_RTOS_WIRELESS_PWR_GPIO) && AIC8800_RTOS_WIRELESS_PWR_GPIO >= 0 && \
    !defined(AIC8800_RTOS_WIRELESS_PWR_VIA_IOEXP)
    extern void aicwf_sdio_pdn_wifi(void);
    struct rt_mmcsd_host *host = radio_bus.host;
    if (!host || !radio_bus.sealed) return -RT_EBUSY;
    if (rt_mutex_take(&host->bus_lock, 0) != RT_EOK) return -RT_EBUSY;
    /* CLOSE and sealing have drained all host users. Stop the card clock
     * before lowering the module's power-enable pin through the SDK port. */
    mmcsd_set_clock(host, 0);
    aicwf_sdio_pdn_wifi();
    rt_err_t result = rt_pin_read(AIC8800_RTOS_WIRELESS_PWR_GPIO) == PIN_LOW ?
        RT_EOK : -RT_EIO;
    rt_mutex_release(&host->bus_lock);
    return result;
#else
    return -RT_ENOSYS;
#endif
}
#endif

/* Caller holds the scheduler lock. Use the SDK's published port definition. */
static struct radio_snapshot radio_snapshot_locked(void)
{
    struct radio_snapshot state;
    const volatile struct aic_wifi_dev *dev = &aicwf_wifi_dev;

    state.operation = dev->wifi_drive_op;
    state.init_status = dev->wifi_init_status;
    state.initialized = dev->g_wifi_init;
    state.mode = dev->wifi_mode;
    state.manager_ready = dev->wifi_task_sem != RT_NULL &&
                          dev->wifi_task_init_hdl != RT_NULL;
    state.queued = dev->wifi_task_sem == RT_NULL ? 0 :
                   aicwf_rtos_semaphore_get_count(dev->wifi_task_sem);
    state.chip_active = wifi_chip_status_get() != 0;
    return state;
}

static bool radio_idle(const struct radio_snapshot *state)
{
    return state->operation == 0 && state->queued == 0;
}

static bool radio_started(const struct radio_snapshot *state)
{
    return radio_idle(state) && state->initialized == 1 &&
           state->init_status == 1 && state->chip_active;
}

static bool radio_stopped(const struct radio_snapshot *state)
{
    return radio_idle(state) && state->initialized == 0 &&
           state->init_status == 0 && !state->chip_active;
}

static void radio_refresh_locked(const struct radio_snapshot *state)
{
    if (radio_started(state))
        radio_enabled = true;
    else if (radio_stopped(state))
        radio_enabled = false;
}

bool wlan_radio_is_enabled(void)
{
    bool enabled;

    rt_enter_critical();
    if (!radio_busy)
    {
        struct radio_snapshot state = radio_snapshot_locked();
        radio_refresh_locked(&state);
    }
    enabled = radio_enabled;
    rt_exit_critical();
    return enabled;
}

bool wlan_radio_is_ready(void)
{
    rt_enter_critical();
    struct radio_snapshot state = radio_snapshot_locked();
    bool ready = !radio_busy && state.manager_ready && radio_started(&state);
    rt_exit_critical();
    return ready;
}

static rt_err_t radio_wait_idle(rt_tick_t started, struct radio_snapshot *state)
{
    const rt_tick_t timeout = rt_tick_from_millisecond(WLAN_RADIO_TIMEOUT_MS);

    for (;;)
    {
        rt_enter_critical();
        *state = radio_snapshot_locked();
        rt_exit_critical();
        /* The official task clears wifi_drive_op before publishing
         * wifi_init_status; preemption between those stores is possible. */
        if (radio_idle(state) &&
            state->init_status == (uint32_t)state->initialized)
            return RT_EOK;
        if ((rt_tick_t)(rt_tick_get() - started) >= timeout)
            return -RT_ETIMEOUT;
        rt_thread_mdelay(WLAN_RADIO_POLL_MS);
    }
}

rt_err_t wlan_radio_set_enabled(bool enabled)
{
    struct radio_snapshot state;
    rt_tick_t started;
    rt_err_t result;
    unsigned int operation = enabled ? WLAN_DRIVER_OPEN : WLAN_DRIVER_CLOSE;
    /* SF-WIFI trace: where an OPEN spends its time (card reselect, firmware download + init). */
    rt_tick_t trace_t0 = rt_tick_get(), trace_reselect = 0, trace_fw = 0;
    rt_err_t trace_reselect_rc = 0;

    if (rt_interrupt_get_nest() != 0 || rt_thread_self() == RT_NULL)
        return -RT_EINVAL;

    rt_enter_critical();
    if (radio_busy)
    {
        rt_exit_critical();
        return -RT_EBUSY;
    }
    state = radio_snapshot_locked();
    radio_refresh_locked(&state);
    radio_busy = true;
    rt_exit_critical();

    started = rt_tick_get();
    result = radio_wait_idle(started, &state);
    if (result != RT_EOK)
        goto done;

    rt_enter_critical();
    /* Recheck under the same lock used to submit the SDK operation. */
    state = radio_snapshot_locked();
    if (!radio_idle(&state))
        result = -RT_EBUSY;
    else if (enabled && !radio_started(&state) && !radio_stopped(&state))
        result = -RT_EIO;
    else
    {
        radio_refresh_locked(&state);
        if (enabled ? radio_started(&state) : radio_stopped(&state))
            result = RT_EOK;
        else if (!state.manager_ready)
            result = -RT_ENOSYS;
        else
        {
#if WLAN_RADIO_DEEP_SLEEP_SUPPORTED
            radio_bus_operation(enabled);
#endif
            rt_exit_critical();
#if WLAN_RADIO_DEEP_SLEEP_SUPPORTED
            /* CLOSE stops the host tasks but leaves firmware running in the
             * module. A new OPEN loads boot-ROM firmware, so reset and restore
             * the existing SDIO card before submitting it. */
            if (enabled && radio_bus.host != RT_NULL)
            {
                rt_tick_t t = rt_tick_get();
                result = radio_bus_reselect();
                trace_reselect = rt_tick_get() - t;
                trace_reselect_rc = result;
                if (result != RT_EOK)
                    goto done;
            }
#endif
            rt_enter_critical();
            state = radio_snapshot_locked();
            if (!radio_idle(&state))
            {
                rt_exit_critical();
                result = -RT_EBUSY;
                goto done;
            }
            /* CLOSE clears the mode. OPEN reads this public platform field
             * before a new driver instance exists, so restore it first. */
            if (enabled)
                aicwf_wifi_dev.wifi_mode = WIFI_MODE_STA;
            wifi_driver_action(operation);
            result = aicwf_wifi_dev.wifi_drive_op == operation ?
                     RT_EOK : -RT_EIO;
            rt_exit_critical();
            if (result != RT_EOK)
                goto done;

            {
                rt_tick_t t = rt_tick_get();
                result = radio_wait_idle(t, &state);
                trace_fw = rt_tick_get() - t;
            }
            if (result != RT_EOK)
                goto done;

            /* wifi_chip_status is cleared early during CLOSE. Neither it,
             * a disconnect event, nor g_wifi_init alone proves completion. */
            if (enabled ? (radio_started(&state) && state.mode == WIFI_MODE_STA) :
                          (radio_stopped(&state) && state.mode == WIFI_MODE_UNKNOWN))
            {
                rt_enter_critical();
                radio_enabled = enabled;
                rt_exit_critical();
            }
            else
                result = -RT_EIO;
            goto done;
        }
    }
    rt_exit_critical();

done:
    rt_enter_critical();
#if WLAN_RADIO_DEEP_SLEEP_SUPPORTED
    if (result != RT_EOK)
    {
        radio_bus.cycle_error = result;
        radio_bus.closed = false;
    }
    else if (!enabled && radio_bus.closing)
        radio_bus.closed = true;
    radio_bus.closing = false;
#endif
    radio_busy = false;
    if (enabled)
    {
        ++wlan_trace_state.radio_opens;
        if (result != RT_EOK) ++wlan_trace_state.radio_open_fail;
        wlan_trace_state.last_open_ms = rt_tick_get() - trace_t0;
        wlan_trace_state.last_reselect_ms = trace_reselect;
        wlan_trace_state.last_fw_ms = trace_fw;
        wlan_trace_state.last_open_rc = result;
        wlan_trace_state.last_reselect_rc = trace_reselect_rc;
    }
    rt_exit_critical();
    rt_kprintf("[WJA] radio %s rc=%d in %lu ms (reselect %lu ms rc=%d, driver op %lu ms) init=%u chip=%d mode=%d\n",
               enabled ? "open" : "close", (int)result, (unsigned long)(rt_tick_get() - trace_t0),
               (unsigned long)trace_reselect, (int)trace_reselect_rc, (unsigned long)trace_fw,
               (unsigned)state.init_status, state.chip_active ? 1 : 0, (int)state.mode);
    return result;
}

rt_err_t wlan_radio_prepare_deep(void)
{
    struct radio_snapshot state;
    rt_err_t result;
    if (rt_interrupt_get_nest() != 0 || rt_thread_self() == RT_NULL)
        return -RT_EINVAL;
    rt_enter_critical();
    state = radio_snapshot_locked();
    if (radio_busy || !radio_stopped(&state) || state.mode != WIFI_MODE_UNKNOWN)
    {
        rt_exit_critical();
        return -RT_EBUSY;
    }
    /* Reserve the lifecycle operation while the bus mutex is acquired in
     * normal thread context. OPEN/CLOSE cannot race the final handoff. */
    radio_busy = true;
    rt_exit_critical();
#if WLAN_RADIO_DEEP_SLEEP_SUPPORTED
    result = radio_bus_seal();
    if (result == RT_EOK) result = radio_bus_power_down();
#else
    result = -RT_ENOSYS;
#endif
    rt_enter_critical();
    radio_busy = false;
    rt_exit_critical();
    return result;
}

#if WLAN_RADIO_DEEP_SLEEP_SUPPORTED
/* The soldered module keeps the same RT card/function objects. The official
 * port caches their addresses; neither unregister nor allocate replacements. */
int __wrap_aicwf_sdio_reset(void)
{
    extern int __real_aicwf_sdio_reset(void);
    /* Native fault recovery resets the module without restoring the host's
     * selected SDIO card. Reuse the checked CLOSE/OPEN reselect path. */
    if (!radio_bus.host) return __real_aicwf_sdio_reset();
    if (rt_thread_self() != (rt_thread_t)aicwf_wifi_dev.wifi_task_init_hdl)
        return -RT_EBUSY;
    return radio_bus_reselect();
}

static rt_err_t radio_bus_reselect(void)
{
    extern void aicwf_sdio_reset_wifi(void);
    struct rt_mmcsd_host *host = radio_bus.host;
    struct rt_mmcsd_card *card = radio_bus.card;
    rt_uint32_t ocr = 0;
    rt_uint32_t clock;
    rt_int32_t result;
    rt_uint8_t value;
    IRQn_Type irqn;
    SD_TypeDef *controller = radio_controller(&irqn);
    if (!host || !card || !controller || !card->sdio_function[0])
        return -RT_ENOSYS;
    if (rt_mutex_take(&host->bus_lock, 0) != RT_EOK)
        return -RT_EBUSY;
    if (host->card != card || !radio_wifi_host(host))
    { result = -RT_EIO; goto out; }
    if (radio_bus.in_flight || radio_bus.dma_uncertain || radio_transfer.owner ||
        host->sdio_irq_num || host->sdio_irq_thread || host->sdio_irq_sem ||
        (HAL_SDMMC_GET_STA(controller) & (SD_SR_CMD_BUSY | SD_SR_DATA_BUSY)))
    { result = -RT_EBUSY; goto out; }
    for (unsigned i = 0; i <= SDIO_MAX_FUNCTIONS; ++i)
        if (card->sdio_function[i] && card->sdio_function[i]->irq_handler)
        { result = -RT_EBUSY; goto out; }
    aicwf_sdio_reset_wifi();
    mmcsd_set_clock(host, 400000);
    mmcsd_set_bus_width(host, MMCSD_BUS_WIDTH_1);
    result = mmcsd_go_idle(host);
    if (result) goto out;
    result = sdio_io_send_op_cond(host, 0, &ocr);
    if (result) goto out;
    ocr = mmcsd_select_voltage(host, ocr);
    if (!ocr) { result = -RT_EIO; goto out; }
    result = sdio_io_send_op_cond(host, ocr, RT_NULL);
    if (result) goto out;
    result = mmcsd_get_card_addr(host, &card->rca);
    if (result) goto out;
    mmcsd_set_bus_mode(host, MMCSD_BUSMODE_PUSHPULL);
    result = mmcsd_select_card(card);
    if (result) goto out;
    card->flags &= ~CARD_FLAG_HIGHSPEED;
    if (card->cccr.high_speed && (host->flags & MMCSD_SUP_HIGHSPEED))
    {
        value = sdio_io_readb(card->sdio_function[0], SDIO_REG_CCCR_SPEED, &result);
        if (result) goto out;
        result = sdio_io_writeb(card->sdio_function[0], SDIO_REG_CCCR_SPEED, value | SDIO_SPEED_EHS);
        if (result) goto out;
        card->flags |= CARD_FLAG_HIGHSPEED;
    }
    if ((host->flags & MMCSD_BUSWIDTH_4) && (!card->cccr.low_speed || card->cccr.bus_width))
    {
        value = sdio_io_readb(card->sdio_function[0], SDIO_REG_CCCR_BUS_IF, &result);
        if (result) goto out;
        result = sdio_io_writeb(card->sdio_function[0], SDIO_REG_CCCR_BUS_IF, value | SDIO_BUS_WIDTH_4BIT);
        if (result) goto out;
        mmcsd_set_bus_width(host, MMCSD_BUS_WIDTH_4);
    }
    clock = (card->flags & CARD_FLAG_HIGHSPEED) ? 50000000 : card->cis.max_tran_speed;
    if (clock > host->freq_max) clock = host->freq_max;
    mmcsd_set_clock(host, clock);
out:
    rt_mutex_release(&host->bus_lock);
    if (result != RT_EOK)
        rt_kprintf("wlan: SDIO reselect failed: %d\n", result);
    return result;
}
#endif
