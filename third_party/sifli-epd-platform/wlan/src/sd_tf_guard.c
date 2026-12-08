/* bobo-sifli USERFIX2 (12-03): the TF card's data transfers on SiFli - retry, controller recovery, clock downshift.
 *
 * Where a failed TF read went before (SDK, unchanged):
 *   drv_sdio.c rthw_sdio_send_command fails the request (a data CRC error seen by the IRQ: cmd->err = data->err =
 *   -RT_ERROR, the DMA is not waited for; an error bit seen after the DMA wait: cmd->err) -> mmcsd_core.c
 *   mmcsd_send_request sends it again only while cmd->err && cmd->retries > 0, with nothing reset in between
 *   (block_dev.c: retries 3 for a multi-block read, 0 for a single block) -> block_dev.c rt_mmcsd_req_blk logs
 *   "mmcsd request blocks error" and returns -RT_ERROR -> rt_mmcsd_read 0 -> sd_mount.cpp healthRead counts it ->
 *   dfs_elm.c disk_read RES_ERROR -> FatFs f_read ABORT(FR_DISK_ERR): the FIL keeps fp->err, every later read on
 *   that handle fails at once -> read() -1 (EIO) -> bobo::storage::File::read -1 -> the reader (Section::loadPage
 *   nullptr): "Failed to load page from SD - clearing section cache" - the chapter's cache is deleted and rebuilt,
 *   3 times, then "page load error". Nothing above the block device can retry: FatFs keeps the error in the handle.
 * And the controller stayed as the failure left it: the DMA of a transfer the IRQ failed was never stopped, a poll
 * that timed out released its channel in the HAL's pool with the channel still enabled, the SDMMC FIFO / data path
 * could hold part of the failed block, an error bit raised after the completion IRQ stayed latched (it fires the
 * moment the next command unmasks the error IRQs). User 12-03 (id1.log): one data CRC error on CMD17 at sector
 * 1559155 (cmd -1, data -1), 5 s later the next read's DMA never finished -> RT_ASSERT drv_sdio.c:699.
 *
 * Now, for the SD memory card's host (card type SD/MMC; the Wi-Fi module's SDIO requests keep their own track in
 * __wrap_mmcsd_send_request and never get here), with the host's bus lock held throughout:
 *  - after any failed data transfer (read or write) the controller is put back in a known state: a DMA channel still
 *    moving its FIFO is stopped, the SDMMC block is reset (RCC, as drv_sdio.c rt_hw_sdio_timeout_handle does on a
 *    timeout) and only its configuration registers are written back - not SR/CCR/CAR/DCR/DLR, whose start bits the
 *    SDK's own restore (recov_sdio_reg) writes back as they read;
 *  - a failed block read (CMD17/CMD18) is sent again, at most SD_TF_READ_RETRIES times, once the card is back in
 *    "tran" (CMD13; CMD12 if it is still sending). The SDK's re-send loop for multi-block reads (retries 3, nothing
 *    reset in between) is replaced by this one. Writes are not sent again here (block_dev's status loop follows);
 *  - SD_TF_DOWNSHIFT_ERRORS failed transfers within SD_TF_DOWNSHIFT_WINDOW_MS: the host runs at SD_TF_DOWNSHIFT_HZ
 *    for the rest of the session, logged once ("BOBO_SD downshift ..."). The cap is host->freq_max, which
 *    drv_sdio.c rthw_sdio_set_clk applies to every clock it sets - rt_pm's frequency changes (rt_sdio_freq_chg asks
 *    for SDIO_MAX_FREQ = 48 MHz at HCLK >= 240 MHz, ignoring io_cfg.clock) and a card re-probe (sd.c asks for
 *    50 MHz) included; a plain mmcsd_set_clock would be undone by the next rt_pm change. Applied here, between two
 *    attempts, with the bus lock held and no transfer in flight - never inside the DMA poll wrapper.
 *    24 MHz, not 25: drv_sdio divides HCLK by an integer (240 MHz: /10 = 24 MHz, /9 = 26.7 MHz, above default
 *    speed's 25 MHz), and 24 MHz is what the SDK itself runs at below 240 MHz HCLK. The card stays in its
 *    high-speed signalling mode, specified for any clock up to 50 MHz.
 * Console (hal/sifli/sd_mount.cpp): bobo_sd bus [slow|fast]; bobo_sd health prints the same line. */
#include "sd_tf_guard.h"

#if WLAN_RADIO_DEEP_SLEEP_SUPPORTED
#include <string.h>
#include <rthw.h>

#define SD_TF_READ_RETRIES        3
#define SD_TF_DOWNSHIFT_ERRORS    2
#define SD_TF_DOWNSHIFT_WINDOW_MS 60000u
#define SD_TF_DOWNSHIFT_HZ        24000000u
#define SD_TF_RESET_SETTLE_US     1000u   /* drv_sdio.c rt_hw_sdio_timeout_handle waits 1 ms after the reset */
#define SD_TF_PRG_WAIT_MS         100u
#define SD_TF_SR_EVENTS (SD_SR_CMD_DONE | SD_SR_CMD_RSP_CRC | SD_SR_CMD_TIMEOUT | SD_SR_DATA_DONE | SD_SR_DATA_CRC | \
                         SD_SR_DATA_TIMEOUT | SD_SR_STARTBIT_ERROR | SD_SR_FIFO_UNDERRUN | SD_SR_FIFO_OVERRUN | \
                         SD_SR_CMD_SENT)

extern void __real_mmcsd_send_request(struct rt_mmcsd_host *, struct rt_mmcsd_req *);

enum { TF_CTRL_MAX = 2 };

/* Per SDMMC: the last DMA handles started on its FIFO (__wrap_HAL_DMA_Start). */
static struct
{
    DMA_HandleTypeDef *rx;
    DMA_HandleTypeDef *tx;
} tf_dma_seen[TF_CTRL_MAX];

static struct
{
    struct rt_mmcsd_host *host;   /* the SD memory card's host, from its first data transfer */
    SD_TypeDef *controller;
    RCC_MODULE_TYPE rcc;
    int index;
    rt_thread_t active;           /* inside sd_tf_send_request, bus lock held */
    bool dma_timeout;             /* the poll wrapper turned a DMA timeout into a failure of this attempt */
    bool downshifted;
    rt_uint32_t freq_max_before;
    rt_uint32_t clock_before;
    rt_uint32_t hz_before;
    rt_uint32_t downshift_ms;
    rt_uint32_t window_ms[SD_TF_DOWNSHIFT_ERRORS];  /* times of the last errors (ring) */
    rt_uint32_t window_n;
    /* counters */
    rt_uint32_t reads, writes, others;               /* data transfers (first attempts) */
    rt_uint32_t read_errors, write_errors, other_errors;
    rt_uint32_t retries, retry_ok, retry_gave_up;
    rt_uint32_t resets, dma_stopped, card_stops, status_failed;
    rt_uint32_t dma_timeouts;                        /* DMA poll timeouts inside this layer, failed instead of asserting */
    rt_uint32_t poll_recoveries;                     /* every TF DMA timeout the poll wrapper turned into a failure */
    rt_uint32_t last_error_ms;
    rt_uint32_t last_error_arg;
    rt_uint32_t last_error_blks;
    rt_uint32_t last_error_cmd;
    rt_int32_t last_cmd_err, last_data_err, last_stop_err;
    rt_uint32_t log_window_ms;
    rt_uint32_t log_lines;
} tf;

static rt_uint32_t tf_ms(void)
{
#if RT_TICK_PER_SECOND == 1000
    return (rt_uint32_t)rt_tick_get();
#else
    return (rt_uint32_t)((unsigned long long)rt_tick_get() * 1000u / RT_TICK_PER_SECOND);
#endif
}

/* At most 12 lines per 10 s: a card that stopped answering fails every transfer. */
static bool tf_log_ok(void)
{
    rt_uint32_t now = tf_ms();
    if (now - tf.log_window_ms >= 10000u)
    {
        tf.log_window_ms = now;
        tf.log_lines = 0;
    }
    return tf.log_lines++ < 12;
}

static SD_TypeDef *tf_controller_at(int i)
{
#ifdef BSP_USING_SDMMC1
    if (i == 0)
        return SDIO1;
#endif
#ifdef BSP_USING_SDMMC2
    if (i == 1)
        return SDIO2;
#endif
    (void)i;
    return RT_NULL;
}

static bool tf_memory_card(const struct rt_mmcsd_host *host)
{
    const struct rt_mmcsd_card *card = host != RT_NULL ? host->card : RT_NULL;
    return card != RT_NULL && (card->card_type == CARD_TYPE_SD || card->card_type == CARD_TYPE_MMC);
}

/* Public SF32LB57x sdio_config.h: host "sd0" = SDMMC1, "sd1" = SDMMC2 (the TF card on this board). */
static bool tf_bind(struct rt_mmcsd_host *host)
{
    if (tf.host != RT_NULL)
        return tf.host == host;
#ifdef BSP_USING_SDMMC1
    if (strcmp(host->name, "sd0") == 0)
    {
        tf.controller = SDIO1;
        tf.rcc = RCC_MOD_SDMMC1;
        tf.index = 0;
    }
#endif
#ifdef BSP_USING_SDMMC2
    if (strcmp(host->name, "sd1") == 0)
    {
        tf.controller = SDIO2;
        tf.rcc = RCC_MOD_SDMMC2;
        tf.index = 1;
    }
#endif
    if (tf.controller == RT_NULL)
        return false;
    tf.host = host;
    return true;
}

/* The bus clock the controller runs at now: HCLK / (CLKCR.DIV + 1) (bf0_hal_sdmmc.c HAL_SDMMC_CLK_SET). */
static rt_uint32_t tf_bus_hz(void)
{
    rt_uint32_t clkcr;
    if (tf.controller == RT_NULL)
        return 0;
    clkcr = tf.controller->CLKCR;
    if (clkcr & SD_CLKCR_STOP_CLK)
        return 0;
    return HAL_RCC_GetHCLKFreq(CORE_ID_HCPU) / (((clkcr & SD_CLKCR_DIV_Msk) >> SD_CLKCR_DIV_Pos) + 1);
}

void sd_tf_note_dma_start(DMA_HandleTypeDef *dma, uint32_t src, uint32_t dst)
{
    for (int i = 0; i < TF_CTRL_MAX; i++)
    {
        SD_TypeDef *c = tf_controller_at(i);
        if (c == RT_NULL)
            continue;
        if (src == (uint32_t)(uintptr_t)&c->FIFO)
            tf_dma_seen[i].rx = dma;
        else if (dst == (uint32_t)(uintptr_t)&c->FIFO)
            tf_dma_seen[i].tx = dma;
    }
}

bool sd_tf_stop_dma(DMA_HandleTypeDef *dma, SD_TypeDef *controller)
{
    bool stopped = false;
    uint32_t fifo;
    rt_base_t level;
    if (dma == RT_NULL || controller == RT_NULL || dma->Instance == RT_NULL)
        return false;
    fifo = (uint32_t)(uintptr_t)&controller->FIFO;
    if (dma->SrcAddress != fifo && dma->DstAddress != fifo)
        return false;
    /* Still the owner (a transfer the IRQ failed is never polled): the HAL disables and releases it. */
    if (dma->State == HAL_DMA_STATE_BUSY && HAL_DMA_Abort(dma) == HAL_OK)
        stopped = true;
    /* Released by a poll that timed out, but still enabled with words left: the channel register still holds our
     * FIFO (a new owner disables the channel before it programs another address - bf0_hal_dma.c DMA_Start). */
    level = rt_hw_interrupt_disable();
    if ((dma->Instance->CCR & DMAC_CCR1_EN) != 0 && dma->Instance->CNDTR != 0 && dma->Instance->CPAR == fifo)
    {
        dma->Instance->CCR &= ~DMAC_CCR1_EN;
        stopped = true;
    }
    rt_hw_interrupt_enable(level);
    return stopped;
}

bool sd_tf_claim_dma_timeout(SD_TypeDef *controller)
{
    if (controller == RT_NULL || controller != tf.controller || tf.active == RT_NULL ||
        tf.active != rt_thread_self() || rt_interrupt_get_nest() != 0)
        return false;
    tf.dma_timeout = true;
    return true;
}

unsigned sd_tf_note_poll_recovery(void)
{
    return (unsigned)++tf.poll_recoveries;
}

rt_uint32_t sd_tf_clock_limit(struct rt_mmcsd_host *host, rt_uint32_t clock)
{
    if (tf.downshifted && host != RT_NULL && host == tf.host && clock > SD_TF_DOWNSHIFT_HZ)
        return SD_TF_DOWNSHIFT_HZ;
    return clock;
}

/* The SDMMC block back to its configuration, nothing of the failed transfer left: FIFO, data path, latched status.
 * Scheduler locked: no rt_pm clock change (idle thread, pm_scenario_start) between the copy and the write-back. */
static void tf_reset_controller(void)
{
    SD_TypeDef *sd = tf.controller;
    uint32_t tor, ier, clkcr, pcr, cdr, dbgr1, dbgr2, ceata, blr, fdlr, cdcr;
    rt_enter_critical();
    tor = sd->TOR;
    ier = sd->IER;
    clkcr = sd->CLKCR;
    pcr = sd->PCR;
    cdr = sd->CDR;
    dbgr1 = sd->DBGR1;
    dbgr2 = sd->DBGR2;
    ceata = sd->CEATA;
    blr = sd->BLR;
    fdlr = sd->FDLR;
    cdcr = sd->CDCR;
    HAL_RCC_ResetModule(tf.rcc);
    HAL_Delay_us(SD_TF_RESET_SETTLE_US);
    sd->TOR = tor;
    sd->CLKCR = clkcr;
    sd->PCR = pcr;
    sd->CDR = cdr;
    sd->DBGR1 = dbgr1;
    sd->DBGR2 = dbgr2;
    sd->CEATA = ceata;
    sd->BLR = blr;
    sd->FDLR = fdlr;
    sd->CDCR = cdcr;
    sd->DCR = 0;
    sd->SR = SD_TF_SR_EVENTS;
    sd->IER = ier;
    rt_exit_critical();
    ++tf.resets;
}

static void tf_recover(void)
{
    if (sd_tf_stop_dma(tf_dma_seen[tf.index].rx, tf.controller))
        ++tf.dma_stopped;
    if (sd_tf_stop_dma(tf_dma_seen[tf.index].tx, tf.controller))
        ++tf.dma_stopped;
    tf_reset_controller();
}

static const char *tf_state_name(rt_uint32_t state)
{
    static const char *const names[] = {"idle", "ready", "ident", "stby", "tran", "data", "rcv", "prg", "dis"};
    return state < sizeof(names) / sizeof(names[0]) ? names[state] : "?";
}

/* The card back in "tran" before the read is sent again: a CMD18 cut off by the failure may still be sending
 * ("data"), a failed write still receiving ("rcv") or programming ("prg"). false: it does not answer or lost its
 * state - the hot-plug worker's re-probe (sd_mount.cpp maybeRecover) is for that. */
static bool tf_card_ready(struct rt_mmcsd_host *host, rt_uint32_t *state)
{
    struct rt_mmcsd_cmd cmd;
    rt_uint32_t waited = 0;
    unsigned stops = 0;
    *state = 0xff;
    for (;;)
    {
        rt_memset(&cmd, 0, sizeof(cmd));
        cmd.cmd_code = SEND_STATUS;
        cmd.arg = (rt_uint32_t)host->card->rca << 16;
        cmd.flags = RESP_R1 | CMD_AC;
        if (mmcsd_send_cmd(host, &cmd, 2) != RT_EOK)
        {
            ++tf.status_failed;
            *state = 0xff;
            return false;
        }
        *state = R1_CURRENT_STATE(cmd.resp[0]);
        if (*state == 4)
            return true;
        if ((*state == 5 || *state == 6) && stops < 2)
        {
            rt_memset(&cmd, 0, sizeof(cmd));
            cmd.cmd_code = STOP_TRANSMISSION;
            cmd.flags = RESP_R1B | CMD_AC;
            ++stops;
            ++tf.card_stops;
            if (mmcsd_send_cmd(host, &cmd, 2) != RT_EOK)
                return false;
            continue;
        }
        if (*state != 7 || waited >= SD_TF_PRG_WAIT_MS)
            return false;
        rt_thread_mdelay(1);
        ++waited;
    }
}

/* Bus lock held, no transfer in flight. host->freq_max first: an rt_pm clock change from here on is capped too. */
static void tf_apply_downshift(struct rt_mmcsd_host *host, const char *why)
{
    rt_uint32_t hz_before = tf_bus_hz();
    tf.freq_max_before = host->freq_max;
    tf.clock_before = host->io_cfg.clock;
    tf.hz_before = hz_before;
    tf.downshift_ms = tf_ms();
    tf.downshifted = true;
    host->freq_max = SD_TF_DOWNSHIFT_HZ;
    mmcsd_set_clock(host, SD_TF_DOWNSHIFT_HZ);
    rt_kprintf("BOBO_SD downshift: %s - TF bus clock %lu Hz -> %lu Hz (host %s, cap %lu -> %lu Hz) for the rest of "
               "this session\n", why, (unsigned long)hz_before, (unsigned long)tf_bus_hz(), host->name,
               (unsigned long)tf.freq_max_before, (unsigned long)host->freq_max);
}

static void tf_undo_downshift(struct rt_mmcsd_host *host)
{
    rt_uint32_t hz_before = tf_bus_hz();
    tf.downshifted = false;
    tf.window_n = 0;
    host->freq_max = tf.freq_max_before;
    mmcsd_set_clock(host, tf.clock_before);
    rt_kprintf("BOBO_SD downshift undone (console): TF bus clock %lu Hz -> %lu Hz (host %s, cap %lu Hz)\n",
               (unsigned long)hz_before, (unsigned long)tf_bus_hz(), host->name, (unsigned long)host->freq_max);
}

/* Counts a failed attempt; true when it is the one that calls for the downshift. */
static bool tf_note_error(const struct rt_mmcsd_req *req, bool read, bool write)
{
    rt_uint32_t now = tf_ms();
    const struct rt_mmcsd_data *data = req->data;
    if (read)
        ++tf.read_errors;
    else if (write)
        ++tf.write_errors;
    else
        ++tf.other_errors;
    tf.last_error_ms = now ? now : 1;
    tf.last_error_cmd = req->cmd->cmd_code;
    tf.last_error_arg = req->cmd->arg;
    tf.last_error_blks = data->blks;
    tf.last_cmd_err = req->cmd->err;
    tf.last_data_err = data->err;
    tf.last_stop_err = req->stop != RT_NULL ? req->stop->err : 0;
    tf.window_ms[tf.window_n % SD_TF_DOWNSHIFT_ERRORS] = now;
    ++tf.window_n;
    /* The oldest of the last SD_TF_DOWNSHIFT_ERRORS errors is the next slot of the ring. */
    return !tf.downshifted && tf.window_n >= SD_TF_DOWNSHIFT_ERRORS &&
           now - tf.window_ms[tf.window_n % SD_TF_DOWNSHIFT_ERRORS] <= SD_TF_DOWNSHIFT_WINDOW_MS;
}

void sd_tf_send_request(struct rt_mmcsd_host *host, struct rt_mmcsd_req *req)
{
    struct rt_mmcsd_data *data = req->data;
    rt_uint32_t code = req->cmd->cmd_code;
    bool block_read, write;
    unsigned attempt;

    if (data == RT_NULL || !tf_memory_card(host) || rt_interrupt_get_nest() != 0 || rt_thread_self() == RT_NULL ||
        !tf_bind(host))
    {
        __real_mmcsd_send_request(host, req);
        return;
    }
    block_read = (data->flags & DATA_DIR_READ) != 0 && (code == READ_SINGLE_BLOCK || code == READ_MULTIPLE_BLOCK);
    write = (data->flags & DATA_DIR_WRITE) != 0;
    if (block_read)
        ++tf.reads;
    else if (write)
        ++tf.writes;
    else
        ++tf.others;

    /* Recursive: rt_mmcsd_req_blk already holds it; the attempts, the recovery and a downshift stay under it. */
    mmcsd_host_lock(host);
    tf.active = rt_thread_self();
    for (attempt = 0;; ++attempt)
    {
        bool failed, downshift;
        rt_uint32_t state = 0xff;
        tf.dma_timeout = false;
        if (block_read)
            req->cmd->retries = 1;  /* one send per attempt: a re-send here comes after the recovery */
        __real_mmcsd_send_request(host, req);
        if (tf.dma_timeout)
        {
            /* The DMA never finished: the data is incomplete whatever the driver concluded. */
            ++tf.dma_timeouts;
            if (data->err == RT_EOK)
                data->err = -RT_ETIMEOUT;
        }
        failed = req->cmd->err != RT_EOK || data->err != RT_EOK || (req->stop != RT_NULL && req->stop->err != RT_EOK);
        if (!failed)
        {
            if (attempt != 0)
            {
                ++tf.retry_ok;
                if (tf_log_ok())
                    rt_kprintf("BOBO_SD read ok on retry %u (CMD%lu arg %lu x%lu, bus %lu Hz)\n", attempt,
                           (unsigned long)code, (unsigned long)req->cmd->arg, (unsigned long)data->blks,
                           (unsigned long)tf_bus_hz());
            }
            break;
        }
        downshift = tf_note_error(req, block_read, write);
        tf_recover();
        if (tf_log_ok())
            rt_kprintf("BOBO_SD %s error: CMD%lu arg %lu x%lu (cmd %ld data %ld stop %ld%s) at %lu Hz - controller "
                       "reset%s\n", block_read ? "read" : (write ? "write" : "data"), (unsigned long)code,
                       (unsigned long)req->cmd->arg, (unsigned long)data->blks, (long)req->cmd->err, (long)data->err,
                       (long)(req->stop != RT_NULL ? req->stop->err : 0), tf.dma_timeout ? ", DMA timeout" : "",
                       (unsigned long)tf_bus_hz(), block_read ? "" : " (not sent again here)");
        if (downshift)
        {
            char why[64];
            rt_snprintf(why, sizeof(why), "%u TF transfer errors within %u s", (unsigned)SD_TF_DOWNSHIFT_ERRORS,
                        (unsigned)(SD_TF_DOWNSHIFT_WINDOW_MS / 1000u));
            tf_apply_downshift(host, why);
        }
        if (!block_read)
            break;
        if (attempt >= SD_TF_READ_RETRIES)
        {
            ++tf.retry_gave_up;
            if (tf_log_ok())
                rt_kprintf("BOBO_SD read failed after %u attempts (CMD%lu arg %lu x%lu): the error goes up to FatFs\n",
                           attempt + 1, (unsigned long)code, (unsigned long)req->cmd->arg, (unsigned long)data->blks);
            break;
        }
        if (!tf_card_ready(host, &state))
        {
            ++tf.retry_gave_up;
            if (tf_log_ok())
                rt_kprintf("BOBO_SD read not sent again: the card %s (state %s) - the error goes up to FatFs\n",
                           state == 0xff ? "does not answer CMD13" : "is not back in tran", tf_state_name(state));
            break;
        }
        ++tf.retries;
        if (tf_log_ok())
            rt_kprintf("BOBO_SD read retry %u/%u (card %s, bus %lu Hz)\n", attempt + 1, (unsigned)SD_TF_READ_RETRIES,
                       tf_state_name(state), (unsigned long)tf_bus_hz());
    }
    tf.active = RT_NULL;
    mmcsd_host_unlock(host);
}

/* ---- console (hal/sifli/sd_mount.cpp: bobo_sd bus [slow|fast], bobo_sd health) -------------------------------- */
void bobo_sd_bus_print(void)
{
    rt_uint32_t now = tf_ms();
    struct rt_mmcsd_host *host = tf.host;
    if (host == RT_NULL)
    {
        rt_kprintf("BOBO_SD bus: no TF data transfer seen yet\n");
        return;
    }
    rt_kprintf("BOBO_SD bus: host %s clock %lu Hz (asked %lu, cap %lu; CLKCR 0x%08lx, HCLK %lu MHz) downshift=",
               host->name, (unsigned long)tf_bus_hz(), (unsigned long)host->io_cfg.clock,
               (unsigned long)host->freq_max, (unsigned long)tf.controller->CLKCR,
               (unsigned long)(HAL_RCC_GetHCLKFreq(CORE_ID_HCPU) / 1000000u));
    if (tf.downshifted)
        rt_kprintf("yes (%lu s ago, from %lu Hz)\n", (unsigned long)((now - tf.downshift_ms) / 1000u),
                   (unsigned long)tf.hz_before);
    else
        rt_kprintf("no (after %u errors within %u s)\n", (unsigned)SD_TF_DOWNSHIFT_ERRORS,
                   (unsigned)(SD_TF_DOWNSHIFT_WINDOW_MS / 1000u));
    rt_kprintf("BOBO_SD bus: transfers read %lu write %lu other %lu | errors read %lu write %lu other %lu "
               "(dma timeouts %lu)",
               (unsigned long)tf.reads, (unsigned long)tf.writes, (unsigned long)tf.others,
               (unsigned long)tf.read_errors, (unsigned long)tf.write_errors, (unsigned long)tf.other_errors,
               (unsigned long)tf.dma_timeouts);
    if (tf.last_error_ms)
        rt_kprintf(", last %lu s ago: CMD%lu arg %lu x%lu err %ld/%ld/%ld", (unsigned long)((now - tf.last_error_ms) / 1000u),
                   (unsigned long)tf.last_error_cmd, (unsigned long)tf.last_error_arg,
                   (unsigned long)tf.last_error_blks, (long)tf.last_cmd_err, (long)tf.last_data_err,
                   (long)tf.last_stop_err);
    rt_kprintf("\nBOBO_SD bus: read retries %lu (ok %lu, gave up %lu, max %u per read) | controller resets %lu, "
               "dma stopped %lu, CMD12 %lu, CMD13 failed %lu, dma-poll recoveries %lu\n",
               (unsigned long)tf.retries, (unsigned long)tf.retry_ok, (unsigned long)tf.retry_gave_up,
               (unsigned)SD_TF_READ_RETRIES, (unsigned long)tf.resets, (unsigned long)tf.dma_stopped,
               (unsigned long)tf.card_stops, (unsigned long)tf.status_failed, (unsigned long)tf.poll_recoveries);
}

/* 1: downshift now; 0: back to the card's own speed (a test aid). Shell thread: the bus lock keeps transfers out. */
int bobo_sd_bus_set_slow(int slow)
{
    struct rt_mmcsd_host *host = tf.host;
    if (host == RT_NULL)
        return -1;
    if (rt_interrupt_get_nest() != 0 || rt_thread_self() == RT_NULL)
        return -2;
    mmcsd_host_lock(host);
    if (slow && !tf.downshifted)
        tf_apply_downshift(host, "console");
    else if (!slow && tf.downshifted)
        tf_undo_downshift(host);
    mmcsd_host_unlock(host);
    return 0;
}
#endif
