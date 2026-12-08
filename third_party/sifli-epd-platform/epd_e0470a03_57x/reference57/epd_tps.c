/* SPDX-FileCopyrightText: 2026 SiFli Technologies(Nanjing) Co., Ltd
 * SPDX-License-Identifier: Apache-2.0
 * TPS65185 registers: TI SLVSAQ8G, section 8.6.
 */
#include <rtthread.h>
#include <rtdevice.h>
#include <board.h>
#include "epd_tps.h"
#include "bsp_epd_pmic.h"

#define DBG_TAG "epd.tps"
#define DBG_LVL DBG_ERROR
#include <rtdbg.h>

#define TPS_ADDR 0x68
#define REG_VADJ 0x02
#define REG_VCOM1 0x03
#define REG_VCOM2 0x04
#define REG_PG 0x0f
#define REG_REVID 0x10
#define PG_ALL_RAILS 0xfa

static struct rt_i2c_bus_device *bus;
static rt_bool_t configured;
static rt_bool_t powered;
static uint16_t saved_vcom_mv;
/* bobo-sifli SF-DISP: wake robustness. A wake right after a power-down failed on ~40 % of the reader's grey passes
 * in the 11-22 logs (I2C NAK on the first config write, or no power-good). sleep_tick = when WAKEUP last went low;
 * the next wake waits until the device has been asleep bobo_tps_min_sleep_ms, and a failed wake is retried
 * bobo_tps_retries times after bobo_tps_retry_sleep_ms of SLEEP. Counters for bobo_disp. */
static rt_tick_t sleep_tick;
volatile uint32_t bobo_tps_min_sleep_ms = 0;
volatile uint32_t bobo_tps_retries = 2;
volatile uint32_t bobo_tps_retry_sleep_ms = 30;
volatile uint32_t bobo_tps_wakes, bobo_tps_retried, bobo_tps_failed;

static rt_err_t read_reg(rt_uint8_t reg, rt_uint8_t *value)
{
    struct rt_i2c_msg msg[2] = {
        {.addr=TPS_ADDR, .flags=RT_I2C_WR, .len=1, .buf=&reg},
        {.addr=TPS_ADDR, .flags=RT_I2C_RD, .len=1, .buf=value},
    };
    return bus && rt_i2c_transfer(bus, msg, 2) == 2 ? RT_EOK : -RT_ERROR;
}

static rt_err_t write_checked(rt_uint8_t reg, rt_uint8_t value)
{
    rt_uint8_t data[2] = {reg, value}, actual = 0;
    struct rt_i2c_msg msg = {.addr=TPS_ADDR, .flags=RT_I2C_WR, .len=2, .buf=data};
    if (!bus || rt_i2c_transfer(bus, &msg, 1) != 1 ||
        read_reg(reg, &actual) != RT_EOK || actual != value)
    {
        LOG_E("register 0x%02x verify failed: want=%02x got=%02x", reg, value, actual);
        return -RT_ERROR;
    }
    return RT_EOK;
}

static rt_err_t restore_config(void)
{
    /* WAKEUP low resets volatile registers. Restore before PWRUP, never EEPROM. */
    if (write_checked(0x09, 0xb1) || write_checked(0x0a, 0x00) ||
        write_checked(0x0b, 0x4e) || write_checked(0x0c, 0x84) ||
        write_checked(REG_VADJ, 0x03) ||
        write_checked(REG_VCOM1, (saved_vcom_mv / 10) & 0xff) ||
        write_checked(REG_VCOM2, (saved_vcom_mv / 10) >> 8))
        return -RT_ERROR;
    configured = RT_TRUE;
    return RT_EOK;
}

rt_err_t tps_init(uint16_t vcom_mv)
{
    rt_uint8_t id = 0;
    struct rt_i2c_configuration cfg = {.mode=0, .addr=0, .timeout=500, .max_hz=400000};
    configured = powered = RT_FALSE;
    saved_vcom_mv = vcom_mv;
    rt_pin_mode(EPD_TPS_WAKEUP_PIN, PIN_MODE_OUTPUT);
    rt_pin_mode(EPD_TPS_PWRCOM_PIN, PIN_MODE_OUTPUT);
    rt_pin_mode(EPD_TPS_PWRUP_PIN, PIN_MODE_OUTPUT);
    rt_pin_write(EPD_TPS_PWRCOM_PIN, 0);
    rt_pin_write(EPD_TPS_PWRUP_PIN, 0);
    rt_thread_mdelay(150);
    rt_pin_write(EPD_TPS_WAKEUP_PIN, 0);
    rt_thread_mdelay(10);
    rt_pin_write(EPD_TPS_WAKEUP_PIN, 1);
    rt_thread_mdelay(10);

    bus = (struct rt_i2c_bus_device *)rt_device_find(EPD_TPS_I2C_DEVICE_NAME);
    if (!bus || rt_device_open((rt_device_t)bus,
        RT_DEVICE_FLAG_RDWR | RT_DEVICE_FLAG_INT_TX | RT_DEVICE_FLAG_INT_RX) != RT_EOK ||
        rt_i2c_configure(bus, &cfg) != RT_EOK || read_reg(REG_REVID, &id) != RT_EOK)
    {
        LOG_E("init failed on %s addr=0x68", EPD_TPS_I2C_DEVICE_NAME);
        return -RT_ERROR;
    }
    /* Preserve reference panel sequences: up VGL,VNEG,VGH,VPOS; reverse down.
     * Only volatile registers are written; never program the PMIC EEPROM. */
    if (!bsp_epd_pmic_supported(id))
    {
        LOG_E("unsupported PMIC REVID=0x%02x", id);
        return -RT_ERROR;
    }
    if (vcom_mv > 5110 || restore_config() != RT_EOK)
    {
        LOG_E("config failed, REVID=0x%02x", id);
        return -RT_ERROR;
    }
    configured = RT_TRUE;
    return RT_EOK;
}

rt_err_t tps_enter_sleep(void)
{
    rt_pin_write(EPD_TPS_PWRCOM_PIN, 0);
    rt_thread_mdelay(10);
    rt_pin_write(EPD_TPS_PWRUP_PIN, 0);
    powered = RT_FALSE;
    /* Finish the existing discharge interval before entering true SLEEP. */
    rt_thread_mdelay(150);
    rt_pin_write(EPD_TPS_WAKEUP_PIN, 0);
    sleep_tick = rt_tick_get(); /* bobo-sifli SF-DISP */
    configured = RT_FALSE;
    return RT_EOK;
}

/* bobo-sifli SF-DISP: waits until the device has slept `ms` since WAKEUP went low. */
static void sleep_at_least(uint32_t ms)
{
    rt_int32_t left = (rt_int32_t)(sleep_tick + rt_tick_from_millisecond(ms) - rt_tick_get());
    if (left > 0) rt_thread_delay(left);
}

static rt_err_t exit_sleep_once(void);

rt_err_t tps_exit_sleep(void)
{
    if (!bus) return -RT_ERROR;
    if (powered) return RT_EOK;
    ++bobo_tps_wakes;
    for (uint32_t attempt = 0;; ++attempt)
    {
        if (!configured)
            sleep_at_least(attempt ? bobo_tps_retry_sleep_ms : bobo_tps_min_sleep_ms);
        if (exit_sleep_once() == RT_EOK) return RT_EOK;
        if (attempt >= bobo_tps_retries)
        {
            ++bobo_tps_failed;
            return -RT_ERROR;
        }
        ++bobo_tps_retried;
    }
}

/* The vendor wake: WAKEUP, volatile config, PWRUP, power-good, VCOM. A failure leaves the device asleep. */
static rt_err_t exit_sleep_once(void)
{
    rt_uint8_t pg = 0;
    rt_tick_t start;
    if (!configured)
    {
        rt_pin_write(EPD_TPS_WAKEUP_PIN, 1);
        rt_thread_mdelay(10);
        if (restore_config() != RT_EOK)
        {
            tps_enter_sleep();
            return -RT_ERROR;
        }
    }
    start = rt_tick_get();
    rt_pin_write(EPD_TPS_PWRUP_PIN, 1);
    while ((rt_tick_get() - start) < rt_tick_from_millisecond(500))
    {
        if (read_reg(REG_PG, &pg) != RT_EOK) break;
        if ((pg & PG_ALL_RAILS) == PG_ALL_RAILS)
        {
            rt_pin_write(EPD_TPS_PWRCOM_PIN, 1);
            rt_thread_mdelay(10);
            powered = RT_TRUE;
            return RT_EOK;
        }
        rt_thread_mdelay(5);
    }
    LOG_E("power failed: PG=0x%02x; stopping high voltage", pg);
    tps_enter_sleep();
    return -RT_ERROR;
}
