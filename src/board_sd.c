/* TF card power-up before the SDK's first SDMMC2 probe (same sequence as
 * SiFli-EPD-Platform src/boards/board_sdcard.c, Apache-2.0): the board's
 * LPW5210 load switch feeds the card, then the bus pins are muxed to SD2. */
#include <rtdevice.h>
#include <rtthread.h>

#include "board.h"
#include "bsp_tf_card.h"

#ifdef BSP_USING_SDMMC2
static int bobo_tf_power_on(void)
{
    bsp_tf_card_setup_detect();
    rt_pin_mode(BSP_TF_DETECT_PIN, PIN_MODE_INPUT);
    bsp_tf_card_set_power(true);
    rt_thread_mdelay(BSP_TF_POWER_SETTLE_MS);
    bsp_tf_card_connect_bus();
    return RT_EOK;
}
INIT_PREV_EXPORT(bobo_tf_power_on);

/* Raw card-detect level (logged only; the mount waits for the SDK probe). */
int bobo_tf_detect_level(void) { return rt_pin_read(BSP_TF_DETECT_PIN); }
#else
int bobo_tf_detect_level(void) { return -1; }
#endif
