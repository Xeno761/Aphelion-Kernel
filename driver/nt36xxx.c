/*
 * Copyright (C) 2010 - 2022 Novatek, Inc.
 *
 * $Revision: 108741 $
 * $Date: 2022-11-21 10:31:27 +0800 (週一, 21 十一月 2022) $
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/gpio.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/ratelimit.h>
#include <linux/input/mt.h>
#include <linux/of_gpio.h>
#include <linux/of_irq.h>
#include "nt36xxx.h"

#if IS_ENABLED(NVT_DRM_PANEL_NOTIFY)
#include <drm/drm_panel.h>
#elif IS_ENABLED(NVT_MSM_DRM_NOTIFY)
#include <linux/msm_drm_notify.h>
#elif IS_ENABLED(NVT_FB_NOTIFY)
#include <linux/notifier.h>
#include <linux/fb.h>
#elif IS_ENABLED(NVT_EARLYSUSPEND_NOTIFY)
#include <linux/earlysuspend.h>
#elif IS_ENABLED(NVT_QCOM_PANEL_EVENT_NOTIFY)
#include <linux/soc/qcom/panel_event_notifier.h>
#elif IS_ENABLED(NVT_MTK_DRM_NOTIFY)
#include "mtk_panel_ext.h"
#include "mtk_disp_notify.h"
#endif
//+peridot-2133,fangzhihua.wt ,change,20240419, fix for TP chanrging state
#include <linux/power_supply.h> //for USB detect
//#if NVT_TOUCH_ESD_PROTECT
#include <linux/jiffies.h>
//#endif /* #if NVT_TOUCH_ESD_PROTECT */
//-peridot-2133,fangzhihua.wt ,change,20240419, fix for TP chanrging state

//+P98300AA1-2658,fangzhihua.wt,add,20240228, add tp info
#include <linux/hardware_info.h> 

//+ fangzhihua.wt,20240429,add Lenove DDA patch
#include <linux/string.h>
#include <linux/cdev.h>
#include <linux/uaccess.h>
#define PENRAW_DRIVER_NAME "lenovo_penraw_driver"
#define PENRAW_DEVICE_NAME "lenovo_penraw"
static const unsigned int MINOR_NUMBER_START = 0; /* the minor number starts at */
static const unsigned int NUMBER_MINOR_NUMBER = 1; /* the number of minor numbers */
static unsigned int major_number; /* the major number of the device */
/* ioctl for direct access */
static struct cdev penraw_char_dev; /* character device */
static struct class* penraw_char_dev_class = NULL; /* class object */
static struct lenovo_pen_info pen_buffer[LENOVO_MAX_BUFFER];
static unsigned char pen_report_num;
static unsigned char pen_frame_no;
static unsigned char pen_buffer_wp;
//- fangzhihua.wt,20240429,add Lenove DDA patch

#define DISP_ID0_DET (262+184)
#define DISP_ID1_DET (262+183)
//-P98300AA1-2658,fangzhihua.wt,add,20240228, add tp info
#if NVT_TOUCH_ESD_PROTECT
static struct delayed_work nvt_esd_check_work;
static struct workqueue_struct *nvt_esd_check_wq;
static unsigned long irq_timer = 0;
uint8_t esd_check = false;
uint8_t esd_retry = 0;
#endif /* #if NVT_TOUCH_ESD_PROTECT */

/*
 * Controller health watchdog (NVT_HEALTH_WATCHDOG).
 * Recovery requires repeated firmware-state or report faults.
 * An idle input stream alone is not a failure.
 */
#define NVT_HEALTH_PERIOD_MS    3000
#define NVT_HEALTH_COOLDOWN_MS  60000
#define NVT_HEALTH_MAX_RECOVER  3
#define NVT_HANDSHAKE_CONFIRM  3
#define NVT_WDT_CONFIRM        11
#define NVT_FAULT_GAP_MS       1000

static void nvt_health_check_func(struct work_struct *work);
static DECLARE_DELAYED_WORK(nvt_health_work, nvt_health_check_func);
static bool nvt_health_armed;
static unsigned int nvt_health_bad;
static unsigned int nvt_health_recoveries;
static unsigned long nvt_health_cooldown_until;
static unsigned long nvt_health_last_recovery;
#define NVT_HEALTH_HEALTHY_MS  600000  /* 10 min of health decays the cap */
static unsigned long nvt_health_activity;
static bool nvt_health_qualifying;
static unsigned long nvt_healthy_since;
static unsigned int nvt_raw_users;

enum nvt_recovery_reason {
	NVT_RECOVERY_NONE,
	NVT_RECOVERY_HEALTH,
	NVT_RECOVERY_HANDSHAKE,
	NVT_RECOVERY_WDT,
};

/* Cached under ts->lock; only IRQ entry/PM timeout counts need atomics. */
struct nvt_diagnostics {
	u64 packets, touch_frames, contact_frames, contacts, pen_frames;
	u64 stylus_status_frames, handshake_frames, wdt_frames;
	u64 spi_errors, checksum_errors, pen_errors, invalid_contacts;
	u64 inactive_drops, health_checks, health_failures;
	u64 recoveries, recovery_blocked, fw_successes, fw_failures;
	unsigned long last_valid, last_fault, last_probe;
	unsigned long handshake_samples[NVT_HANDSHAKE_CONFIRM];
	unsigned long wdt_samples[NVT_WDT_CONFIRM];
	unsigned int handshake_streak, wdt_streak, max_irq_lock_ms;
	uint8_t last_fw_state;
	bool fw_state_read;
	int last_health_ret, last_fw_ret;
	enum nvt_recovery_reason last_reason;
};
static struct nvt_diagnostics nvt_diag;
static atomic64_t nvt_irq_count = ATOMIC64_INIT(0);
static atomic64_t nvt_pm_timeouts = ATOMIC64_INIT(0);

#if NVT_TOUCH_EXT_PROC
extern int32_t nvt_extra_proc_init(void);
extern void nvt_extra_proc_deinit(void);
#endif

#if NVT_TOUCH_MP
extern int32_t nvt_mp_proc_init(void);
extern void nvt_mp_proc_deinit(void);
#endif

#if NVT_CUST_PROC_CMD
#if NVT_EDGE_REJECT
extern int32_t nvt_edge_reject_set(int32_t status);
#endif
#if NVT_EDGE_GRID_ZONE
extern int32_t nvt_edge_grid_zone_set(uint8_t deg, uint8_t dir, uint16_t y1, uint16_t y2);
#endif
#if NVT_PALM_MODE
extern int32_t nvt_game_mode_set(uint8_t status);
#endif
#if NVT_SUPPORT_PEN
extern int32_t nvt_support_pen_set(uint8_t status);
#endif
static struct delayed_work ts_restore_cmd_work;
/* Set after INIT_DELAYED_WORK; guards early firmware work. */
static bool nvt_restore_ready;
static atomic_t nvt_restore_retries = ATOMIC_INIT(0);
#endif

//+peridot-12531,fangzhihua.wt,20240821,fix large current after pogokeyboard close when TP gesture wakeup function is on.
bool hallup_to_enable = true;//hall up :enable; hall down:disable
EXPORT_SYMBOL_GPL(hallup_to_enable);
static bool hall_last_cover_state = false;  //true: close keyboard; false:open keyboard
extern void __attribute__ ((weak)) set_boe_tp_wakeup_flag(bool flag);
extern void __attribute__ ((weak)) set_tm_tp_wakeup_flag(bool flag);
extern void __attribute__ ((weak)) set_tm_paper_tp_wakeup_flag(bool flag);
//-peridot-12531,fangzhihua.wt,20240821,fix large current after pogokeyboard close when TP gesture wakeup function is on.

//+peridot-2133,fangzhihua.wt ,change,20240419, fix for TP chanrging state
extern int32_t nvt_set_charger(uint8_t charger_on_off);
//-peridot-2133,fangzhihua.wt ,change,20240419, fix for TP chanrging state

struct nvt_ts_data *ts;
//+penlink,fangzhihua.wt ,20240426,add patch
#if IS_ENABLED(NVT_PLATFORM_DRIVER)
static struct platform_device *nvt_ts_pdev;
#endif
//-penlink,fangzhihua.wt ,20240426,add patch

#if BOOT_UPDATE_FIRMWARE
static struct workqueue_struct *nvt_fwu_wq;
static unsigned long nvt_boot_fw_deadline;
static unsigned int nvt_fw_retries;
extern void Boot_Update_Firmware(struct work_struct *work);
#endif
#if WAKEUP_GESTURE
static bool nvt_irq_wake_enabled;
#endif

//+chklst-98554,fangzhihua.wt,add,20240338,add pinctrl to cs,irq,int
#ifdef CONFIG_SPI_CS_ONTROL
static struct pinctrl *nt36532_pinctrl;
static struct pinctrl_state *nt36532_spi_cs_high;
static struct pinctrl_state *nt36532_spi_cs_low;
static struct pinctrl_state *nt36532_int_active;
static struct pinctrl_state *nt36532_int_suspend;
static struct pinctrl_state *nt36532_rst_active;
static struct pinctrl_state *nt36532_rst_suspend;

/* +PERIDOT-12531,fangzhihua.wt,20240918,add to fix current is biger than that needed 1-2mA after screenoff then close keyboard */
//static struct pinctrl_state *nt36532_1p8v_en_high;  //63
static struct pinctrl_state *nt36532_1p8v_en_low;
//static struct pinctrl_state *nt36532_bias_n_en_high;  //186
static struct pinctrl_state *nt36532_bias_n_en_low;
//static struct pinctrl_state *nt36532_bias_p_en_high;   //187
static struct pinctrl_state *nt36532_bias_p_en_low;
/* -PERIDOT-12531,fangzhihua.wt,20240918,add to fix current is biger than that needed 1-2mA after screenoff then close keyboard */


/*+chklst-98554,fangzhihua.wt,add, 20240330, add pinctrl ID0 to control VDD 1.8V*/
static struct pinctrl_state *nt36532_gpio184_low;
static struct pinctrl_state *nt36532_gpio184_high;
/*-chklst-98554,fangzhihua.wt,add, 20240330, add pinctrl ID0 to control VDD 1.8V*/
#endif
//-chklst-98554,fangzhihua.wt,add,20240338,add pinctrl to cs,irq,int

#if IS_ENABLED(NVT_DRM_PANEL_NOTIFY)
static struct drm_panel *active_panel;
static int nvt_drm_panel_notifier_callback(struct notifier_block *self, unsigned long event, void *data);
#elif IS_ENABLED(NVT_MSM_DRM_NOTIFY)
static int nvt_drm_notifier_callback(struct notifier_block *self, unsigned long event, void *data);
#elif IS_ENABLED(NVT_FB_NOTIFY)
static int nvt_fb_notifier_callback(struct notifier_block *self, unsigned long event, void *data);
#elif IS_ENABLED(NVT_EARLYSUSPEND_NOTIFY)
static void nvt_ts_early_suspend(struct early_suspend *h);
static void nvt_ts_late_resume(struct early_suspend *h);
#elif IS_ENABLED(NVT_QCOM_PANEL_EVENT_NOTIFY)
static struct drm_panel *active_panel;
static void *notifier_cookie;
static void nvt_panel_notifier_callback(enum panel_event_notifier_tag tag,
		struct panel_event_notification *event, void *client_data);
#elif IS_ENABLED(NVT_MTK_DRM_NOTIFY)
static int nvt_mtk_drm_notifier_callback(struct notifier_block *nb,
		unsigned long event, void *data);
#endif

uint32_t ENG_RST_ADDR  = 0x7FFF80;
uint32_t SPI_RD_FAST_ADDR = 0;	//read from dtsi

//+P98300AA1-2658,fangzhihua.wt,add,20240228, add tp info
int gpio_183;
int gpio_184;
//-P98300AA1-2658,fangzhihua.wt,add,20240228, add tp info

//+peridot-10940,fangzhihua.wt,20240611,fix TP no function after fast suspend/resume or resume with screen unlock
struct tag_bootmode {
	u32 size;
	u32 tag;
	u32 bootmode;
	u32 boottype;
};
//-peridot-10940,fangzhihua.wt,20240611,fix TP no function after fast suspend/resume or resume with screen unlock

#if TOUCH_KEY_NUM > 0
const uint16_t touch_key_array[TOUCH_KEY_NUM] = {
	KEY_BACK,
	KEY_HOME,
	KEY_MENU
};
#endif

#if WAKEUP_GESTURE
const uint16_t gesture_key_array[] = {
	KEY_POWER,  //GESTURE_WORD_C
	KEY_POWER,  //GESTURE_WORD_W
	KEY_POWER,  //GESTURE_WORD_V
	KEY_POWER,  //GESTURE_DOUBLE_CLICK
	KEY_POWER,  //GESTURE_WORD_Z
	KEY_POWER,  //GESTURE_WORD_M
	KEY_POWER,  //GESTURE_WORD_O
	KEY_POWER,  //GESTURE_WORD_e
	KEY_POWER,  //GESTURE_WORD_S
	KEY_POWER,  //GESTURE_SLIDE_UP
	KEY_POWER,  //GESTURE_SLIDE_DOWN
	KEY_POWER,  //GESTURE_SLIDE_LEFT
	KEY_POWER,  //GESTURE_SLIDE_RIGHT
};
#endif

#ifdef CONFIG_MTK_SPI
const struct mt_chip_conf spi_ctrdata = {
	.setuptime = 25,
	.holdtime = 25,
	.high_time = 5,	/* 10MHz (SPI_SPEED=100M / (high_time+low_time(10ns)))*/
	.low_time = 5,
	.cs_idletime = 2,
	.ulthgh_thrsh = 0,
	.cpol = 0,
	.cpha = 0,
	.rx_mlsb = 1,
	.tx_mlsb = 1,
	.tx_endian = 0,
	.rx_endian = 0,
	.com_mod = DMA_TRANSFER,
	.pause = 0,
	.finish_intr = 1,
	.deassert = 0,
	.ulthigh = 0,
	.tckdly = 0,
};
#endif

#ifdef CONFIG_SPI_MT65XX
const struct mtk_chip_config spi_ctrdata = {
    .rx_mlsb = 1,
    .tx_mlsb = 1,
    .cs_pol = 0,
};
#endif
//+peridot-12531,fangzhihua.wt,20240822,fix large current after pogokeyboard close when TP gesture wakeup function is on.
/*static*/ uint8_t bTouchIsAwake = 0;  //share with hall
EXPORT_SYMBOL_GPL(bTouchIsAwake);

extern bool bDoubleWakeupflag;
//-peridot-12531,fangzhihua.wt,20240822,fix large current after pogokeyboard close when TP gesture wakeup function is on.

//+chklst-98554,fangzhihua.wt,add,20240338,add pinctrl to cs,irq,int
#ifdef CONFIG_SPI_CS_ONTROL
void nvt_set_cs(u8 val);  //fangzhihua.wt
EXPORT_SYMBOL_GPL(nvt_set_cs);

/* +PERIDOT-12531,fangzhihua.wt,20240918,add to fix current is biger than that needed 1-2mA after screenoff then close keyboard */
void hall_close_tp_poweroff(void);   //screenoff, then close keyboard, hall to poweroff TP using pinctrl
EXPORT_SYMBOL_GPL(hall_close_tp_poweroff);
/* -PERIDOT-12531,fangzhihua.wt,20240918,add to fix current is biger than that needed 1-2mA after screenoff then close keyboard */

int nt36532_ts_gpio_active(void);
int nt36532_ts_gpio_suspend(void);
#endif

static DEFINE_MUTEX(nvt_lifecycle_lock);
//-chklst-98554,fangzhihua.wt,add,20240338,add pinctrl to cs,irq,int

/*******************************************************
Description:
	Novatek touchscreen irq enable/disable function.

return:
	n.a.
*******************************************************/
static void nvt_irq_enable(bool enable)
{
	struct irq_desc *desc;

	if (enable) {
		if (!ts->irq_enabled) {
			enable_irq(ts->client->irq);
			ts->irq_enabled = true;
		}
	} else {
		if (ts->irq_enabled) {
			/* Recovery may hold ts->lock or run in this threaded IRQ. */
			disable_irq_nosync(ts->client->irq);
			ts->irq_enabled = false;
		}
	}

	desc = irq_to_desc(ts->client->irq);
	NVT_LOG("enable=%d, desc->depth=%d\n", enable, desc->depth);
}

#if WAKEUP_GESTURE
static void nvt_irq_wake_disable(void)
{
	int __maybe_unused ret;

	if (!nvt_irq_wake_enabled)
		return;
	ret = disable_irq_wake(ts->client->irq);
	if (ret)
		NVT_ERR("disable IRQ wake failed: %d\n", ret);
	else
		nvt_irq_wake_enabled = false;
}
#endif

void nvt_release_contacts(void)
{
#if MT_PROTOCOL_B
	unsigned int i;
#endif

	lockdep_assert_held(&ts->lock);
#if MT_PROTOCOL_B
	for (i = 0; i < ts->max_touch_num; i++) {
		input_mt_slot(ts->input_dev, i);
		input_report_abs(ts->input_dev, ABS_MT_TOUCH_MAJOR, 0);
		input_report_abs(ts->input_dev, ABS_MT_PRESSURE, 0);
		input_mt_report_slot_state(ts->input_dev, MT_TOOL_FINGER, 0);
	}
#endif
	input_report_key(ts->input_dev, BTN_TOUCH, 0);
#if !MT_PROTOCOL_B
	input_mt_sync(ts->input_dev);
#endif
	input_sync(ts->input_dev);
	ts->prev_press_mask = 0;
	if (ts->pen_support && ts->pen_input_dev) {
		input_report_abs(ts->pen_input_dev, ABS_X, 0);
		input_report_abs(ts->pen_input_dev, ABS_Y, 0);
		input_report_abs(ts->pen_input_dev, ABS_PRESSURE, 0);
		input_report_abs(ts->pen_input_dev, ABS_TILT_X, 0);
		input_report_abs(ts->pen_input_dev, ABS_TILT_Y, 0);
		input_report_abs(ts->pen_input_dev, ABS_DISTANCE, 0);
		input_report_key(ts->pen_input_dev, BTN_TOUCH, 0);
		input_report_key(ts->pen_input_dev, BTN_TOOL_PEN, 0);
		input_report_key(ts->pen_input_dev, BTN_STYLUS, 0);
		input_report_key(ts->pen_input_dev, BTN_STYLUS2, 0);
		input_sync(ts->pen_input_dev);
	}
	ts->pen_was_active = false;
}

#if BOOT_UPDATE_FIRMWARE
static void nvt_queue_fw_update(unsigned int delay_ms)
{
	unsigned long delay = msecs_to_jiffies(delay_ms);
	unsigned long now = jiffies;

	/* An early screen cycle must not bypass the stock cold-boot delay. */
	if (time_before(now, nvt_boot_fw_deadline))
		delay = max(delay, nvt_boot_fw_deadline - now);
	if (nvt_fwu_wq)
		mod_delayed_work(nvt_fwu_wq, &ts->nvt_fwu_work, delay);
}
#endif

void nvt_reset_health_evidence(void)
{
	lockdep_assert_held(&ts->lock);
	nvt_health_bad = 0;
	nvt_diag.handshake_streak = 0;
	nvt_diag.wdt_streak = 0;
	nvt_health_qualifying = false;
}

static bool nvt_begin_recovery_locked(enum nvt_recovery_reason reason)
{
	unsigned long now = jiffies;

	lockdep_assert_held(&ts->lock);
	if (!bTouchIsAwake || !nvt_health_armed || ts->fw_update_stat != 1 || nvt_raw_users)
		return false;
#if NVT_PM_WAIT_BUS_RESUME_COMPLETE
	if (ts->dev_pm_suspend)
		return false;
#endif
#if BOOT_UPDATE_FIRMWARE
	if (!nvt_fwu_wq)
		return false;
#else
	return false;
#endif
	/* A zero-initialized deadline is not active before the first incident. */
	if (nvt_health_recoveries >= NVT_HEALTH_MAX_RECOVER ||
	    (nvt_health_recoveries && time_before(now, nvt_health_cooldown_until))) {
		nvt_diag.recovery_blocked++;
		return false;
	}
	nvt_health_recoveries++;
	nvt_health_last_recovery = now;
	nvt_health_cooldown_until = now + msecs_to_jiffies(NVT_HEALTH_COOLDOWN_MS);
	nvt_reset_health_evidence();
	nvt_diag.recoveries++;
	nvt_diag.last_reason = reason;
	nvt_diag.last_fault = now;
	WRITE_ONCE(ts->fw_update_stat, 0);
	nvt_irq_enable(false);
	nvt_release_contacts();
	NVT_LOG("runtime recovery reason=%u, budget=%u/%u\n",
		reason, nvt_health_recoveries, NVT_HEALTH_MAX_RECOVER);
	return true;
}

void nvt_fw_update_complete(int ret)
{
	lockdep_assert_held(&ts->lock);
	if (!bTouchIsAwake)
		return;
#if NVT_PM_WAIT_BUS_RESUME_COMPLETE
	if (ts->dev_pm_suspend)
		return;
#endif
	if (!ret && ts->fw_update_stat != 1)
		ret = -EIO;
	nvt_reset_health_evidence();
	nvt_diag.last_fw_ret = ret;
	if (ret) {
		nvt_diag.fw_failures++;
		nvt_diag.last_fault = jiffies;
		WRITE_ONCE(ts->fw_update_stat, 0);
		nvt_irq_enable(false);
		nvt_release_contacts();
#if BOOT_UPDATE_FIRMWARE
		if (++nvt_fw_retries < 3)
			nvt_queue_fw_update(1000);
#endif
		NVT_ERR("firmware not ready: %d; input remains disabled\n", ret);
		return;
	}
#if BOOT_UPDATE_FIRMWARE
	nvt_fw_retries = 0;
#endif
	nvt_diag.fw_successes++;
	/* A verified controller can be probed even if its first IRQ is lost. */
	WRITE_ONCE(nvt_health_activity, 1);
	nvt_irq_enable(true);
	nvt_schedule_restore_cmd();
}

int nvt_health_proc_show(struct seq_file *m, void *v)
{
	unsigned long now;
	unsigned int cooldown_ms = 0;
	bool bus_suspended = false;

	if (mutex_lock_interruptible(&ts->lock))
		return -ERESTARTSYS;
	now = jiffies;
#if NVT_PM_WAIT_BUS_RESUME_COMPLETE
	bus_suspended = ts->dev_pm_suspend;
#endif
	if (nvt_health_recoveries && time_before(now, nvt_health_cooldown_until))
		cooldown_ms = jiffies_to_msecs(nvt_health_cooldown_until - now);
	/* No SPI, mode changes, counter resets or firmware commands on read. */
	seq_printf(m, "format=1 awake=%u bus_suspended=%u irq_enabled=%u fw_ready=%u\n",
		bTouchIsAwake, bus_suspended, ts->irq_enabled, ts->fw_update_stat == 1);
	seq_printf(m, "game_mode=%u pen_mode=%u fw_pen_state=%u raw_sessions=%u\n",
		ts->game_mode_state, ts->pen_state, ts->fw_pen_state, nvt_raw_users);
	seq_printf(m, "irq_entries=%lld pm_timeouts=%lld max_irq_lock_ms=%u\n",
		(long long)atomic64_read(&nvt_irq_count),
		(long long)atomic64_read(&nvt_pm_timeouts), nvt_diag.max_irq_lock_ms);
	seq_printf(m, "packets=%llu touch_frames=%llu contact_frames=%llu contacts=%llu pen_frames=%llu\n",
		nvt_diag.packets, nvt_diag.touch_frames, nvt_diag.contact_frames,
		nvt_diag.contacts, nvt_diag.pen_frames);
	seq_printf(m, "spi_errors=%llu checksum_errors=%llu pen_errors=%llu invalid_contacts=%llu inactive_drops=%llu\n",
		nvt_diag.spi_errors, nvt_diag.checksum_errors, nvt_diag.pen_errors,
		nvt_diag.invalid_contacts, nvt_diag.inactive_drops);
	seq_printf(m, "handshake_frames=%llu wdt_frames=%llu stylus_status_frames=%llu handshake_streak=%u wdt_streak=%u\n",
		nvt_diag.handshake_frames, nvt_diag.wdt_frames, nvt_diag.stylus_status_frames,
		nvt_diag.handshake_streak, nvt_diag.wdt_streak);
	seq_printf(m, "health_checks=%llu health_failures=%llu last_health_ret=%d state_read_ok=%u fw_state=0x%02x bad_streak=%u\n",
		nvt_diag.health_checks, nvt_diag.health_failures, nvt_diag.last_health_ret,
		nvt_diag.fw_state_read, nvt_diag.last_fw_state, nvt_health_bad);
	seq_printf(m, "recoveries=%llu recovery_blocked=%llu budget_used=%u budget_max=%u cooldown_ms=%u last_reason=%u\n",
		nvt_diag.recoveries, nvt_diag.recovery_blocked, nvt_health_recoveries,
		NVT_HEALTH_MAX_RECOVER, cooldown_ms, nvt_diag.last_reason);
	seq_puts(m, "reason_codes=0:none,1:health,2:handshake,3:wdt\n");
	seq_printf(m, "fw_completions_ok=%llu fw_completions_failed=%llu last_fw_ret=%d\n",
		nvt_diag.fw_successes, nvt_diag.fw_failures, nvt_diag.last_fw_ret);
	seq_printf(m, "last_valid_ms_ago=%ld last_probe_ms_ago=%ld\n",
		nvt_diag.touch_frames ? (long)jiffies_to_msecs(now - nvt_diag.last_valid) : -1L,
		nvt_diag.health_checks ? (long)jiffies_to_msecs(now - nvt_diag.last_probe) : -1L);
	mutex_unlock(&ts->lock);
	return 0;
}

/*******************************************************
Description:
	Novatek touchscreen spi read/write core function.

return:
	Executive outcomes. 0---succeed.
*******************************************************/
static inline int32_t spi_read_write(struct spi_device *client, uint8_t *buf, size_t len , NVT_SPI_RW rw)
{
	struct spi_message m;
	struct spi_transfer t = {
		.len    = len,
	};

	switch (rw) {
		case NVTREAD:
			ts->xbuf[0] = buf[0];
			memset(ts->xbuf + 1, 0, len - 1 + DUMMY_BYTES);
			t.tx_buf = ts->xbuf;
			t.rx_buf = ts->rbuf;
			t.len    = (len + DUMMY_BYTES);
			break;

		case NVTWRITE:
			memcpy(ts->xbuf, buf, len);
			t.tx_buf = ts->xbuf;
			break;
	}

	spi_message_init(&m);
	spi_message_add_tail(&t, &m);
	return spi_sync(client, &m);
}

/*******************************************************
Description:
	Novatek touchscreen spi read function.

return:
	Executive outcomes. 2---succeed. -5---I/O error
*******************************************************/
int32_t CTP_SPI_READ(struct spi_device *client, uint8_t *buf, uint16_t len)
{
	int32_t ret = -1;
	int32_t retries = 0;

	if (!buf || !len || len + DUMMY_BYTES > NVT_READ_LEN)
		return -EINVAL;
	mutex_lock(&ts->xbuf_lock);

	buf[0] = SPI_READ_MASK(buf[0]);

	while (retries < 5) {
		ret = spi_read_write(client, buf, len, NVTREAD);
		if (ret == 0) break;
		retries++;
	}

	if (unlikely(retries == 5)) {
		pr_err_ratelimited("[NVT-ts] SPI read failed: %d\n", ret);
		ret = -EIO;
	} else {
		memcpy((buf+1), (ts->rbuf+2), (len-1));
	}

	mutex_unlock(&ts->xbuf_lock);

	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen spi write function.

return:
	Executive outcomes. 1---succeed. -5---I/O error
*******************************************************/
int32_t CTP_SPI_WRITE(struct spi_device *client, uint8_t *buf, uint16_t len)
{
	int32_t ret = -1;
	int32_t retries = 0;

	if (!buf || !len || len + DUMMY_BYTES > NVT_XBUF_LEN)
		return -EINVAL;
	mutex_lock(&ts->xbuf_lock);

	buf[0] = SPI_WRITE_MASK(buf[0]);

	while (retries < 5) {
		ret = spi_read_write(client, buf, len, NVTWRITE);
		if (ret == 0)	break;
		retries++;
	}

	if (unlikely(retries == 5)) {
		pr_err_ratelimited("[NVT-ts] SPI write failed: %d\n", ret);
		ret = -EIO;
	}

	mutex_unlock(&ts->xbuf_lock);

	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen set index/page/addr address.

return:
	Executive outcomes. 0---succeed. -5---access fail.
*******************************************************/
void nvt_invalidate_page_cache(void)
{
	if (ts)
		ts->cached_page_valid = false;
}

int32_t nvt_set_page(uint32_t addr)
{
	uint8_t buf[4] = {0};
	uint32_t page = addr >> 7;
	int32_t ret;

	if (ts->cached_page_valid && ts->cached_page == page)
		return 0;

	buf[0] = 0xFF;	//set index/page/addr command
	buf[1] = (addr >> 15) & 0xFF;
	buf[2] = (addr >> 7) & 0xFF;

	ret = CTP_SPI_WRITE(ts->client, buf, 3);
	if (!ret) {
		ts->cached_page = page;
		ts->cached_page_valid = true;
	} else {
		ts->cached_page_valid = false;
	}
	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen write data to specify address.

return:
	Executive outcomes. 0---succeed. -5---access fail.
*******************************************************/
int32_t nvt_write_addr(uint32_t addr, uint8_t data)
{
	int32_t ret = 0;
	uint8_t buf[4] = {0};

	/* Direct page write bypasses nvt_set_page(); invalidate cache first. */
	ts->cached_page_valid = false;

	//---set xdata index---
	buf[0] = 0xFF;	//set index/page/addr command
	buf[1] = (addr >> 15) & 0xFF;
	buf[2] = (addr >> 7) & 0xFF;
	ret = CTP_SPI_WRITE(ts->client, buf, 3);
	if (ret) {
		NVT_ERR("set page 0x%06X failed, ret = %d\n", addr, ret);
		return ret;
	}

	//---write data to index---
	buf[0] = addr & (0x7F);
	buf[1] = data;
	ret = CTP_SPI_WRITE(ts->client, buf, 2);
	if (ret) {
		NVT_ERR("write data to 0x%06X failed, ret = %d\n", addr, ret);
		return ret;
	}

	ts->cached_page = addr >> 7;
	ts->cached_page_valid = true;

	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen read value to specific register.

return:
	Executive outcomes. 0---succeed. -5---access fail.
*******************************************************/
int32_t nvt_read_reg(nvt_ts_reg_t reg, uint8_t *val)
{
	int32_t ret = 0;
	uint32_t addr = 0;
	uint8_t mask = 0;
	uint8_t shift = 0;
	uint8_t buf[8] = {0};
	uint8_t temp = 0;

	addr = reg.addr;
	mask = reg.mask;
	/* get shift */
	temp = reg.mask;
	shift = 0;
	while (1) {
		if ((temp >> shift) & 0x01)
			break;
		if (shift == 8) {
			NVT_ERR("mask all bits zero!\n");
			ret = -1;
			break;
		}
		shift++;
	}
	/* read the byte of the register is in */
	nvt_set_page(addr);
	buf[0] = addr & 0xFF;
	buf[1] = 0x00;
	ret = CTP_SPI_READ(ts->client, buf, 2);
	if (ret < 0) {
		NVT_ERR("CTP_SPI_READ failed!(%d)\n", ret);
		goto nvt_read_register_exit;
	}
	/* get register's value in its field of the byte */
	*val = (buf[1] & mask) >> shift;

nvt_read_register_exit:
	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen clear status & enable fw crc function.

return:
	N/A.
*******************************************************/
void nvt_fw_crc_enable(void)
{
	uint8_t buf[8] = {0};

	//---set xdata index to EVENT BUF ADDR---
	nvt_set_page(ts->mmap->EVENT_BUF_ADDR);

	//---clear fw reset status---
	buf[0] = EVENT_MAP_RESET_COMPLETE & (0x7F);
	buf[1] = 0x00;
	buf[2] = 0x00;
	buf[3] = 0x00;
	buf[4] = 0x00;
	buf[5] = 0x00;
	buf[6] = 0x00;
	CTP_SPI_WRITE(ts->client, buf, 7);

	//---enable fw crc---
	buf[0] = EVENT_MAP_HOST_CMD & (0x7F);
	buf[1] = 0xAE;	//enable fw crc command
	buf[2] = 0x00;
	CTP_SPI_WRITE(ts->client, buf, 3);
}

/*******************************************************
Description:
	Novatek touchscreen set boot ready function.

return:
	N/A.
*******************************************************/
void nvt_boot_ready(void)
{
	//---write BOOT_RDY status cmds---
	nvt_write_addr(ts->mmap->BOOT_RDY_ADDR, 1);

	mdelay(5);

	if (ts->hw_crc == HWCRC_NOSUPPORT) {
		//---write BOOT_RDY status cmds---
		nvt_write_addr(ts->mmap->BOOT_RDY_ADDR, 0);

		//---write POR_CD cmds---
		nvt_write_addr(ts->mmap->POR_CD_ADDR, 0xA0);
	}
}

/*******************************************************
Description:
	Novatek touchscreen enable auto copy mode function.

return:
	N/A.
*******************************************************/
void nvt_tx_auto_copy_mode(void)
{
	if (ts->auto_copy == CHECK_SPI_DMA_TX_INFO) {
		//---write TX_AUTO_COPY_EN cmds---
		nvt_write_addr(ts->mmap->TX_AUTO_COPY_EN, 0x69);
	} else if (ts->auto_copy == CHECK_TX_AUTO_COPY_EN) {
		//---write SPI_MST_AUTO_COPY cmds---
		nvt_write_addr(ts->mmap->TX_AUTO_COPY_EN, 0x56);
	}

	NVT_ERR("tx auto copy mode %d enable\n", ts->auto_copy);
}

/*******************************************************
Description:
	Novatek touchscreen check spi dma tx info function.

return:
	Executive outcomes. 0---succeed. -1---fail.
*******************************************************/
int32_t nvt_check_spi_dma_tx_info(void)
{
	uint8_t buf[8] = {0};
	int32_t i = 0;
	const int32_t retry = 200;

	if (ts->mmap->SPI_DMA_TX_INFO == 0) {
		NVT_ERR("error, SPI_DMA_TX_INFO = 0\n");
		return -1;
	}

	for (i = 0; i < retry; i++) {
		//---set xdata index to SPI_DMA_TX_INFO---
		nvt_set_page(ts->mmap->SPI_DMA_TX_INFO);

		//---read spi dma status---
		buf[0] = ts->mmap->SPI_DMA_TX_INFO & 0x7F;
		buf[1] = 0xFF;
		CTP_SPI_READ(ts->client, buf, 2);

		if (buf[1] == 0x00)
			break;

		usleep_range(1000, 1000);
	}

	if (i >= retry) {
		NVT_ERR("failed, i=%d, buf[1]=0x%02X\n", i, buf[1]);
		return -1;
	} else {
		return 0;
	}
}

/*******************************************************
Description:
	Novatek touchscreen check tx auto copy state function.

return:
	Executive outcomes. 0---succeed. -1---fail.
*******************************************************/
int32_t nvt_check_tx_auto_copy(void)
{
	uint8_t buf[8] = {0};
	int32_t i = 0;
	const int32_t retry = 200;

	if (ts->mmap->TX_AUTO_COPY_EN == 0) {
		NVT_ERR("error, TX_AUTO_COPY_EN = 0\n");
		return -1;
	}

	for (i = 0; i < retry; i++) {
		//---set xdata index to SPI_MST_AUTO_COPY---
		nvt_set_page(ts->mmap->TX_AUTO_COPY_EN);

		//---read auto copy status---
		buf[0] = ts->mmap->TX_AUTO_COPY_EN & 0x7F;
		buf[1] = 0xFF;
		CTP_SPI_READ(ts->client, buf, 2);

		if (buf[1] == 0x00)
			break;

		usleep_range(1000, 1000);
	}

	if (i >= retry) {
		NVT_ERR("failed, i=%d, buf[1]=0x%02X\n", i, buf[1]);
		return -1;
	} else {
		return 0;
	}
}

/*******************************************************
Description:
	Novatek touchscreen wait auto copy finished function.

return:
	Executive outcomes. 0---succeed. -1---fail.
*******************************************************/
int32_t nvt_wait_auto_copy(void)
{
	if (ts->auto_copy == CHECK_SPI_DMA_TX_INFO) {
		return nvt_check_spi_dma_tx_info();
	} else if (ts->auto_copy == CHECK_TX_AUTO_COPY_EN) {
		return nvt_check_tx_auto_copy();
	} else {
		NVT_ERR("failed, not support mode %d!\n", ts->auto_copy);
		return -1;
	}
}

/*******************************************************
Description:
	Novatek touchscreen eng reset cmd
    function.

return:
	n.a.
*******************************************************/
void nvt_eng_reset(void)
{
	//---eng reset cmds to ENG_RST_ADDR---
	nvt_write_addr(ENG_RST_ADDR, 0x5A);

	mdelay(1);	//wait tMCU_Idle2TP_REX_Hi after TP_RST
}

/*******************************************************
Description:
	Novatek touchscreen reset MCU
    function.

return:
	n.a.
*******************************************************/
void nvt_sw_reset(void)
{
	//---software reset cmds to SWRST_SIF_ADDR---
	nvt_write_addr(ts->swrst_sif_addr, 0x55);

	msleep(10);
}

/*******************************************************
Description:
	Novatek touchscreen reset MCU then into idle mode
    function.

return:
	n.a.
*******************************************************/
void nvt_sw_reset_idle(void)
{
	//---MCU idle cmds to SWRST_SIF_ADDR---
	nvt_write_addr(ts->swrst_sif_addr, 0xAA);
	nvt_invalidate_page_cache();

	msleep(15);
}

/*******************************************************
Description:
	Novatek touchscreen reset MCU (boot) function.

return:
	n.a.
*******************************************************/
void nvt_bootloader_reset(void)
{
	//---reset cmds to SWRST_SIF_ADDR---
	nvt_write_addr(ts->swrst_sif_addr, 0x69);
	nvt_invalidate_page_cache();

	mdelay(5);	//wait tBRST2FR after Bootload RST

	if (SPI_RD_FAST_ADDR) {
		/* disable SPI_RD_FAST */
		nvt_write_addr(SPI_RD_FAST_ADDR, 0x00);
	}
	nvt_invalidate_page_cache();

	NVT_LOG("end\n");
}

/*******************************************************
Description:
	Novatek touchscreen clear FW status function.

return:
	Executive outcomes. 0---succeed. -1---fail.
*******************************************************/
int32_t nvt_clear_fw_status(void)
{
	uint8_t buf[8] = {0};
	int32_t i = 0;
	const int32_t retry = 20;

	for (i = 0; i < retry; i++) {
		//---set xdata index to EVENT BUF ADDR---
		nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE);

		//---clear fw status---
		buf[0] = EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE;
		buf[1] = 0x00;
		CTP_SPI_WRITE(ts->client, buf, 2);

		//---read fw status---
		buf[0] = EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE;
		buf[1] = 0xFF;
		CTP_SPI_READ(ts->client, buf, 2);

		if (buf[1] == 0x00)
			break;

		usleep_range(10000, 10000);
	}

	if (i >= retry) {
		NVT_ERR("failed, i=%d, buf[1]=0x%02X\n", i, buf[1]);
		return -1;
	} else {
		return 0;
	}
}

/*******************************************************
Description:
	Novatek touchscreen check FW status function.

return:
	Executive outcomes. 0---succeed. -1---failed.
*******************************************************/
int32_t nvt_check_fw_status(void)
{
	uint8_t buf[8] = {0};
	int32_t i = 0;
	const int32_t retry = 50;

	usleep_range(20000, 20000);

	for (i = 0; i < retry; i++) {
		//---set xdata index to EVENT BUF ADDR---
		nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE);

		//---read fw status---
		buf[0] = EVENT_MAP_HANDSHAKING_or_SUB_CMD_BYTE;
		buf[1] = 0x00;
		CTP_SPI_READ(ts->client, buf, 2);

		if ((buf[1] & 0xF0) == 0xA0)
			break;

		usleep_range(10000, 10000);
	}

	if (i >= retry) {
		NVT_ERR("failed, i=%d, buf[1]=0x%02X\n", i, buf[1]);
		return -1;
	} else {
		return 0;
	}
}

/*******************************************************
Description:
	Novatek touchscreen check FW reset state function.

return:
	Executive outcomes. 0---succeed. -1---failed.
*******************************************************/
int32_t nvt_check_fw_reset_state(RST_COMPLETE_STATE check_reset_state)
{
	uint8_t buf[8] = {0};
	int32_t ret = 0;
	int32_t retry = 0;
	int32_t retry_max = (check_reset_state == RESET_STATE_INIT) ? 10 : 100;

	//---set xdata index to EVENT BUF ADDR---
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_RESET_COMPLETE);
	if (ret < 0)
		return ret;

	while (1) {
		//---read reset state---
		buf[0] = EVENT_MAP_RESET_COMPLETE;
		buf[1] = 0x00;
		ret = CTP_SPI_READ(ts->client, buf, 6);
		if (ret < 0)
			return ret;

		if ((buf[1] >= check_reset_state) && (buf[1] <= RESET_STATE_MAX)) {
			ret = 0;
			break;
		}

		retry++;
		if(unlikely(retry > retry_max)) {
			NVT_ERR("error, retry=%d, buf[1]=0x%02X, 0x%02X, 0x%02X, 0x%02X, 0x%02X\n",
				retry, buf[1], buf[2], buf[3], buf[4], buf[5]);
			ret = -ETIMEDOUT;
			break;
		}

		usleep_range(10000, 10000);
	}

	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen get firmware related information
	function.

return:
	Executive outcomes. 0---success. -1---fail.
*******************************************************/
int32_t nvt_get_fw_info(void)
{
	uint8_t buf[64] = {0};
	uint32_t retry_count = 0;
	int32_t ret = 0;

info_retry:
	//---set xdata index to EVENT BUF ADDR---
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_FWINFO);
	if (ret < 0)
		return ret;

	//---read fw info---
	buf[0] = EVENT_MAP_FWINFO;
	ret = CTP_SPI_READ(ts->client, buf, 39);
	if (ret < 0)
		return ret;
	if ((buf[1] + buf[2]) != 0xFF) {
		NVT_ERR("FW info is broken! fw_ver=0x%02X, ~fw_ver=0x%02X\n", buf[1], buf[2]);
		if (retry_count < 3) {
			retry_count++;
			NVT_ERR("retry_count=%d\n", retry_count);
			goto info_retry;
		} else {
			ts->fw_ver = 0;
			ts->abs_x_max = TOUCH_DEFAULT_MAX_WIDTH;
			ts->abs_y_max = TOUCH_DEFAULT_MAX_HEIGHT;
			ts->max_button_num = TOUCH_KEY_NUM;
			NVT_ERR("Set default fw_ver=%d, max_button_num=%d!\n",
					ts->fw_ver, ts->max_button_num);
			ret = -1;
			goto out;
		}
	}
	ts->fw_ver = buf[1];
	ts->x_num = buf[3];
	ts->y_num = buf[4];
	ts->max_button_num = buf[11];
	ts->nvt_pid = (uint16_t)((buf[36] << 8) | buf[35]);
	if (ts->pen_support) {
		ts->x_gang_num = buf[37];
		ts->y_gang_num = buf[38];
	}
	NVT_LOG("fw_ver=0x%02X, fw_type=0x%02X, PID=0x%04X\n", ts->fw_ver, buf[14], ts->nvt_pid);

	ret = 0;
out:

	return ret;
}

//+P98300AA1-2658,fangzhihua.wt,add,20240228, add tp info
void get_tp_info(void)
{
	static char tp_version_info[128] = "";

	/* nvt_update_firmware already validated and cached the firmware info. */
	NVT_ERR("get_tp_info    gpio_184 = %d \n",gpio_184);
	NVT_ERR("get_tp_info    gpio_183 = %d \n",gpio_183);
	if (gpio_184==0){
		snprintf(tp_version_info,HARDWARE_MAX_ITEM_LONGTH,"[Vendor]:BOE, [TP-IC]:NT36532, [fw]:0x%02X", ts->fw_ver);
		hardwareinfo_set_prop(HARDWARE_TP,tp_version_info);
		pr_info("[%s]: tp_info:  %s\n", __func__, tp_version_info);
	} else {
		snprintf(tp_version_info,HARDWARE_MAX_ITEM_LONGTH,"[Vendor]:TIANMA, [TP-IC]:NT36532, [fw]:0x%02X", ts->fw_ver);
		hardwareinfo_set_prop(HARDWARE_TP,tp_version_info);
		pr_info("[%s]: tp_info:   %s\n", __func__, tp_version_info);
	}
}
//-P98300AA1-2658,fangzhihua.wt,add,20240228, add tp info
/*******************************************************
  Create Device Node (Proc Entry)
*******************************************************/
#if NVT_TOUCH_PROC
static struct proc_dir_entry *NVT_proc_entry;
#define DEVICE_NAME	"NVTSPI"

/*******************************************************
Description:
	Novatek touchscreen /proc/NVTSPI read function.

return:
	Executive outcomes. 2---succeed. -5,-14---failed.
*******************************************************/
static ssize_t nvt_flash_read(struct file *file, char __user *buff, size_t count, loff_t *offp)
{
	uint8_t *str = NULL;
	int32_t ret = 0;
	int32_t retries = 0;
	int8_t spi_wr = 0;
	uint16_t length;
	uint8_t *buf;

	if ((count > NVT_TRANSFER_LEN + 3) || (count < 3)) {
		NVT_ERR("invalid transfer len!\n");
		return -EFAULT;
	}

	/* allocate buffer for spi transfer */
	str = (uint8_t *)kzalloc((count), GFP_KERNEL);
	if(str == NULL) {
		NVT_ERR("kzalloc for buf failed!\n");
		ret = -ENOMEM;
		goto kzalloc_failed;
	}

	buf = (uint8_t *)kzalloc((count), GFP_KERNEL | GFP_DMA);
	if(buf == NULL) {
		NVT_ERR("kzalloc for buf failed!\n");
		ret = -ENOMEM;
		kfree(str);
		str = NULL;
		goto kzalloc_failed;
	}

	if (copy_from_user(str, buff, count)) {
		NVT_ERR("copy from user error\n");
		ret = -EFAULT;
		goto out;
	}
	spi_wr = str[0] >> 7;
	length = ((str[0] & 0x7F) << 8) | str[1];
	/* The wire length is supplied separately from the userspace buffer size. */
	if (!length || length > count - 2 ||
	    (spi_wr == NVTREAD && length + DUMMY_BYTES > NVT_READ_LEN) ||
	    (spi_wr == NVTWRITE && length + DUMMY_BYTES > NVT_XBUF_LEN)) {
		ret = -EINVAL;
		goto out;
	}

#if NVT_TOUCH_ESD_PROTECT
	/*
	 * stop esd check work to avoid case that 0x77 report righ after here to enable esd check again
	 * finally lead to trigger esd recovery bootloader reset
	 */
	cancel_delayed_work_sync(&nvt_esd_check_work);
	nvt_esd_check_enable(false);
#endif /* #if NVT_TOUCH_ESD_PROTECT */

	if (mutex_lock_interruptible(&ts->lock)) {
		ret = -ERESTARTSYS;
		goto out;
	}
	if (!bTouchIsAwake || ts->fw_update_stat != 1
#if NVT_PM_WAIT_BUS_RESUME_COMPLETE
	    || ts->dev_pm_suspend
#endif
	) {
		ret = -EAGAIN;
		goto unlock;
	}
	nvt_reset_health_evidence();
	memcpy(buf, str + 2, length);
	while (retries < 20) {
		ret = spi_wr == NVTWRITE ? CTP_SPI_WRITE(ts->client, buf, length) :
			CTP_SPI_READ(ts->client, buf, length);
		if (!ret)
			break;
		retries++;
	}
	if (retries == 20)
		ret = -EIO;
unlock:
	mutex_unlock(&ts->lock);
	if (!ret && spi_wr == NVTREAD) {
		memcpy(str + 2, buf, length);
		if (copy_to_user(buff, str, count))
			ret = -EFAULT;
	}

out:
	kfree(str);
	kfree(buf);
kzalloc_failed:
	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen /proc/NVTSPI open function.

return:
	Executive outcomes. 0---succeed. -12---failed.
*******************************************************/
static int32_t nvt_flash_open(struct inode *inode, struct file *file)
{
	struct nvt_flash_data *dev;

	dev = kmalloc(sizeof(struct nvt_flash_data), GFP_KERNEL);
	if (dev == NULL) {
		NVT_ERR("Failed to allocate memory for nvt flash data\n");
		return -ENOMEM;
	}

	rwlock_init(&dev->lock);
	if (mutex_lock_interruptible(&ts->lock)) {
		kfree(dev);
		return -ERESTARTSYS;
	}
	if (!bTouchIsAwake || ts->fw_update_stat != 1
#if NVT_PM_WAIT_BUS_RESUME_COMPLETE
	    || ts->dev_pm_suspend
#endif
	) {
		mutex_unlock(&ts->lock);
		kfree(dev);
		return -EAGAIN;
	}
	/* Raw tools own explicit sessions; auto-recovery must not interrupt them. */
	nvt_raw_users++;
	nvt_reset_health_evidence();
	file->private_data = dev;
	mutex_unlock(&ts->lock);

	return 0;
}

/*******************************************************
Description:
	Novatek touchscreen /proc/NVTSPI close function.

return:
	Executive outcomes. 0---succeed.
*******************************************************/
static int32_t nvt_flash_close(struct inode *inode, struct file *file)
{
	struct nvt_flash_data *dev = file->private_data;

	if (dev) {
		mutex_lock(&ts->lock);
		if (nvt_raw_users)
			nvt_raw_users--;
		nvt_reset_health_evidence();
		file->private_data = NULL;
		mutex_unlock(&ts->lock);
		kfree(dev);
	}

	return 0;
}

#ifdef HAVE_PROC_OPS
static const struct proc_ops nvt_flash_fops = {
	.proc_open = nvt_flash_open,
	.proc_release = nvt_flash_close,
	.proc_read = nvt_flash_read,
};
#else
static const struct file_operations nvt_flash_fops = {
	.owner = THIS_MODULE,
	.open = nvt_flash_open,
	.release = nvt_flash_close,
	.read = nvt_flash_read,
};
#endif

//+  fangzhihua.wt,20240429,add Lenove DDA patch
// Linux 2.0/2.2
static int penraw_open(struct inode * inode, struct file * file)
{
  return 0;
}

// Linux 2.1: int type
#if LINUX_VERSION_CODE >= KERNEL_VERSION(2, 1, 0)
static int penraw_close(struct inode * inode, struct file * file)
{
	return 0;
}
#else
static void penraw_close(struct inode * inode, struct file * file)
{
}
#endif

#define PENRAW_IOC_TYPE 'P'
#define PENRAW_GET_VALUES _IOR(PENRAW_IOC_TYPE, 0, struct io_pen_report)

static DEFINE_SPINLOCK(pen_buffer_lock);
static long penraw_ioctl(struct file *file,
	      unsigned int cmd, unsigned long arg)
{
	int len = 0;
	unsigned long flags;
	struct io_pen_report *report;
	struct lenovo_pen_info *ppen_info;
	unsigned char cnt;
	unsigned char pen_buffer_rp;
	unsigned char wp;
	unsigned char num;

	switch (cmd) {
	case PENRAW_GET_VALUES:
		report = kzalloc(sizeof(*report), GFP_KERNEL);
		if (!report)
			return -ENOMEM;

		spin_lock_irqsave(&pen_buffer_lock, flags);
		wp = pen_buffer_wp;
		num = pen_report_num;
		if (num > MAX_IO_CONTROL_REPORT)
			num = MAX_IO_CONTROL_REPORT;
		if (MAX_IO_CONTROL_REPORT <= num)
			pen_buffer_rp = (unsigned char)((wp + (LENOVO_MAX_BUFFER - MAX_IO_CONTROL_REPORT)) % LENOVO_MAX_BUFFER);
		else
			pen_buffer_rp = 0;
		report->report_num = num;
		ppen_info = (struct lenovo_pen_info *)&report->pen_info[0];
		for (cnt = 0; cnt < num; cnt++) {
			memcpy(ppen_info, &pen_buffer[pen_buffer_rp], sizeof(struct lenovo_pen_info));
			ppen_info++;
			pen_buffer_rp++;
			if (LENOVO_MAX_BUFFER == pen_buffer_rp)
				pen_buffer_rp = 0;
		}
		spin_unlock_irqrestore(&pen_buffer_lock, flags);

		if (copy_to_user((void __user *)arg, report, sizeof(*report))) {
			kfree(report);
			return -EFAULT;
		}
		kfree(report);
		break;
	default:
		pr_warn_ratelimited("[NVT-ts] penraw unsupported command %u\n", cmd);
		return -EINVAL;
	}
	return len;
}

static struct file_operations penraw_fops = {
	.owner = THIS_MODULE,
	.open = penraw_open,
	.release = penraw_close,
	.unlocked_ioctl = penraw_ioctl,
};

//-  fangzhihua.wt,20240429,add Lenove DDA patch
/*******************************************************
Description:
	Novatek touchscreen /proc/NVTSPI initial function.

return:
	Executive outcomes. 0---succeed. -12---failed.
*******************************************************/
static int32_t nvt_flash_proc_init(void)
{
	NVT_proc_entry = proc_create(DEVICE_NAME, 0444, NULL,&nvt_flash_fops);
	if (NVT_proc_entry == NULL) {
		NVT_ERR("Failed!\n");
		return -ENOMEM;
	} else {
		NVT_LOG("Succeeded!\n");
	}

	NVT_LOG("============================================================\n");
	NVT_LOG("Create /proc/%s\n", DEVICE_NAME);
	NVT_LOG("============================================================\n");

	return 0;
}

/*******************************************************
Description:
	Novatek touchscreen /proc/NVTSPI deinitial function.

return:
	n.a.
*******************************************************/
static void nvt_flash_proc_deinit(void)
{
	if (NVT_proc_entry != NULL) {
		remove_proc_entry(DEVICE_NAME, NULL);
		NVT_proc_entry = NULL;
		NVT_LOG("Removed /proc/%s\n", DEVICE_NAME);
	}
}
#endif

#if WAKEUP_GESTURE
#define GESTURE_WORD_C          12
#define GESTURE_WORD_W          13
#define GESTURE_WORD_V          14
#define GESTURE_DOUBLE_CLICK    15
#define GESTURE_WORD_Z          16
#define GESTURE_WORD_M          17
#define GESTURE_WORD_O          18
#define GESTURE_WORD_e          19
#define GESTURE_WORD_S          20
#define GESTURE_SLIDE_UP        21
#define GESTURE_SLIDE_DOWN      22
#define GESTURE_SLIDE_LEFT      23
#define GESTURE_SLIDE_RIGHT     24
/* customized gesture id */
#define DATA_PROTOCOL           30

/* function page definition */
#define FUNCPAGE_GESTURE         1

/*******************************************************
Description:
	Novatek touchscreen wake up gesture key report function.

return:
	n.a.
*******************************************************/
void nvt_ts_wakeup_gesture_report(uint8_t gesture_id, uint8_t *data)
{
	uint32_t keycode = 0;
	uint8_t func_type = data[2];
	uint8_t func_id = data[3];

	/* support fw specifal data protocol */
	if ((gesture_id == DATA_PROTOCOL) && (func_type == FUNCPAGE_GESTURE)) {
		gesture_id = func_id;
	} else if (gesture_id > DATA_PROTOCOL) {
		NVT_ERR("gesture_id %d is invalid, func_type=%d, func_id=%d\n", gesture_id, func_type, func_id);
		return;
	}

	NVT_LOG("gesture_id = %d\n", gesture_id);

	switch (gesture_id) {
		case GESTURE_WORD_C:
			NVT_LOG("Gesture : Word-C.\n");
			keycode = gesture_key_array[0];
			break;
		case GESTURE_WORD_W:
			NVT_LOG("Gesture : Word-W.\n");
			keycode = gesture_key_array[1];
			break;
		case GESTURE_WORD_V:
			NVT_LOG("Gesture : Word-V.\n");
			keycode = gesture_key_array[2];
			break;
		case GESTURE_DOUBLE_CLICK:
			NVT_LOG("Gesture : Double Click.\n");
			keycode = gesture_key_array[3];
			break;
		case GESTURE_WORD_Z:
			NVT_LOG("Gesture : Word-Z.\n");
			keycode = gesture_key_array[4];
			break;
		case GESTURE_WORD_M:
			NVT_LOG("Gesture : Word-M.\n");
			keycode = gesture_key_array[5];
			break;
		case GESTURE_WORD_O:
			NVT_LOG("Gesture : Word-O.\n");
			keycode = gesture_key_array[6];
			break;
		case GESTURE_WORD_e:
			NVT_LOG("Gesture : Word-e.\n");
			keycode = gesture_key_array[7];
			break;
		case GESTURE_WORD_S:
			NVT_LOG("Gesture : Word-S.\n");
			keycode = gesture_key_array[8];
			break;
		case GESTURE_SLIDE_UP:
			NVT_LOG("Gesture : Slide UP.\n");
			keycode = gesture_key_array[9];
			break;
		case GESTURE_SLIDE_DOWN:
			NVT_LOG("Gesture : Slide DOWN.\n");
			keycode = gesture_key_array[10];
			break;
		case GESTURE_SLIDE_LEFT:
			NVT_LOG("Gesture : Slide LEFT.\n");
			keycode = gesture_key_array[11];
			break;
		case GESTURE_SLIDE_RIGHT:
			NVT_LOG("Gesture : Slide RIGHT.\n");
			keycode = gesture_key_array[12];
			break;
		default:
			break;
	}

	if (keycode > 0) {
		input_report_key(ts->input_dev, keycode, 1);
		input_sync(ts->input_dev);
		input_report_key(ts->input_dev, keycode, 0);
		input_sync(ts->input_dev);
	}
}
#endif


/*******************************************************
Description:
	Novatek touchscreen parse device tree function.

return:
	n.a.
*******************************************************/
#ifdef CONFIG_OF
static int32_t nvt_parse_dt(struct device *dev)
{
	struct device_node *np = dev->of_node;
	int32_t ret = 0;

#if NVT_TOUCH_SUPPORT_HW_RST
	ts->reset_gpio = of_get_named_gpio_flags(np, "novatek,reset-gpio", 0, &ts->reset_flags);
	NVT_LOG("novatek,reset-gpio=%d\n", ts->reset_gpio);
#endif
	ts->irq_gpio = of_get_named_gpio_flags(np, "novatek,irq-gpio", 0, &ts->irq_flags);
	NVT_LOG("novatek,irq-gpio=%d\n", ts->irq_gpio);

	ts->pen_support = of_property_read_bool(np, "novatek,pen-support");
	NVT_LOG("novatek,pen-support=%d\n", ts->pen_support);

	ret = of_property_read_u32(np, "novatek,spi-rd-fast-addr", &SPI_RD_FAST_ADDR);
	if (ret) {
		NVT_LOG("not support novatek,spi-rd-fast-addr\n");
		SPI_RD_FAST_ADDR = 0;
		ret = 0;
	} else {
		NVT_LOG("SPI_RD_FAST_ADDR=0x%06X\n", SPI_RD_FAST_ADDR);
	}

	return ret;
}
#else
static int32_t nvt_parse_dt(struct device *dev)
{
#if NVT_TOUCH_SUPPORT_HW_RST
	ts->reset_gpio = NVTTOUCH_RST_PIN;
#endif
	ts->irq_gpio = NVTTOUCH_INT_PIN;
	ts->pen_support = false;
	return 0;
}
#endif

/*******************************************************
Description:
	Novatek touchscreen config and request gpio

return:
	Executive outcomes. 0---succeed. not 0---failed.
*******************************************************/
static int nvt_gpio_config(struct nvt_ts_data *ts)
{
	int32_t ret = 0;

#if NVT_TOUCH_SUPPORT_HW_RST
	/* request RST-pin (Output/High) */
	if (gpio_is_valid(ts->reset_gpio)) {
		ret = gpio_request_one(ts->reset_gpio, GPIOF_OUT_INIT_LOW, "NVT-tp-rst");
		if (ret) {
			NVT_ERR("Failed to request NVT-tp-rst GPIO\n");
			goto err_request_reset_gpio;
		}
	}
#endif

	/* request INT-pin (Input) */
	if (gpio_is_valid(ts->irq_gpio)) {
		ret = gpio_request_one(ts->irq_gpio, GPIOF_IN, "NVT-int");
		if (ret) {
			NVT_ERR("Failed to request NVT-int GPIO\n");
			goto err_request_irq_gpio;
		}
	}

	return ret;

err_request_irq_gpio:
#if NVT_TOUCH_SUPPORT_HW_RST
	gpio_free(ts->reset_gpio);
err_request_reset_gpio:
#endif
	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen deconfig gpio

return:
	n.a.
*******************************************************/
static void nvt_gpio_deconfig(struct nvt_ts_data *ts)
{
	if (gpio_is_valid(ts->irq_gpio))
		gpio_free(ts->irq_gpio);
#if NVT_TOUCH_SUPPORT_HW_RST
	if (gpio_is_valid(ts->reset_gpio))
		gpio_free(ts->reset_gpio);
#endif
}

#if NVT_TOUCH_ESD_PROTECT
void nvt_esd_check_enable(uint8_t enable)
{
	/* update interrupt timer */
	irq_timer = jiffies;
	/* clear esd_retry counter, if protect function is enabled */
	esd_retry = enable ? 0 : esd_retry;
	/* enable/disable esd check flag */
	esd_check = enable;
}

static void nvt_esd_check_func(struct work_struct *work)
{
	unsigned int timer = jiffies_to_msecs(jiffies - irq_timer);

	//NVT_LOG("esd_check = %d (retry %d)\n", esd_check, esd_retry);	//DEBUG

	if ((timer > NVT_TOUCH_ESD_CHECK_PERIOD) && esd_check) {
		mutex_lock(&ts->lock);
		NVT_ERR("do ESD recovery, timer = %d, retry = %d\n", timer, esd_retry);
		/* do esd recovery, reload fw */
		//+P98300AA1-2658,fangzhihua.wt,change,20240304, distinguish 1st add 2nd  tp firmware
		if (gpio_184 == 0){
			NVT_LOG("%s  ,BOOT BOE !\n",__func__);
			nvt_update_firmware(BOOT_UPDATE_FIRMWARE_NAME_BOE);
		}else{
			NVT_LOG("%s  ,BOOT TIANMA !\n",__func__);
			nvt_update_firmware(BOOT_UPDATE_FIRMWARE_NAME_TIANMA);
		}
		//-P98300AA1-2658,fangzhihua.wt,change,20240304, distinguish 1st add 2nd  tp firmware
		mutex_unlock(&ts->lock);
		/* update interrupt timer */
		irq_timer = jiffies;
		/* update esd_retry counter */
		esd_retry++;
	}

	queue_delayed_work(nvt_esd_check_wq, &nvt_esd_check_work,
			msecs_to_jiffies(NVT_TOUCH_ESD_CHECK_PERIOD));
}
#endif /* #if NVT_TOUCH_ESD_PROTECT */

/* One passive status read, not the blocking reset-state polling loop. */
static int32_t nvt_ic_probe_locked(void)
{
	uint8_t buf[2] = {0};
	int32_t ret;

	lockdep_assert_held(&ts->lock);
	nvt_diag.health_checks++;
	nvt_diag.last_probe = jiffies;
	nvt_diag.fw_state_read = false;
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_RESET_COMPLETE);
	if (ret < 0)
		goto out;
	buf[0] = EVENT_MAP_RESET_COMPLETE;
	ret = CTP_SPI_READ(ts->client, buf, sizeof(buf));
	if (ret < 0)
		goto out;
	nvt_diag.fw_state_read = true;
	nvt_diag.last_fw_state = buf[1];
	if (buf[1] == RESET_STATE_INIT || buf[1] == RESET_STATE_REK) {
		nvt_diag.last_health_ret = 0;
		return 0;
	}
	ret = (buf[1] >= RESET_STATE_REK_FINISH && buf[1] <= RESET_STATE_MAX) ?
		0 : -EAGAIN;
out:
	nvt_diag.last_health_ret = ret;
	if (ret)
		nvt_diag.health_failures++;
	return ret;
}

static void nvt_health_check_func(struct work_struct *work)
{
	int32_t ret;
	unsigned long previous_probe;

	if (!READ_ONCE(bTouchIsAwake) || !READ_ONCE(nvt_health_armed))
		return;
	if (!READ_ONCE(nvt_health_activity))
		goto reschedule;

	mutex_lock(&ts->lock);
	if (!bTouchIsAwake || !nvt_health_armed || ts->fw_update_stat != 1 || nvt_raw_users)
		goto out;
#if NVT_PM_WAIT_BUS_RESUME_COMPLETE
	if (ts->dev_pm_suspend)
		goto out;
#endif
	previous_probe = nvt_diag.last_probe;
	/* Skip redundant SPI health probing while touch frames are actively arriving. */
	if (nvt_diag.touch_frames &&
	    time_before(jiffies, nvt_diag.last_valid +
			msecs_to_jiffies(NVT_HEALTH_PERIOD_MS))) {
		nvt_diag.last_probe = jiffies;
		nvt_health_bad = 0;
		if (!nvt_health_qualifying || time_after_eq(nvt_diag.last_fault, nvt_healthy_since) ||
		    time_after(jiffies, previous_probe + 2 * msecs_to_jiffies(NVT_HEALTH_PERIOD_MS))) {
			nvt_healthy_since = jiffies;
			nvt_health_qualifying = true;
		}
		if (nvt_health_recoveries &&
		    time_after_eq(jiffies, nvt_healthy_since +
				  msecs_to_jiffies(NVT_HEALTH_HEALTHY_MS)) &&
		    time_after(nvt_diag.last_valid, nvt_diag.last_fault) &&
		    time_after(nvt_diag.last_valid, nvt_health_last_recovery)) {
			nvt_health_recoveries = 0;
			nvt_health_cooldown_until = 0;
		}
		goto out;
	}
	ret = nvt_ic_probe_locked();
	if (!ret) {
		nvt_health_bad = 0;
		if (!nvt_health_qualifying || time_after_eq(nvt_diag.last_fault, nvt_healthy_since) ||
		    time_after(jiffies, previous_probe + 2 * msecs_to_jiffies(NVT_HEALTH_PERIOD_MS))) {
			nvt_healthy_since = jiffies;
			nvt_health_qualifying = true;
		}
		/* Require continuous good polls and fresh normal reports, not an old frame. */
		if (nvt_health_recoveries && nvt_diag.touch_frames &&
		    time_after_eq(jiffies, nvt_healthy_since +
				  msecs_to_jiffies(NVT_HEALTH_HEALTHY_MS)) &&
		    time_before_eq(jiffies, nvt_diag.last_valid +
				   msecs_to_jiffies(NVT_HEALTH_PERIOD_MS)) &&
		    time_after(nvt_diag.last_valid, nvt_diag.last_fault) &&
		    time_after(nvt_diag.last_valid, nvt_health_last_recovery)) {
			nvt_health_recoveries = 0;
			nvt_health_cooldown_until = 0;
		}
	} else {
		nvt_health_qualifying = false;
		nvt_diag.last_fault = jiffies;
		if (nvt_health_bad < 2)
			nvt_health_bad++;
		if (nvt_health_bad == 2) {
			nvt_health_bad = 0;
#if BOOT_UPDATE_FIRMWARE
			if (nvt_begin_recovery_locked(NVT_RECOVERY_HEALTH))
				nvt_queue_fw_update(0);
#elif NVT_TOUCH_EXT_PROC && NVT_CUST_PROC_CMD
			nvt_rek_schedule(100);
#endif
		}
	}
out:
	mutex_unlock(&ts->lock);

reschedule:
	if (READ_ONCE(nvt_health_armed) && READ_ONCE(bTouchIsAwake))
		schedule_delayed_work(&nvt_health_work,
				   msecs_to_jiffies(NVT_HEALTH_PERIOD_MS));
}

static void nvt_health_start(void)
{
	lockdep_assert_held(&ts->lock);
	if (!READ_ONCE(bTouchIsAwake))
		return;
	/* Display cycles must not replenish the shared runtime recovery budget. */
	nvt_reset_health_evidence();
	nvt_health_activity = 0;
	WRITE_ONCE(nvt_health_armed, true);
	schedule_delayed_work(&nvt_health_work,
			   msecs_to_jiffies(NVT_HEALTH_PERIOD_MS));
	NVT_LOG("IC health watchdog armed\n");
}

#define PEN_DATA_LEN 14
#if CHECK_PEN_DATA_CHECKSUM
static int32_t nvt_ts_pen_data_checksum(uint8_t *buf, uint8_t length)
{
	uint8_t checksum = 0;
	int32_t i = 0;

	// Calculate checksum
	for (i = 0; i < length - 1; i++) {
		checksum += buf[i];
	}
	checksum = (~checksum + 1);

	/* Count failures at the caller; avoid per-byte logging in the IRQ path. */
	if (checksum != buf[length - 1]) {
		pr_err_ratelimited("[NVT-ts] pen checksum mismatch (buf[%d]=0x%02X, expected=0x%02X)\n",
			length - 1, buf[length - 1], checksum);
		return -EBADMSG;
	}

	return 0;
}
#endif // #if CHECK_PEN_DATA_CHECKSUM

#if NVT_TOUCH_WDT_RECOVERY
void nvt_clear_aci_error_flag(void)
{
	if (ts->mmap->ACI_ERR_CLR_ADDR == 0)
		return;

	nvt_write_addr(ts->mmap->ACI_ERR_CLR_ADDR, 0xA5);

	nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
}
#endif	/* #if NVT_TOUCH_WDT_RECOVERY */

void nvt_read_fw_history(uint32_t fw_history_addr)
{
	uint8_t i = 0;
	uint8_t buf[65] = {0};
	char str[128];
	int __maybe_unused ret;

	if (fw_history_addr == 0)
		return;

	ret = nvt_set_page(fw_history_addr);
	if (ret < 0)
		goto out;

    buf[0] = (uint8_t) (fw_history_addr & 0x7F);
	ret = CTP_SPI_READ(ts->client, buf, sizeof(buf));
	if (ret < 0)
		goto out;

	//print all data
	NVT_LOG("fw history 0x%X: \n", fw_history_addr);
	for (i = 0; i < 4; i++) {
		snprintf(str, sizeof(str),
				"%02X %02X %02X %02X %02X %02X %02X %02X  "
				"%02X %02X %02X %02X %02X %02X %02X %02X\n",
				buf[1+i*16], buf[2+i*16], buf[3+i*16], buf[4+i*16],
				buf[5+i*16], buf[6+i*16], buf[7+i*16], buf[8+i*16],
				buf[9+i*16], buf[10+i*16], buf[11+i*16], buf[12+i*16],
				buf[13+i*16], buf[14+i*16], buf[15+i*16], buf[16+i*16]);
		NVT_LOG("%s", str);
	}

out:
	if (ret < 0)
		pr_err_ratelimited("[NVT-ts] firmware history read failed: %d\n", ret);
	nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
}

void nvt_read_fw_history_all(void) {

	/* ICM History */
	nvt_read_fw_history(ts->mmap->MMAP_HISTORY_EVENT0);
	nvt_read_fw_history(ts->mmap->MMAP_HISTORY_EVENT1);

	/* ICS History */
	if (ts->is_cascade) {
		nvt_read_fw_history(ts->mmap->MMAP_HISTORY_EVENT0_ICS);
		nvt_read_fw_history(ts->mmap->MMAP_HISTORY_EVENT1_ICS);
	}
}

static bool nvt_fault_window(unsigned long *samples, unsigned int *count,
			     unsigned int required, unsigned long now)
{
	unsigned int expired = 0;

	while (expired < *count &&
	       time_after(now, samples[expired] + msecs_to_jiffies(NVT_FAULT_GAP_MS)))
		expired++;
	if (*count - expired == required)
		expired++;
	if (expired) {
		*count -= expired;
		memmove(samples, samples + expired, *count * sizeof(*samples));
	}
	samples[(*count)++] = now;
	return *count == required;
}

/* Consume controller fault packets, including samples below the trigger count. */
static bool nvt_handle_fw_fault(uint8_t *point_data)
{
	bool handshake = true, watchdog = true;
	unsigned long now = jiffies;
	int i;
#if NVT_TOUCH_WDT_RECOVERY
	int __maybe_unused ret;
#endif

	lockdep_assert_held(&ts->lock);
	for (i = 1; i < 7; i++) {
		handshake &= point_data[i] == 0x77;
		watchdog &= point_data[i] == 0xFD || point_data[i] == 0xFE;
	}
	if (!handshake)
		nvt_diag.handshake_streak = 0;
	if (!watchdog)
		nvt_diag.wdt_streak = 0;
	if (handshake) {
		nvt_diag.handshake_frames++;
		nvt_diag.last_fault = now;
		handshake = nvt_fault_window(nvt_diag.handshake_samples,
			&nvt_diag.handshake_streak, NVT_HANDSHAKE_CONFIRM, now);
#if BOOT_UPDATE_FIRMWARE
		if (handshake && nvt_begin_recovery_locked(NVT_RECOVERY_HANDSHAKE))
			nvt_queue_fw_update(0);
#endif
		return true;
	}
	if (!watchdog)
		return false;

	nvt_diag.wdt_frames++;
	nvt_diag.last_fault = now;
#if NVT_TOUCH_WDT_RECOVERY
	/* WDT 0xFE means IC SRAM/MCU halted; reset to idle and reload SRAM. */
	if (point_data[1] == 0xFE) {
		nvt_sw_reset_idle();
		nvt_clear_aci_error_flag();
#if BOOT_UPDATE_FIRMWARE
		if (nvt_begin_recovery_locked(NVT_RECOVERY_WDT)) {
			nvt_queue_fw_update(0);
			return true;
		}
#endif
	}
#if NVT_TOUCH_EXT_PROC && NVT_CUST_PROC_CMD
	nvt_rek_schedule(100);
#endif
#endif
	return true;
}

#if POINT_DATA_CHECKSUM
static int32_t nvt_ts_point_data_checksum(uint8_t *buf, uint8_t length)
{
	uint8_t checksum = 0;
	int32_t i = 0;

	// Generate checksum
	for (i = 0; i < length - 1; i++) {
		checksum += buf[i + 1];
	}
	checksum = (~checksum + 1);

	/* The cached counter retains every failure, even when logs are limited. */
	if (checksum != buf[length]) {
		pr_err_ratelimited("[NVT-ts] touch checksum mismatch (buf[%d]=0x%02X, expected=0x%02X)\n",
				length, buf[length], checksum);
		return -EBADMSG;
	}

	return 0;
}
#endif /* POINT_DATA_CHECKSUM */

//+penlink,fangzhihua.wt ,20240426,add patch
#if NVT_DPR_SWITCH
#define KEY_SKIN_STYLUS       249   //144hz pen detected key 
#define FUNCPAGE_STYLUS 5
#define LEAVE_PEN_MODE 0
#define DETECT_PEN 1
#define ENTER_PEN_MODE 2
int32_t nvt_check_stylus_state(uint8_t input_id, uint8_t *data)
{
	int32_t ret = 0;
	uint8_t func_type = data[2];
	uint8_t stylus_state = data[3];

	if ((input_id == DATA_PROTOCOL) && (func_type == FUNCPAGE_STYLUS)) {
		ret = stylus_state;

		if (stylus_state == DETECT_PEN) {
			NVT_LOG("Enter stylus mode\n");
			input_report_key(ts->input_dev, KEY_SKIN_STYLUS, 1);
			input_sync(ts->input_dev);
			input_report_key(ts->input_dev, KEY_SKIN_STYLUS, 0);
			input_sync(ts->input_dev);
			ret = 1;
		} else if(stylus_state == ENTER_PEN_MODE) {
			ts->fw_pen_state = 1;
			ret = 1;
		} else if(stylus_state == LEAVE_PEN_MODE) {
			ts->fw_pen_state = 0;
			ret = 1;
		} else {
			pr_err_ratelimited("[NVT-ts] invalid stylus state: %d\n", stylus_state);
			ret = -1;
		}
	}

	return ret;
}
#endif

#if NVT_REPORT_PEN_MAC_ADDR	
uint8_t pen_mac_addr[6];
static uint8_t pen_mac_addr_pre[6]={0};
#endif
//-penlink,fangzhihua.wt ,20240426,add patch
/*******************************************************
Description:
	Novatek touchscreen work function.

return:
	n.a.
*******************************************************/
uint32_t pen_battery = 0;  //penlink,fangzhihua.wt ,20240426,add patch
static irqreturn_t nvt_ts_work_func(int irq, void *data)
{
	int32_t ret = -1;
	unsigned long lock_start;
	uint8_t point_data[POINT_DATA_LEN + PEN_DATA_LEN + 1 + DUMMY_BYTES] = {0};
	uint32_t position = 0;
	uint32_t input_x = 0;
	uint32_t input_y = 0;
	uint32_t input_w = 0;
	uint32_t input_p = 0;
	uint8_t input_id = 0;
#if MT_PROTOCOL_B
	uint8_t press_id[TOUCH_MAX_FINGER_NUM] = {0};
#endif /* MT_PROTOCOL_B */
	int32_t i = 0;
	int32_t finger_cnt = 0;
	uint8_t pen_format_id = 0;
	uint32_t pen_x = 0;
	uint32_t pen_y = 0;
	uint32_t pen_pressure = 0;
	static unsigned int nvt_awake_err_streak;
	uint32_t pen_distance = 0;
	int8_t pen_tilt_x = 0;
	int8_t pen_tilt_y = 0;
	uint32_t pen_btn1 = 0;
	uint32_t pen_btn2 = 0;
//	uint32_t pen_battery = 0; //penlink,fangzhihua.wt ,20240426,add patch
//+ fangzhihua.wt,20240429,add Lenove DDA patch
	u16 frame_time	= 0;
	struct lenovo_pen_info *ppen_info;
//- fangzhihua.wt,20240429,add Lenove DDA patch
	atomic64_inc(&nvt_irq_count);
#if WAKEUP_GESTURE
	if (bTouchIsAwake == 0) {
		pm_wakeup_event(&ts->client->dev, 5000);
	}
#endif

#if NVT_PM_WAIT_BUS_RESUME_COMPLETE
	/* PM resume needs ts->lock; never wait for it while holding that lock. */
	if (READ_ONCE(ts->dev_pm_suspend)) {
		ret = wait_for_completion_timeout(&ts->dev_pm_resume_completion, msecs_to_jiffies(500));
		if (!ret) {
			atomic64_inc(&nvt_pm_timeouts);
			pr_err_ratelimited("[NVT-ts] bus resume timed out; report skipped\n");
			return IRQ_HANDLED;
		}
	}
#endif /* NVT_PM_WAIT_BUS_RESUME_COMPLETE */
	lock_start = jiffies;
	mutex_lock(&ts->lock);
	nvt_diag.max_irq_lock_ms = max(nvt_diag.max_irq_lock_ms,
				      jiffies_to_msecs(jiffies - lock_start));
#if NVT_PM_WAIT_BUS_RESUME_COMPLETE
	/* Never issue SPI transfers while the SPI controller is PM-suspended. */
	if (ts->dev_pm_suspend) {
		nvt_diag.inactive_drops++;
		goto XFER_ERROR;
	}
#endif
	/* When screen is off (bTouchIsAwake == 0), only drop if gesture wakeup is NOT active */
	if (!ts->irq_enabled || (!bTouchIsAwake && !bDoubleWakeupflag)) {
		nvt_diag.inactive_drops++;
		goto XFER_ERROR;
	}
	/* Diagnostics and firmware recovery may have selected another page. */
	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR);
	if (ret < 0) {
		nvt_diag.spi_errors++;
		nvt_diag.last_fault = jiffies;
		nvt_diag.handshake_streak = 0;
		nvt_diag.wdt_streak = 0;
		goto XFER_ERROR;
	}

#if NVT_SUPER_RESOLUTION_N
	ret = CTP_SPI_READ(ts->client, point_data, POINT_DATA_LEN + 1);
#else /* #if NVT_SUPER_RESOLUTION_N */
	if (ts->pen_support)
		ret = CTP_SPI_READ(ts->client, point_data, POINT_DATA_LEN + PEN_DATA_LEN + 1);
	else
		ret = CTP_SPI_READ(ts->client, point_data, POINT_DATA_LEN + 1);
#endif /* #if NVT_SUPER_RESOLUTION_N */
	if (ret < 0) {
		nvt_diag.spi_errors++;
		nvt_diag.last_fault = jiffies;
		nvt_diag.handshake_streak = 0;
		nvt_diag.wdt_streak = 0;
		pr_err_ratelimited("[NVT-ts] report SPI read failed: %d\n", ret);
		goto XFER_ERROR;
	}
	nvt_diag.packets++;
/*
	//--- dump SPI buf ---
	for (i = 0; i < 10; i++) {
		printk("%02X %02X %02X %02X %02X %02X  ",
			point_data[1+i*6], point_data[2+i*6], point_data[3+i*6], point_data[4+i*6], point_data[5+i*6], point_data[6+i*6]);
	}
	printk("\n");
*/

/*
 * Record report transport activity outside the finger loop.
 * Pen-only traffic must not depend on a finger contact.
 * Firmware readiness is checked separately by the health worker.
 */
	WRITE_ONCE(nvt_health_activity, 1);

	if (nvt_handle_fw_fault(point_data))
		goto XFER_ERROR;

#if POINT_DATA_CHECKSUM
   if (POINT_DATA_LEN >= POINT_DATA_CHECKSUM_LEN) {
        ret = nvt_ts_point_data_checksum(point_data, POINT_DATA_CHECKSUM_LEN);
        if (ret) {
            nvt_diag.checksum_errors++;
            nvt_diag.last_fault = jiffies;
            goto XFER_ERROR;
       }
   }
#endif /* POINT_DATA_CHECKSUM */

#if NVT_DPR_SWITCH
	input_id = (uint8_t)(point_data[1] >> 3);
	ret = nvt_check_stylus_state(input_id, point_data);
	if (ret) {
		if (ret > 0)
			nvt_diag.stylus_status_frames++;
		else {
			nvt_diag.invalid_contacts++;
			nvt_diag.last_fault = jiffies;
		}
		goto XFER_ERROR; /* to skip point data parsing */
	}
#endif

#if WAKEUP_GESTURE
	if (bTouchIsAwake == 0) {
		input_id = (uint8_t)(point_data[1] >> 3);
		nvt_ts_wakeup_gesture_report(input_id, point_data);
		mutex_unlock(&ts->lock);
		return IRQ_HANDLED;
	}
#endif

	finger_cnt = 0;

	for (i = 0; i < ts->max_touch_num; i++) {
		position = 1 + 6 * i;
		input_id = (uint8_t)(point_data[position + 0] >> 3);
		if ((input_id == 0) || (input_id > ts->max_touch_num)) {
			if ((point_data[position] & 0x07) == 0x01 ||
			    (point_data[position] & 0x07) == 0x02 ||
			    (point_data[position] & 0x07) == 0x06) {
				nvt_diag.invalid_contacts++;
				nvt_diag.last_fault = jiffies;
			}
			continue;
		}

		if (((point_data[position] & 0x07) == 0x01) ||
		    ((point_data[position] & 0x07) == 0x02) ||
		    ((point_data[position] & 0x07) == 0x06)) {	//finger down (enter, moving & hold)
			/* Touch activity permits passive health checks. */
			nvt_health_activity = 1;
#if NVT_TOUCH_ESD_PROTECT
			/* update interrupt timer */
			irq_timer = jiffies;
#endif /* #if NVT_TOUCH_ESD_PROTECT */
#if NVT_SUPER_RESOLUTION_N
			input_x = (uint32_t)(point_data[position + 1] << 8) + (uint32_t) (point_data[position + 2]);
			input_y = (uint32_t)(point_data[position + 3] << 8) + (uint32_t) (point_data[position + 4]);
			//peridot-867],fangzhihua.wt, 20240327, TP coord rotate 270 because camera rotated 90
			//printk("fzhtest input_x = %d         input_y=%d   ", input_x,input_y);
			if ((input_y > TOUCH_MAX_HEIGHT) || (input_x > TOUCH_MAX_WIDTH))
			{
				nvt_diag.invalid_contacts++;
				nvt_diag.last_fault = jiffies;
				continue;
			}
			input_w = (uint32_t)(point_data[position + 5]);
			if (input_w == 0)
				input_w = 1;
			input_p = (uint32_t)(point_data[1 + 98 + i]);
			if (input_p == 0)
				input_p = 1;
#else /* #if NVT_SUPER_RESOLUTION_N */
			input_x = (uint32_t)(point_data[position + 1] << 4) + (uint32_t) (point_data[position + 3] >> 4);
			input_y = (uint32_t)(point_data[position + 2] << 4) + (uint32_t) (point_data[position + 3] & 0x0F);
			//peridot-867],fangzhihua.wt, 20240327, TP coord rotate 270 because camera rotated 90
			//printk("fzhtest input_x = %d         input_y=%d   ", input_x,input_y);
			if ((input_y > TOUCH_MAX_HEIGHT) || (input_x > TOUCH_MAX_WIDTH))
			{
				nvt_diag.invalid_contacts++;
				nvt_diag.last_fault = jiffies;
				continue;
			}
			input_w = (uint32_t)(point_data[position + 4]);
			if (input_w == 0)
				input_w = 1;
			if (i < 2) {
				input_p = (uint32_t)(point_data[position + 5]) + (uint32_t)(point_data[i + 63] << 8);
				if (input_p > TOUCH_FORCE_NUM)
					input_p = TOUCH_FORCE_NUM;
			} else {
				input_p = (uint32_t)(point_data[position + 5]);
			}
			if (input_p == 0)
				input_p = 1;
#endif /* #if NVT_SUPER_RESOLUTION_N */

#if MT_PROTOCOL_B
			press_id[input_id - 1] = 1;
			input_mt_slot(ts->input_dev, input_id - 1);
			input_mt_report_slot_state(ts->input_dev, MT_TOOL_FINGER, true);
#else /* MT_PROTOCOL_B */
			input_report_abs(ts->input_dev, ABS_MT_TRACKING_ID, input_id - 1);
			input_report_key(ts->input_dev, BTN_TOUCH, 1);
#endif /* MT_PROTOCOL_B */
			//+peridot-867],fangzhihua.wt, 20240327, TP coord rotate 270 because camera rotated 90
			input_report_abs(ts->input_dev, ABS_MT_POSITION_X, input_x);
			input_report_abs(ts->input_dev, ABS_MT_POSITION_Y, input_y);
			//printk("fzhtest after x = %04X     y=%04X   ", input_x,input_y);
			//-peridot-867],fangzhihua.wt, 20240327, TP coord rotate 270 because camera rotated 90
			input_report_abs(ts->input_dev, ABS_MT_TOUCH_MAJOR, input_w);
			input_report_abs(ts->input_dev, ABS_MT_PRESSURE, input_p);

#if MT_PROTOCOL_B
#else /* MT_PROTOCOL_B */
			input_mt_sync(ts->input_dev);
#endif /* MT_PROTOCOL_B */

			finger_cnt++;
		}
	}

#if MT_PROTOCOL_B
	for (i = 0; i < ts->max_touch_num; i++) {
		if (press_id[i] != 1) {
			if (ts->prev_press_mask & BIT(i)) {
				input_mt_slot(ts->input_dev, i);
				input_report_abs(ts->input_dev, ABS_MT_TOUCH_MAJOR, 0);
				input_report_abs(ts->input_dev, ABS_MT_PRESSURE, 0);
				input_mt_report_slot_state(ts->input_dev, MT_TOOL_FINGER, false);
				ts->prev_press_mask &= ~BIT(i);
			}
		} else {
			ts->prev_press_mask |= BIT(i);
		}
	}

	input_report_key(ts->input_dev, BTN_TOUCH, (finger_cnt > 0));
#else /* MT_PROTOCOL_B */
	if (finger_cnt == 0) {
		input_report_key(ts->input_dev, BTN_TOUCH, 0);
		input_mt_sync(ts->input_dev);
	}
#endif /* MT_PROTOCOL_B */

#if TOUCH_KEY_NUM > 0
	if (point_data[61] == 0xF8) {
#if NVT_TOUCH_ESD_PROTECT
		/* update interrupt timer */
		irq_timer = jiffies;
#endif /* #if NVT_TOUCH_ESD_PROTECT */
		for (i = 0; i < ts->max_button_num; i++) {
			input_report_key(ts->input_dev, touch_key_array[i], ((point_data[62] >> i) & 0x01));
		}
	} else {
		for (i = 0; i < ts->max_button_num; i++) {
			input_report_key(ts->input_dev, touch_key_array[i], 0);
		}
	}
#endif

	input_sync(ts->input_dev);

	nvt_diag.touch_frames++;
	nvt_diag.last_valid = jiffies;
	if (finger_cnt) {
		nvt_diag.contact_frames++;
		nvt_diag.contacts += finger_cnt;
	}
	if (ts->pen_support) {
/*
		//--- dump pen buf ---
		printk("%02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X\n",
			point_data[66], point_data[67], point_data[68], point_data[69], point_data[70],
			point_data[71], point_data[72], point_data[73], point_data[74], point_data[75],
			point_data[76], point_data[77], point_data[78], point_data[79]);
*/
#if CHECK_PEN_DATA_CHECKSUM
		if (nvt_ts_pen_data_checksum(&point_data[66], PEN_DATA_LEN)) {
			// pen data packet checksum not match, skip it
			nvt_diag.pen_errors++;
			nvt_diag.last_fault = jiffies;
			goto XFER_ERROR;
		}
#endif // #if CHECK_PEN_DATA_CHECKSUM

		// parse and handle pen report
		pen_format_id = point_data[66];
		if (pen_format_id != 0xFF) {
			if (pen_format_id == 0x01) {
				// report pen data
				pen_x = (uint32_t)(point_data[67] << 8) + (uint32_t)(point_data[68]);
				pen_y = (uint32_t)(point_data[69] << 8) + (uint32_t)(point_data[70]);
				//peridot-867],fangzhihua.wt, 20240327, TP coord rotate 270 because camera rotated 90
				if ((pen_y > PEN_MAX_HEIGHT) || (pen_x > PEN_MAX_WIDTH)){
					nvt_diag.pen_errors++;
					nvt_diag.last_fault = jiffies;
					goto XFER_ERROR;
				}
				ts->pen_was_active = true;

				pen_pressure = (uint32_t)(point_data[71] << 8) + (uint32_t)(point_data[72]);
				pen_tilt_x = (int32_t)point_data[73];
				pen_tilt_y = (int32_t)point_data[74];
				pen_distance = (uint32_t)(point_data[75] << 8) + (uint32_t)(point_data[76]);
				pen_btn1 = (uint32_t)(point_data[77] & 0x01);
				pen_btn2 = (uint32_t)((point_data[77] >> 1) & 0x01);
				pen_battery = (uint32_t)point_data[78];
				//printk("x=%d,y=%d,p=%d,tx=%d,ty=%d,d=%d,b1=%d,b2=%d,bat=%d\n", pen_x, pen_y, pen_pressure,
						//pen_tilt_x, pen_tilt_y, pen_distance, pen_btn1, pen_btn2, pen_battery);
				//+peridot-867],fangzhihua.wt, 20240327, TP coord rotate 270 because camera rotated 90
				input_report_abs(ts->pen_input_dev, ABS_X, pen_x);
				input_report_abs(ts->pen_input_dev, ABS_Y, pen_y);
				//-peridot-867],fangzhihua.wt, 20240327, TP coord rotate 270 because camera rotated 90
				input_report_abs(ts->pen_input_dev, ABS_PRESSURE, pen_pressure);
				input_report_key(ts->pen_input_dev, BTN_TOUCH, !!pen_pressure);
				input_report_abs(ts->pen_input_dev, ABS_TILT_X, pen_tilt_x);
				input_report_abs(ts->pen_input_dev, ABS_TILT_Y, pen_tilt_y);
				input_report_abs(ts->pen_input_dev, ABS_DISTANCE, pen_distance);
				input_report_key(ts->pen_input_dev, BTN_TOOL_PEN, !!pen_distance || !!pen_pressure);
				input_report_key(ts->pen_input_dev, BTN_STYLUS, pen_btn1);
				input_report_key(ts->pen_input_dev, BTN_STYLUS2, pen_btn2);
				// TBD: pen battery event report
//+  fangzhihua.wt,20240429,add Lenove DDA patch
				// ioctl-DAA Buffering pen raw data
				{
					unsigned long pen_flags;

					frame_time = (u16)jiffies_to_msecs(jiffies);
					spin_lock_irqsave(&pen_buffer_lock, pen_flags);
					ppen_info  = (struct lenovo_pen_info *)&pen_buffer[0];
					ppen_info += pen_buffer_wp;
					memset(ppen_info, 0, sizeof(struct lenovo_pen_info));
					ppen_info->coords.status = 1;
					ppen_info->coords.tool_type = DATA_TYPE_RAW;
					ppen_info->coords.tilt_x = pen_tilt_x;
					ppen_info->coords.tilt_y = pen_tilt_y;
					ppen_info->coords.x = pen_x/10;
					ppen_info->coords.y = pen_y/10;
					ppen_info->coords.p = pen_pressure;
					ppen_info->frame_no = pen_frame_no;
					ppen_info->frame_t = frame_time;
					ppen_info->data_type = DATA_TYPE_RAW;
					pen_frame_no++;
					if (MAX_IO_CONTROL_REPORT > pen_report_num)
						pen_report_num++;
					pen_buffer_wp++;
					if (LENOVO_MAX_BUFFER == pen_buffer_wp)
						pen_buffer_wp = 0;
					spin_unlock_irqrestore(&pen_buffer_lock, pen_flags);
				}
//- fangzhihua.wt,20240429,add Lenove DDA patch
				// NVT_LOG("pen_battery=%d\n", pen_battery);
			} else if (pen_format_id == 0xF0) {
//+penlink,fangzhihua.wt ,20240426,add patch
#if NVT_REPORT_PEN_MAC_ADDR
				pen_mac_addr[0] = point_data[67];
				pen_mac_addr[1] = point_data[68];
				pen_mac_addr[2] = point_data[69];
				pen_mac_addr[3] = point_data[70];
				pen_mac_addr[4] = point_data[71];
				pen_mac_addr[5] = point_data[72];
				//report MAC addr
				if(memcmp(pen_mac_addr,pen_mac_addr_pre,sizeof(pen_mac_addr_pre))){
					/*
					 * This used to log on every pen report, i.e. a
					 * printk per contact (rate limited or not), which costs
					 * time in the input path and churns the dmesg ring
					 * buffer during long screen-on sessions. Log only when
					 * the MAC actually changes, which is what the uevent
					 * already keys off.
					 */
					NVT_LOG("pen_mac_addr2=%02x:%02x:%02x:%02x:%02x:%02x",
					pen_mac_addr[5],pen_mac_addr[4],
					pen_mac_addr[3],pen_mac_addr[2],
					pen_mac_addr[1],pen_mac_addr[0]);
					kobject_uevent(&nvt_ts_pdev->dev.kobj,KOBJ_CHANGE);
					memcpy(pen_mac_addr_pre,pen_mac_addr,6);
				}
#endif
				goto XFER_ERROR;
			}  else if (pen_format_id == 0xF1) {
#if NVT_REPORT_PEN_ID
				ts->penid.results[0] = 0xA5;
				ts->penid.results[1] = 0x5A;

				ts->penid.id[0] = point_data[67];
				ts->penid.id[1] = point_data[68];
				ts->penid.id[2] = point_data[69];
				ts->penid.id[3] = point_data[70];
				ts->penid.id[4] = point_data[71];
				ts->penid.id[5] = point_data[72];
				ts->penid.id[6] = point_data[73];
				ts->penid.checksum = point_data[74];
				ts->penid.type = point_data[75];
				NVT_LOG("pen_id 0x%X 0x%X 0x%X 0x%X 0x%X 0x%X 0x%X, checksum 0x%X, type 0x%X\n",
						point_data[67], point_data[68], point_data[69], point_data[70],
						point_data[71], point_data[72], point_data[73], point_data[74],
						point_data[75]);
#endif
				goto XFER_ERROR;
//-penlink,fangzhihua.wt ,20240426,add patch
			} else {
				nvt_diag.pen_errors++;
				nvt_diag.last_fault = jiffies;
				pr_err_ratelimited("[NVT-ts] unknown pen format id: 0x%02x\n", pen_format_id);
				goto XFER_ERROR;
			}
		} else { // pen_format_id = 0xFF, i.e. no pen present
			if (!ts->pen_was_active)
				goto skip_pen_sync;
			ts->pen_was_active = false;
			input_report_abs(ts->pen_input_dev, ABS_X, 0);
			input_report_abs(ts->pen_input_dev, ABS_Y, 0);
			input_report_abs(ts->pen_input_dev, ABS_PRESSURE, 0);
			input_report_abs(ts->pen_input_dev, ABS_TILT_X, 0);
			input_report_abs(ts->pen_input_dev, ABS_TILT_Y, 0);
			input_report_abs(ts->pen_input_dev, ABS_DISTANCE, 0);
			input_report_key(ts->pen_input_dev, BTN_TOUCH, 0);
			input_report_key(ts->pen_input_dev, BTN_TOOL_PEN, 0);
			input_report_key(ts->pen_input_dev, BTN_STYLUS, 0);
			input_report_key(ts->pen_input_dev, BTN_STYLUS2, 0);
//-penlink,fangzhihua.wt ,20240426,add patch
#if NVT_REPORT_PEN_MAC_ADDR
			memset(pen_mac_addr,0,sizeof(pen_mac_addr));
#endif
//-penlink,fangzhihua.wt ,20240426,add patch
#if NVT_TOUCH_EXT_PROC && NVT_CUST_PROC_CMD
			nvt_rek_schedule(250);
#endif
		}

		nvt_awake_err_streak = 0;
		nvt_diag.pen_frames++;
		input_sync(ts->pen_input_dev);
skip_pen_sync: ;
	} /* if (ts->pen_support) */

#if NVT_TOUCH_EXT_PROC && NVT_CUST_PROC_CMD
	/* Do not recalibrate over a real finger or pen. If a periodic ReK became
	 * due during gameplay, use the first short all-contacts-released gap. */
	nvt_awake_err_streak = 0;
	if (finger_cnt > 0 ||
	    (ts->pen_support && (pen_pressure > 0 || pen_distance > 0)))
		nvt_rek_note_activity();
	else
		nvt_rek_note_release();
#endif
	goto out_unlock;

XFER_ERROR:
	if (!bTouchIsAwake || !ts->irq_enabled) {
		nvt_awake_err_streak = 0;
		nvt_release_contacts();
	} else if (++nvt_awake_err_streak >= 3) {
		/* Release stuck contacts/pen after 3 consecutive awake errors. */
		nvt_release_contacts();
		nvt_awake_err_streak = 0;
	}
out_unlock:
	mutex_unlock(&ts->lock);
	return IRQ_HANDLED;
}


/*******************************************************
Description:
	Novatek touchscreen check chip version trim function.

return:
	Executive outcomes. 0---NVT IC. -1---not NVT IC.
*******************************************************/
static int32_t nvt_ts_check_chip_ver_trim(struct nvt_ts_hw_reg_addr_info hw_regs)
{
	uint8_t buf[8] = {0};
	int32_t retry = 0;
	int32_t list = 0;
	int32_t i = 0;
	int32_t found_nvt_chip = 0;
	int32_t ret = -1;
	uint8_t enb_casc = 0;

	/* hw reg mapping */
	ts->chip_ver_trim_addr = hw_regs.chip_ver_trim_addr;
	ts->swrst_sif_addr = hw_regs.swrst_sif_addr;
	ts->crc_err_flag_addr = hw_regs.crc_err_flag_addr;

	NVT_LOG("check chip ver trim with chip_ver_trim_addr=0x%06x, "
			"swrst_sif_addr=0x%06x, crc_err_flag_addr=0x%06x\n",
			ts->chip_ver_trim_addr, ts->swrst_sif_addr, ts->crc_err_flag_addr);

	//---Check for 5 times---
	for (retry = 5; retry > 0; retry--) {

		nvt_bootloader_reset();

		nvt_set_page(ts->chip_ver_trim_addr);

		buf[0] = ts->chip_ver_trim_addr & 0x7F;
		buf[1] = 0x00;
		buf[2] = 0x00;
		buf[3] = 0x00;
		buf[4] = 0x00;
		buf[5] = 0x00;
		buf[6] = 0x00;
		CTP_SPI_WRITE(ts->client, buf, 7);

		buf[0] = ts->chip_ver_trim_addr & 0x7F;
		buf[1] = 0x00;
		buf[2] = 0x00;
		buf[3] = 0x00;
		buf[4] = 0x00;
		buf[5] = 0x00;
		buf[6] = 0x00;
		CTP_SPI_READ(ts->client, buf, 7);
		NVT_LOG("buf[1]=0x%02X, buf[2]=0x%02X, buf[3]=0x%02X, buf[4]=0x%02X, buf[5]=0x%02X, buf[6]=0x%02X\n",
			buf[1], buf[2], buf[3], buf[4], buf[5], buf[6]);

		// compare read chip id on supported list
		for (list = 0; list < (sizeof(trim_id_table) / sizeof(struct nvt_ts_trim_id_table)); list++) {
			found_nvt_chip = 0;

			// compare each byte
			for (i = 0; i < NVT_ID_BYTE_MAX; i++) {
				if (trim_id_table[list].mask[i]) {
					if (buf[i + 1] != trim_id_table[list].id[i])
						break;
				}
			}

			if (i == NVT_ID_BYTE_MAX) {
				found_nvt_chip = 1;
			}

			if (found_nvt_chip) {
				NVT_LOG("This is NVT touch IC\n");
				if (trim_id_table[list].mmap->ENB_CASC_REG.addr) {
					/* check single or cascade */
					nvt_read_reg(trim_id_table[list].mmap->ENB_CASC_REG, &enb_casc);
					/* NVT_LOG("ENB_CASC=0x%02X\n", enb_casc); */
					if (enb_casc & 0x01) {
						NVT_LOG("Single Chip\n");
						ts->mmap = trim_id_table[list].mmap;
						ts->is_cascade = false;
					} else {
						NVT_LOG("Cascade Chip\n");
						ts->mmap = trim_id_table[list].mmap_casc;
						ts->is_cascade = true;
					}
				} else {
					/* for chip that do not have ENB_CASC */
					ts->mmap = trim_id_table[list].mmap;
				}
				ts->hw_crc = trim_id_table[list].hwinfo->hw_crc;
				ts->auto_copy = trim_id_table[list].hwinfo->auto_copy;

				/* hw reg re-mapping */
				ts->chip_ver_trim_addr = trim_id_table[list].hwinfo->hw_regs->chip_ver_trim_addr;
				ts->swrst_sif_addr = trim_id_table[list].hwinfo->hw_regs->swrst_sif_addr;
				ts->crc_err_flag_addr = trim_id_table[list].hwinfo->hw_regs->crc_err_flag_addr;

				NVT_LOG("set reg chip_ver_trim_addr=0x%06x, "
						"swrst_sif_addr=0x%06x, crc_err_flag_addr=0x%06x\n",
						ts->chip_ver_trim_addr, ts->swrst_sif_addr, ts->crc_err_flag_addr);

				ret = 0;
				goto out;
			} else {
				ts->mmap = NULL;
				ret = -1;
			}
		}

		msleep(10);
	}

out:
	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen check chip version trim loop
	function. Check chip version trim via hw regs table.

return:
	Executive outcomes. 0---NVT IC. -1---not NVT IC.
*******************************************************/
static int32_t nvt_ts_check_chip_ver_trim_loop(void) 
{
    uint8_t i = 0;
	int32_t ret = 0;

	struct nvt_ts_hw_reg_addr_info hw_regs_table[] = {
		hw_reg_addr_info,
		hw_reg_addr_info_old_w_isp,
		hw_reg_addr_info_legacy_w_isp
	};

	for (i = 0; i < (sizeof(hw_regs_table) / sizeof(struct nvt_ts_hw_reg_addr_info)); i++) {
        //---check chip version trim---
		ret = nvt_ts_check_chip_ver_trim(hw_regs_table[i]);
		if (!ret) {
			break;
		}
	}
	return ret;
}

#if IS_ENABLED(NVT_DRM_PANEL_NOTIFY) || IS_ENABLED(NVT_QCOM_PANEL_EVENT_NOTIFY)
static int nvt_ts_check_dt(struct device_node *np)
{
	int i;
	int count;
	struct device_node *node;
	struct drm_panel *panel;

	count = of_count_phandle_with_args(np, "panel", NULL);
	if (count <= 0)
		return 0;

	for (i = 0; i < count; i++) {
		node = of_parse_phandle(np, "panel", i);
		panel = of_drm_find_panel(node);
		of_node_put(node);
		if (!IS_ERR(panel)) {
			active_panel = panel;
			return 0;
		}
	}

	return PTR_ERR(panel);
}
#endif

#if NVT_CUST_PROC_CMD
/*
 * Restore cached settings only after verified firmware startup.
 * nvt_fwu_wq is single-threaded, so restores cannot overtake
 * the firmware work item that schedules them.
 */
void nvt_schedule_restore_cmd(void)
{
#if NVT_CUST_PROC_CMD
	if (!READ_ONCE(nvt_restore_ready) || !nvt_fwu_wq ||
	    !READ_ONCE(bTouchIsAwake) || READ_ONCE(ts->fw_update_stat) != 1)
		return;
	atomic_set(&nvt_restore_retries, 0);
	mod_delayed_work(nvt_fwu_wq, &ts_restore_cmd_work, 0);
#endif
}

static void nvt_restore_cmd_func(struct work_struct *work)
{
	int ret = 0;

	if (!READ_ONCE(bTouchIsAwake) || READ_ONCE(ts->fw_update_stat) != 1)
		return;
#if NVT_TOUCH_EXT_PROC && NVT_CUST_PROC_CMD
	(void)nvt_diag_mode_reset();
#endif
#if NVT_EDGE_REJECT
	ret = nvt_edge_reject_set(ts->edge_reject_state);
	if (ret)
		goto failed;
#endif
#if NVT_EDGE_GRID_ZONE
	ret = nvt_edge_grid_zone_set(ts->edge_grid_zone_info.degree,
				     ts->edge_grid_zone_info.direction,
				     ts->edge_grid_zone_info.y1,
				     ts->edge_grid_zone_info.y2);
	if (ret)
		goto failed;
#endif
#if NVT_PALM_MODE
	ret = nvt_game_mode_set(ts->game_mode_state);
	if (ret)
		goto failed;
#endif
#if NVT_SUPPORT_PEN
	ret = nvt_support_pen_set(ts->pen_state);
	if (ret)
		goto failed;
#endif
#if NVT_DPR_SWITCH
	WRITE_ONCE(ts->fw_pen_state, 0);
#endif
#if NVT_TOUCH_EXT_PROC
	if (ts->probe_state == 1)
		ts->probe_state = 0;
#endif
	return;

failed:
	NVT_ERR("settings restore failed: %d\n", ret);
	if (READ_ONCE(nvt_restore_ready) && READ_ONCE(bTouchIsAwake) &&
	    READ_ONCE(ts->fw_update_stat) == 1 &&
	    atomic_inc_return(&nvt_restore_retries) <= 3)
		queue_delayed_work(nvt_fwu_wq, &ts_restore_cmd_work,
				   msecs_to_jiffies(200));
}
#endif
//+penlink,fangzhihua.wt ,20240426,add patch
#if NVT_REPORT_PEN_MAC_ADDR
int ts_pen_mac_addr_uevent(struct device *dev, struct kobj_uevent_env *env)
{
	int ret = 0;

	NVT_LOG("pen_mac_addr=%02x:%02x:%02x:%02x:%02x:%02x",
		pen_mac_addr[5],pen_mac_addr[4],
		pen_mac_addr[3],pen_mac_addr[2],
		pen_mac_addr[1],pen_mac_addr[0]);
	NVT_LOG("pen_mac_addr_pre=%02x:%02x:%02x:%02x:%02x:%02x",
		pen_mac_addr_pre[5],pen_mac_addr_pre[4],
		pen_mac_addr_pre[3],pen_mac_addr_pre[2],
		pen_mac_addr_pre[1],pen_mac_addr_pre[0]);
//+peridot-11323,fangzhihua.wt,20240614,penlink, add UEVENT
	ret = add_uevent_var(env,"UEVENT_TO=PEN_FRAMEWORK");
   	if(ret)
		NVT_LOG("UEVENT_TO=PEN_FRAMEWORK error");
//-peridot-11323,fangzhihua.wt,20240614,penlink, add get Pen_ID info
	ret = add_uevent_var(env,"MAC=%02x:%02x:%02x:%02x:%02x:%02x",
		pen_mac_addr[5],pen_mac_addr[4],
		pen_mac_addr[3],pen_mac_addr[2],
		pen_mac_addr[1],pen_mac_addr[0]);

	if(ret)
		return ret;
	ret = add_uevent_var(env,"INFO=2;100;0xffff;0xffff;0x3fffff");
	if(ret)
	{
		NVT_LOG("INFO=2;100;0xffff;0xffff;0x3fffff error");
		return ret;
	}
	ret = add_uevent_var(env,"TYPE=TP");
	if(ret)
	{
		NVT_LOG("TYPE=TP error");
		return ret;
	}
	ret = add_uevent_var(env,"TOUCH_INFORMATION=08");
	if(ret)
	{
		NVT_LOG("TOUCH_INFORMATION=08 error");
		return ret;
	}

	return 0;
}
#endif

#if IS_ENABLED(NVT_PLATFORM_DRIVER)
static void nvt_ts_pdev_release(struct device *dev)
{
    kfree(nvt_ts_pdev);
}

static int32_t nvt_ts_platform_device_init(void)
{
	int32_t ret = 0;

	nvt_ts_pdev = kzalloc(sizeof(struct platform_device), GFP_KERNEL);
	if (!nvt_ts_pdev)
		return -ENOMEM;

	nvt_ts_pdev->name = NVT_PLATFORM_DRIVER_NAME;
	nvt_ts_pdev->id = PLATFORM_DEVID_NONE;
	nvt_ts_pdev->num_resources = 0;
	nvt_ts_pdev->dev.platform_data = ts;
	nvt_ts_pdev->dev.release = nvt_ts_pdev_release;

	ret = platform_device_register(nvt_ts_pdev);
	if (ret) {
		NVT_ERR("failed register nvt platform device, %d", ret);
	}

	return ret;
}
#endif
//-penlink,fangzhihua.wt ,20240426,add patch
//+chklst-98554,fangzhihua.wt,add,20240338,add pinctrl to cs,irq,int
#ifdef CONFIG_SPI_CS_ONTROL
static int nvt_cs_init_dts(struct nvt_ts_data *ts)
{
	int ret = 0;

	nt36532_pinctrl = devm_pinctrl_get(ts->client->controller->dev.parent);
	if (IS_ERR_OR_NULL(nt36532_pinctrl)) {
		NVT_ERR("Failed to get pinctrl handler[need confirm]");
		nt36532_pinctrl = NULL;
		goto err_gpio_config_failed;
	}

	nt36532_spi_cs_low = pinctrl_lookup_state(
				nt36532_pinctrl, PINCTRL_STATE_SPI_CS_LOW);
	if (IS_ERR_OR_NULL(nt36532_spi_cs_low)) {
		ret = nt36532_spi_cs_low ? PTR_ERR(nt36532_spi_cs_low) : -ENOENT;
		NVT_ERR("Failed to get pinctrl state:%s, r:%d",PINCTRL_STATE_SPI_CS_LOW, ret);
		nt36532_spi_cs_low = NULL;
		goto err_pinctrl_failed;
	}
	nt36532_spi_cs_high = pinctrl_lookup_state(
				nt36532_pinctrl, PINCTRL_STATE_SPI_CS_HIGH);
	if (IS_ERR_OR_NULL(nt36532_spi_cs_high)) {
		ret = nt36532_spi_cs_high ? PTR_ERR(nt36532_spi_cs_high) : -ENOENT;
		NVT_ERR("Failed to get pinctrl state:%s, r:%d",PINCTRL_STATE_SPI_CS_HIGH, ret);
		nt36532_spi_cs_high = NULL;
		goto err_pinctrl_failed;
	}

	nt36532_int_active = pinctrl_lookup_state(
				nt36532_pinctrl, PINCTRL_STATE_INT_ACTIVE);
	if (IS_ERR_OR_NULL(nt36532_int_active)) {
		ret = nt36532_int_active ? PTR_ERR(nt36532_int_active) : -ENOENT;
		NVT_ERR("Failed to get pinctrl state:%s, r:%d",PINCTRL_STATE_INT_ACTIVE, ret);
		nt36532_int_active = NULL;
		goto err_pinctrl_failed;
	}

	nt36532_int_suspend = pinctrl_lookup_state(
				nt36532_pinctrl, PINCTRL_STATE_INT_SUSPEND);
	if (IS_ERR_OR_NULL(nt36532_int_suspend)) {
		ret = nt36532_int_suspend ? PTR_ERR(nt36532_int_suspend) : -ENOENT;
		NVT_ERR("Failed to get pinctrl state:%s, r:%d",PINCTRL_STATE_INT_SUSPEND, ret);
		nt36532_int_suspend = NULL;
		goto err_pinctrl_failed;
	}

	nt36532_rst_active = pinctrl_lookup_state(
				nt36532_pinctrl, PINCTRL_STATE_RST_ACTIVE);
	if (IS_ERR_OR_NULL(nt36532_rst_active)) {
		NVT_LOG("Optional pinctrl state %s not found\n", PINCTRL_STATE_RST_ACTIVE);
		nt36532_rst_active = NULL;
	}

	nt36532_rst_suspend = pinctrl_lookup_state(
				nt36532_pinctrl, PINCTRL_STATE_RST_SUSPEND);
	if (IS_ERR_OR_NULL(nt36532_rst_suspend)) {
		NVT_LOG("Optional pinctrl state %s not found\n", PINCTRL_STATE_RST_SUSPEND);
		nt36532_rst_suspend = NULL;
	}

/* +PERIDOT-12531,fangzhihua.wt,20240918,add to fix current is biger than that needed 1-2mA after screenoff then close keyboard */
	/*nt36532_1p8v_en_high = pinctrl_lookup_state(
				nt36532_pinctrl, PINCTRL_STATE_1P8V_EN_HIGH);
	if (IS_ERR_OR_NULL(nt36532_pinctrl)) {
		ret = PTR_ERR(nt36532_pinctrl);
		NVT_ERR("Failed to get pinctrl state:%s, r:%d",PINCTRL_STATE_1P8V_EN_HIGH, ret);
		nt36532_pinctrl = NULL;
		goto err_pinctrl_failed;
	}*/
	nt36532_1p8v_en_low = pinctrl_lookup_state(
				nt36532_pinctrl, PINCTRL_STATE_1P8V_EN_LOW);
	if (IS_ERR_OR_NULL(nt36532_1p8v_en_low)) {
		ret = nt36532_1p8v_en_low ? PTR_ERR(nt36532_1p8v_en_low) : -ENOENT;
		NVT_ERR("Failed to get pinctrl state:%s, r:%d",PINCTRL_STATE_1P8V_EN_LOW, ret);
		nt36532_1p8v_en_low = NULL;
		goto err_pinctrl_failed;
	}
	/*nt36532_bias_n_en_high = pinctrl_lookup_state(
				nt36532_pinctrl, PINCTRL_STATE_BIASN_EN_HIGH);
	if (IS_ERR_OR_NULL(nt36532_pinctrl)) {
		ret = PTR_ERR(nt36532_pinctrl);
		NVT_ERR("Failed to get pinctrl state:%s, r:%d",PINCTRL_STATE_BIASN_EN_HIGH, ret);
		nt36532_pinctrl = NULL;
		goto err_pinctrl_failed;
	}*/
	nt36532_bias_n_en_low = pinctrl_lookup_state(
				nt36532_pinctrl, PINCTRL_STATE_BIASN_EN_LOW);
	if (IS_ERR_OR_NULL(nt36532_bias_n_en_low)) {
		ret = nt36532_bias_n_en_low ? PTR_ERR(nt36532_bias_n_en_low) : -ENOENT;
		NVT_ERR("Failed to get pinctrl state:%s, r:%d",PINCTRL_STATE_BIASN_EN_LOW, ret);
		nt36532_bias_n_en_low = NULL;
		goto err_pinctrl_failed;
	}
	/*nt36532_bias_p_en_high = pinctrl_lookup_state(
				nt36532_pinctrl, PINCTRL_STATE_BIASP_EN_HIGH);
	if (IS_ERR_OR_NULL(nt36532_pinctrl)) {
		ret = PTR_ERR(nt36532_pinctrl);
		NVT_ERR("Failed to get pinctrl state:%s, r:%d",PINCTRL_STATE_BIASP_EN_HIGH, ret);
		nt36532_pinctrl = NULL;
		goto err_pinctrl_failed;
	}*/
	nt36532_bias_p_en_low = pinctrl_lookup_state(
				nt36532_pinctrl, PINCTRL_STATE_BIASP_EN_LOW);
	if (IS_ERR_OR_NULL(nt36532_bias_p_en_low)) {
		ret = nt36532_bias_p_en_low ? PTR_ERR(nt36532_bias_p_en_low) : -ENOENT;
		NVT_ERR("Failed to get pinctrl state:%s, r:%d",PINCTRL_STATE_BIASP_EN_LOW, ret);
		nt36532_bias_p_en_low = NULL;
		goto err_pinctrl_failed;
	}
/* -PERIDOT-12531,fangzhihua.wt,20240918,add to fix current is biger than that needed 1-2mA after screenoff then close keyboard */

/*+chklst-98554,fangzhihua.wt,add, 20240330, add pinctrl ID0 to control VDD 1.8V*/
	nt36532_gpio184_low = pinctrl_lookup_state(
				nt36532_pinctrl, PINCTRL_STATE_GPIO184_LOW);
	if (IS_ERR_OR_NULL(nt36532_gpio184_low)) {
		NVT_LOG("Failed to get pinctrl state:%s\n", PINCTRL_STATE_GPIO184_LOW);
		nt36532_gpio184_low = NULL;
	}
	nt36532_gpio184_high = pinctrl_lookup_state(
				nt36532_pinctrl, PINCTRL_STATE_GPIO184_HIGH);
	if (IS_ERR_OR_NULL(nt36532_gpio184_high)) {
		NVT_LOG("Failed to get pinctrl state:%s\n", PINCTRL_STATE_GPIO184_HIGH);
		nt36532_gpio184_high = NULL;
	}
/*-chklst-98554,fangzhihua.wt,add, 20240330, add pinctrl ID0 to control VDD 1.8V*/
	return 0;

err_gpio_config_failed:
err_pinctrl_failed:
	pinctrl_put(nt36532_pinctrl);
	nt36532_pinctrl = NULL;

	return ret;
}

void nvt_set_cs(u8 val)
{
	NVT_LOG("nvt_set_cs =%d :0 is low, 1 is high \n", val);

	if (nt36532_pinctrl) {
		if (val) {
			if (!IS_ERR_OR_NULL(nt36532_spi_cs_high))
				pinctrl_select_state(nt36532_pinctrl, nt36532_spi_cs_high);
			if (!IS_ERR_OR_NULL(nt36532_gpio184_high))
				pinctrl_select_state(nt36532_pinctrl, nt36532_gpio184_high);
		} else {
			if (!IS_ERR_OR_NULL(nt36532_spi_cs_low))
				pinctrl_select_state(nt36532_pinctrl, nt36532_spi_cs_low);
/*chklst-98554,fangzhihua.wt,add, 20240330, add pinctrl ID0 to control VDD 1.8V*/
			if (!IS_ERR_OR_NULL(nt36532_gpio184_low))
				pinctrl_select_state(nt36532_pinctrl, nt36532_gpio184_low);
		}
	}
}

/* +PERIDOT-12531,fangzhihua.wt,20240918,add to fix current is biger than that needed 1-2mA after screenoff then close keyboard */
void hall_close_tp_poweroff(void)
{
	int err = 0;

	if (!ts || !nt36532_pinctrl)
		return;

	mutex_lock(&ts->lock);
	if (bTouchIsAwake) {
		mutex_unlock(&ts->lock);
		NVT_LOG("%s: touch is awake; skipping poweroff\n", __func__);
		return;
	}
	nvt_irq_enable(false);
#if WAKEUP_GESTURE
	nvt_irq_wake_disable();
#endif
	nvt_invalidate_page_cache();
	mutex_unlock(&ts->lock);

	synchronize_irq(ts->client->irq);

	NVT_LOG(" start %s  \n", __func__);
	if (!IS_ERR_OR_NULL(nt36532_1p8v_en_low)) {
		err = pinctrl_select_state(nt36532_pinctrl, nt36532_1p8v_en_low);
		if (err < 0)
			NVT_ERR("Failed to select nt36532_1p8v_en_low, ret:%d", err);
	}
	if (!IS_ERR_OR_NULL(nt36532_bias_n_en_low)) {
		err = pinctrl_select_state(nt36532_pinctrl, nt36532_bias_n_en_low);
		if (err < 0)
			NVT_ERR("Failed to select nt36532_bias_n_en_low, ret:%d", err);
	}
	if (!IS_ERR_OR_NULL(nt36532_bias_p_en_low)) {
		err = pinctrl_select_state(nt36532_pinctrl, nt36532_bias_p_en_low);
		if (err < 0)
			NVT_ERR("Failed to select nt36532_bias_p_en_low, ret:%d", err);
	}
	msleep(10);
	if (!IS_ERR_OR_NULL(nt36532_spi_cs_low)) {
		err = pinctrl_select_state(nt36532_pinctrl, nt36532_spi_cs_low);
		if (err < 0)
			NVT_ERR("Failed to select nt36532_spi_cs_low, ret:%d", err);
	}
	if (nt36532_ts_gpio_suspend() < 0)
		NVT_LOG("Failed to select rst/eint suspend state");
}
/* -PERIDOT-12531,fangzhihua.wt,20240918,add to fix current is biger than that needed 1-2mA after screenoff then close keyboard */

int nt36532_ts_gpio_active(void)
{
	int ret = 0;

	if (nt36532_pinctrl) {
		if (!IS_ERR_OR_NULL(nt36532_int_active)) {
			ret = pinctrl_select_state(nt36532_pinctrl, nt36532_int_active);
			if (ret < 0)
				NVT_ERR("Failed to select int active state, ret:%d", ret);
		}
		if (!IS_ERR_OR_NULL(nt36532_rst_active)) {
			ret = pinctrl_select_state(nt36532_pinctrl, nt36532_rst_active);
			if (ret < 0)
				NVT_ERR("Failed to select rst active state, ret:%d", ret);
		}
	}
	return 0;
}

int nt36532_ts_gpio_suspend(void)
{
	int ret = 0;

	if (nt36532_pinctrl) {
		if (!IS_ERR_OR_NULL(nt36532_int_suspend)) {
			ret = pinctrl_select_state(nt36532_pinctrl, nt36532_int_suspend);
			if (ret < 0)
				NVT_ERR("Failed to select int suspend state, ret:%d", ret);
		}
		if (!IS_ERR_OR_NULL(nt36532_rst_suspend)) {
			ret = pinctrl_select_state(nt36532_pinctrl, nt36532_rst_suspend);
			if (ret < 0)
				NVT_ERR("Failed to select rst suspend state, ret:%d", ret);
		}
	}
	return 0;
}
#endif
//-chklst-98554,fangzhihua.wt,add,20240338,add pinctrl to cs,irq,int
//+peridot-2133,fangzhihua.wt ,change,20240419, fix for TP chanrging state
static int nvt_charger_usb_statte(void)
{
	int ret = 0;
	struct power_supply *psy = NULL;
	union power_supply_propval prop;

	if (READ_ONCE(ts->fw_update_stat) != 1)
		return -EAGAIN;

	psy = power_supply_get_by_name("primary_chg");
	if (!psy)
		return -ENODEV;
	if (psy) {
		ret = power_supply_get_property(psy,POWER_SUPPLY_PROP_USB_TYPE,&prop);// PRESENT  POWER_SUPPLY_PROP_ONLINE
		if (ret < 0) {
			NVT_ERR("Couldn't get POWER_SUPPLY_PROP_USB_TYPE rc=%d\n", ret);
		} else {
			ts->usb_plug_status = prop.intval;
			//NVT_LOG("boot check usb_plug_status = %d\n", ts->usb_plug_status);
		}
	}
	power_supply_put(psy);
	//NVT_LOG("nvt_charger_usb_statte  ts->usb_plug_status = %d\n",ts->usb_plug_status);

	return ret;
}


static void nvt_charger_notify_work(struct work_struct *work)
{
	int __maybe_unused ret;
        int usb_plug_old_status = ts->usb_plug_status;

	//NVT_LOG("nvt_charger_notify_work  start \n");

	if (NULL == work) {
		NVT_ERR("%s:  parameter work are null!\n", __func__);
		return;
	}
	if (!bTouchIsAwake){
		NVT_ERR("%s: TP is suspend! \n", __func__);
		return;
	}
	ret = nvt_charger_usb_statte();
	if (ret < 0)
		NVT_ERR("get nvt_charger_usb_statte  error \n");
	else {
		if ((usb_plug_old_status != ts->usb_plug_status) ||
		    READ_ONCE(need_write_charger_state_flag)) {
			if (ts->usb_plug_status == 0) {
				NVT_LOG("USB plug out");
				ret = nvt_set_charger(USB_DETECT_OUT);
			} else {
				NVT_LOG("USB plug in");
				ret = nvt_set_charger(USB_DETECT_IN);
			}
			if (ret) {
				WRITE_ONCE(need_write_charger_state_flag, true);
				NVT_ERR("charger mode pending: %d\n", ret);
				if (READ_ONCE(bTouchIsAwake) && ts->nvt_charger_notify_wq)
					mod_delayed_work(ts->nvt_charger_notify_wq,
							 &ts->charger_notify_work,
							 msecs_to_jiffies(1500));
			} else {
				WRITE_ONCE(need_write_charger_state_flag, false);
#if NVT_TOUCH_EXT_PROC && NVT_CUST_PROC_CMD
				nvt_rek_schedule(2500);
#endif
			}
		}
	}
	/* Fallback polling only if event-driven power_supply notifier failed to register. */
	if (!ts->charger_notif_registered && READ_ONCE(bTouchIsAwake) &&
	    ts->nvt_charger_notify_wq)
		mod_delayed_work(ts->nvt_charger_notify_wq,
				 &ts->charger_notify_work, msecs_to_jiffies(1500));
}

static int nvt_charger_notifier_callback(struct notifier_block *nb,
					 unsigned long event, void *v)
{
	struct nvt_ts_data *data = container_of(nb, struct nvt_ts_data, charger_notif);
	struct power_supply *psy = v;

	if (event != PSY_EVENT_PROP_CHANGED || !psy || !psy->desc || !psy->desc->name)
		return NOTIFY_OK;
	if (strcmp(psy->desc->name, "primary_chg") != 0 &&
	    strcmp(psy->desc->name, "usb") != 0)
		return NOTIFY_OK;

	if (READ_ONCE(bTouchIsAwake) && data->nvt_charger_notify_wq)
		mod_delayed_work(data->nvt_charger_notify_wq,
				 &data->charger_notify_work,
				 msecs_to_jiffies(100));
	return NOTIFY_OK;
}

void nvt_charger_init(void)
{
	int ret = 0;
	struct power_supply *psy = NULL;
	union power_supply_propval prop;

	NVT_LOG("nvt_charger_init start \n");

	INIT_DELAYED_WORK(&ts->charger_notify_work, nvt_charger_notify_work);
	ts->nvt_charger_notify_wq = alloc_workqueue("nvt_charger_wq", WQ_UNBOUND | WQ_MEM_RECLAIM, 1);
	if (!ts->nvt_charger_notify_wq) {
		NVT_ERR("allocate nvt_charger_notify_wq failed\n");
		return;
	}

	ts->charger_notif.notifier_call = nvt_charger_notifier_callback;
	ret = power_supply_reg_notifier(&ts->charger_notif);
	if (ret) {
		NVT_ERR("Unable to register charger_notifier: %d (falling back to polling)\n", ret);
		ts->charger_notif_registered = false;
	} else {
		ts->charger_notif_registered = true;
	}

	psy = power_supply_get_by_name("primary_chg");
	if (psy) {
		ret = power_supply_get_property(psy, POWER_SUPPLY_PROP_USB_TYPE, &prop);
		if (ret < 0) {
			NVT_ERR("Couldn't get POWER_SUPPLY_PROP_USB_TYPE rc=%d\n", ret);
		} else {
			ts->usb_plug_status = prop.intval;
			NVT_LOG("boot check usb_plug_status = %d\n", prop.intval);
		}
		power_supply_put(psy);
	}
	NVT_LOG("nvt_charger_init end \n");
}
//-peridot-2133,fangzhihua.wt ,change,20240419, fix for TP chanrging state

//+peridot-10940,fangzhihua.wt,20240611,fix TP no function after fast suspend/resume or resume with screen unlock
static int tp_bootmode;
static void mtk_tp_charger_parse_dt(struct device *dev)
{
	struct device_node *boot_node = NULL;
	struct tag_bootmode *tag = NULL;

	boot_node = of_parse_phandle(dev->of_node, "tp_bootmode", 0);
	if (!boot_node)
		NVT_LOG("%s: failed to get boot mode phandle\n", __func__);
	else {
		tag = (struct tag_bootmode *)of_get_property(boot_node,
							"atag,boot", NULL);
		if (!tag)
			NVT_LOG("%s: failed to get atag,boot\n", __func__);
		else {
			NVT_LOG("%s: size:0x%x tag:0x%x bootmode:0x%x boottype:0x%x\n",
				__func__, tag->size, tag->tag,
				tag->bootmode, tag->boottype);
			tp_bootmode = tag->bootmode;
		}
	}
}
//-peridot-10940,fangzhihua.wt,20240611,fix TP no function after fast suspend/resume or resume with screen unlock
/*******************************************************
Description:
	Novatek touchscreen driver probe function.

return:
	Executive outcomes. 0---succeed. negative---failed
*******************************************************/
static int32_t nvt_ts_probe(struct spi_device *client)
{
	int32_t ret = 0;
#if IS_ENABLED(NVT_DRM_PANEL_NOTIFY) || IS_ENABLED(NVT_QCOM_PANEL_EVENT_NOTIFY)
	struct device_node *dp = NULL;
#endif
#if IS_ENABLED(NVT_QCOM_PANEL_EVENT_NOTIFY)
	void *cookie = NULL;
#endif
#if ((TOUCH_KEY_NUM > 0) || WAKEUP_GESTURE)
	int32_t retry = 0;
#endif

#if IS_ENABLED(NVT_DRM_PANEL_NOTIFY) || IS_ENABLED(NVT_QCOM_PANEL_EVENT_NOTIFY)
	dp = client->dev.of_node;

	ret = nvt_ts_check_dt(dp);
	if (ret == -EPROBE_DEFER) {
		return ret;
	}

	if (ret) {
		ret = -ENODEV;
		return ret;
	}
#endif

	NVT_LOG("start\n");
//+peridot-10940,fangzhihua.wt,20240611,fix TP no function after fast suspend/resume or resume with screen unlock
	mtk_tp_charger_parse_dt(&client->dev);

	/* 8 = KERNEL_POWER_OFF_CHARGING_BOOT */
	/* 9 = LOW_POWER_OFF_CHARGING_BOOT */
	if ((tp_bootmode==8)||(tp_bootmode==9))
	{
		NVT_ERR("power off charging and low power charger, TP not load\n");
		return -1;
	}
//-peridot-10940,fangzhihua.wt,20240611,fix TP no function after fast suspend/resume or resume with screen unlock
	ts = (struct nvt_ts_data *)kzalloc(sizeof(struct nvt_ts_data), GFP_KERNEL);
	if (ts == NULL) {
		NVT_ERR("failed to allocated memory for nvt ts data\n");
		return -ENOMEM;
	}

	ts->xbuf = (uint8_t *)kzalloc(NVT_XBUF_LEN, GFP_KERNEL);
	if (ts->xbuf == NULL) {
		NVT_ERR("kzalloc for xbuf failed!\n");
		ret = -ENOMEM;
		goto err_malloc_xbuf;
	}

	ts->rbuf = (uint8_t *)kzalloc(NVT_READ_LEN, GFP_KERNEL);
	if(ts->rbuf == NULL) {
		NVT_ERR("kzalloc for rbuf failed!\n");
		ret = -ENOMEM;
		goto err_malloc_rbuf;
	}

#if NVT_PM_WAIT_BUS_RESUME_COMPLETE
	ts->dev_pm_suspend = false;
	init_completion(&ts->dev_pm_resume_completion);
#endif /* NVT_PM_WAIT_BUS_RESUME_COMPLETE */

	ts->client = client;
	spi_set_drvdata(client, ts);

	//---prepare for spi parameter---
	if (ts->client->master->flags & SPI_MASTER_HALF_DUPLEX) {
		NVT_ERR("Full duplex not supported by master\n");
		ret = -EIO;
		goto err_ckeck_full_duplex;
	}
	ts->client->bits_per_word = 8;
	ts->client->mode = SPI_MODE_0;

#ifdef CONFIG_MTK_SPI
	/* old usage of MTK spi API */
	memcpy(&ts->spi_ctrl, &spi_ctrdata, sizeof(struct mt_chip_conf));
	ts->client->controller_data = (void *)&ts->spi_ctrl;
#endif

#ifdef CONFIG_SPI_MT65XX
	/* new usage of MTK spi API */
	memcpy(&ts->spi_ctrl, &spi_ctrdata, sizeof(struct mtk_chip_config));
	ts->client->controller_data = (void *)&ts->spi_ctrl;
#endif

	ret = spi_setup(ts->client);
	if (ret < 0) {
		NVT_ERR("Failed to perform SPI setup\n");
		goto err_spi_setup;
	}

	NVT_LOG("mode=%d, max_speed_hz=%d\n", ts->client->mode, ts->client->max_speed_hz);

	//---parse dts---
	ret = nvt_parse_dt(&client->dev);
	if (ret) {
		NVT_ERR("parse dt error\n");
		goto err_spi_setup;
	}

	//---request and config GPIOs---
	ret = nvt_gpio_config(ts);
	if (ret) {
		NVT_ERR("gpio config error!\n");
		goto err_gpio_config_failed;
	}
//+chklst-98554,fangzhihua.wt,add,20240338,add pinctrl to cs,irq,int
#ifdef CONFIG_SPI_CS_ONTROL
	ret = nvt_cs_init_dts(ts);
	if (ret) {
		NVT_ERR("gpio cs config error!\n");
	}
	nvt_set_cs(1);
#endif
//-chklst-98554,fangzhihua.wt,add,20240338,add pinctrl to cs,irq,int
	mutex_init(&ts->lock);
	mutex_init(&ts->xbuf_lock);

	//---eng reset before TP_RESX high
	nvt_eng_reset();

#if NVT_TOUCH_SUPPORT_HW_RST
	gpio_set_value(ts->reset_gpio, 1);
#endif

	// need 10ms delay after POR(power on reset)
	msleep(10);

	//---check chip version trim---
	ret = nvt_ts_check_chip_ver_trim_loop();
	if (ret) {
		NVT_ERR("chip is not identified\n");
		ret = -EINVAL;
		goto err_chipvertrim_failed;
	}

	ts->abs_x_max = TOUCH_DEFAULT_MAX_WIDTH;
	ts->abs_y_max = TOUCH_DEFAULT_MAX_HEIGHT;

	//---allocate input device---
	ts->input_dev = input_allocate_device();
	if (ts->input_dev == NULL) {
		NVT_ERR("allocate input device failed\n");
		ret = -ENOMEM;
		goto err_input_dev_alloc_failed;
	}

	ts->max_touch_num = TOUCH_MAX_FINGER_NUM;

#if TOUCH_KEY_NUM > 0
	ts->max_button_num = TOUCH_KEY_NUM;
#endif

	ts->int_trigger_type = INT_TRIGGER_TYPE;


	//---set input device info.---
	ts->input_dev->evbit[0] = BIT_MASK(EV_SYN) | BIT_MASK(EV_KEY) | BIT_MASK(EV_ABS);
	ts->input_dev->keybit[BIT_WORD(BTN_TOUCH)] = BIT_MASK(BTN_TOUCH);
	ts->input_dev->propbit[0] = BIT(INPUT_PROP_DIRECT);

#if MT_PROTOCOL_B
	input_mt_init_slots(ts->input_dev, ts->max_touch_num, 0);
#endif

	input_set_abs_params(ts->input_dev, ABS_MT_PRESSURE, 0, TOUCH_FORCE_NUM, 0, 0);    //pressure = TOUCH_FORCE_NUM

#if TOUCH_MAX_FINGER_NUM > 1
	input_set_abs_params(ts->input_dev, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);    //area = 255

#if NVT_SUPER_RESOLUTION_N
	input_set_abs_params(ts->input_dev, ABS_MT_POSITION_X, 0, TOUCH_MAX_WIDTH, 0, 0);
	input_set_abs_params(ts->input_dev, ABS_MT_POSITION_Y, 0, TOUCH_MAX_HEIGHT, 0, 0);
#else /* #if NVT_SUPER_RESOLUTION_N */
	input_set_abs_params(ts->input_dev, ABS_MT_POSITION_X, 0, ts->abs_x_max, 0, 0);
	input_set_abs_params(ts->input_dev, ABS_MT_POSITION_Y, 0, ts->abs_y_max, 0, 0);
#endif /* #if NVT_SUPER_RESOLUTION_N */
#if MT_PROTOCOL_B
	// no need to set ABS_MT_TRACKING_ID, input_mt_init_slots() already set it
#else
	input_set_abs_params(ts->input_dev, ABS_MT_TRACKING_ID, 0, ts->max_touch_num, 0, 0);
#endif //MT_PROTOCOL_B
#endif //TOUCH_MAX_FINGER_NUM > 1
#if TOUCH_KEY_NUM > 0
	for (retry = 0; retry < ts->max_button_num; retry++) {
		input_set_capability(ts->input_dev, EV_KEY, touch_key_array[retry]);
	}
#endif
//+penlink,fangzhihua.wt ,20240426,add patch
#if NVT_DPR_SWITCH
	input_set_capability(ts->input_dev, EV_KEY, KEY_SKIN_STYLUS);
#endif
//-penlink,fangzhihua.wt ,20240426,add patch
#if WAKEUP_GESTURE
	for (retry = 0; retry < (sizeof(gesture_key_array) / sizeof(gesture_key_array[0])); retry++) {
		input_set_capability(ts->input_dev, EV_KEY, gesture_key_array[retry]);
	}
#endif

	sprintf(ts->phys, "input/ts");
	ts->input_dev->name = NVT_TS_NAME;
	ts->input_dev->phys = ts->phys;
	ts->input_dev->id.bustype = BUS_SPI;

	//---register input device---
	ret = input_register_device(ts->input_dev);
	if (ret) {
		NVT_ERR("register input device (%s) failed. ret=%d\n", ts->input_dev->name, ret);
		goto err_input_register_device_failed;
	}

	if (ts->pen_support) {
		//---allocate pen input device---
		ts->pen_input_dev = input_allocate_device();
		if (ts->pen_input_dev == NULL) {
			NVT_ERR("allocate pen input device failed\n");
			ret = -ENOMEM;
			goto err_pen_input_dev_alloc_failed;
		}

		//---set pen input device info.---
		ts->pen_input_dev->evbit[0] = BIT_MASK(EV_SYN) | BIT_MASK(EV_KEY) | BIT_MASK(EV_ABS);
		ts->pen_input_dev->keybit[BIT_WORD(BTN_TOUCH)] = BIT_MASK(BTN_TOUCH);
		ts->pen_input_dev->keybit[BIT_WORD(BTN_TOOL_PEN)] |= BIT_MASK(BTN_TOOL_PEN);
		//ts->pen_input_dev->keybit[BIT_WORD(BTN_TOOL_RUBBER)] |= BIT_MASK(BTN_TOOL_RUBBER);
		ts->pen_input_dev->keybit[BIT_WORD(BTN_STYLUS)] |= BIT_MASK(BTN_STYLUS);
		ts->pen_input_dev->keybit[BIT_WORD(BTN_STYLUS2)] |= BIT_MASK(BTN_STYLUS2);
		ts->pen_input_dev->propbit[0] = BIT(INPUT_PROP_DIRECT);

#if NVT_SUPER_RESOLUTION_N
		input_set_abs_params(ts->pen_input_dev, ABS_X, 0, PEN_MAX_WIDTH, 0, 0);
		input_set_abs_params(ts->pen_input_dev, ABS_Y, 0, PEN_MAX_HEIGHT, 0, 0);
#else /* #if NVT_SUPER_RESOLUTION_N */
		if (ts->stylus_resol_double) {
			input_set_abs_params(ts->pen_input_dev, ABS_X, 0, ts->abs_x_max * 2, 0, 0);
			input_set_abs_params(ts->pen_input_dev, ABS_Y, 0, ts->abs_y_max * 2, 0, 0);
		} else {
			input_set_abs_params(ts->pen_input_dev, ABS_X, 0, ts->abs_x_max, 0, 0);
			input_set_abs_params(ts->pen_input_dev, ABS_Y, 0, ts->abs_y_max, 0, 0);
		}
#endif /* #if NVT_SUPER_RESOLUTION_N */
		input_set_abs_params(ts->pen_input_dev, ABS_PRESSURE, 0, PEN_PRESSURE_MAX, 0, 0);
		input_set_abs_params(ts->pen_input_dev, ABS_DISTANCE, 0, PEN_DISTANCE_MAX, 0, 0);
		input_set_abs_params(ts->pen_input_dev, ABS_TILT_X, PEN_TILT_MIN, PEN_TILT_MAX, 0, 0);
		input_set_abs_params(ts->pen_input_dev, ABS_TILT_Y, PEN_TILT_MIN, PEN_TILT_MAX, 0, 0);

		sprintf(ts->pen_phys, "input/pen");
		ts->pen_input_dev->name = NVT_PEN_NAME;
		ts->pen_input_dev->phys = ts->pen_phys;
		ts->pen_input_dev->id.bustype = BUS_SPI;

		//---register pen input device---
		ret = input_register_device(ts->pen_input_dev);
		if (ret) {
			NVT_ERR("register pen input device (%s) failed. ret=%d\n", ts->pen_input_dev->name, ret);
			goto err_pen_input_register_device_failed;
		}
	} /* if (ts->pen_support) */

	//---set int-pin & request irq---
	client->irq = gpio_to_irq(ts->irq_gpio);
	if (client->irq) {
		NVT_LOG("int_trigger_type=%d\n", ts->int_trigger_type);
		ts->irq_enabled = true;
		ret = request_threaded_irq(client->irq, NULL, nvt_ts_work_func,
				ts->int_trigger_type | IRQF_ONESHOT, NVT_SPI_NAME, ts);
		if (ret != 0) {
			NVT_ERR("request irq failed. ret=%d\n", ret);
			goto err_int_request_failed;
		} else {
			nvt_irq_enable(false);
			NVT_LOG("request irq %d succeed\n", client->irq);
		}
	}

#if WAKEUP_GESTURE
	device_init_wakeup(&ts->client->dev, 1);
#endif

//+peridot-2133,fangzhihua.wt ,change,20240419, fix for TP chanrging state
	nvt_charger_init();
//-peridot-2133,fangzhihua.wt ,change,20240419, fix for TP chanrging state

#if BOOT_UPDATE_FIRMWARE
	nvt_fwu_wq = alloc_workqueue("nvt_fwu_wq", WQ_HIGHPRI | WQ_UNBOUND | WQ_MEM_RECLAIM, 1);
	if (!nvt_fwu_wq) {
		NVT_ERR("nvt_fwu_wq create workqueue failed\n");
		ret = -ENOMEM;
		goto err_create_nvt_fwu_wq_failed;
	}
	INIT_DELAYED_WORK(&ts->nvt_fwu_work, Boot_Update_Firmware);
	/* Start after probe finishes, when proc/settings/workqueues are ready. */
#endif

	NVT_LOG("NVT_TOUCH_ESD_PROTECT is %d\n", NVT_TOUCH_ESD_PROTECT);
#if NVT_TOUCH_ESD_PROTECT
	INIT_DELAYED_WORK(&nvt_esd_check_work, nvt_esd_check_func);
	nvt_esd_check_wq = alloc_workqueue("nvt_esd_check_wq", WQ_MEM_RECLAIM, 1);
	if (!nvt_esd_check_wq) {
		NVT_ERR("nvt_esd_check_wq create workqueue failed\n");
		ret = -ENOMEM;
		goto err_create_nvt_esd_check_wq_failed;
	}
	queue_delayed_work(nvt_esd_check_wq, &nvt_esd_check_work,
			msecs_to_jiffies(NVT_TOUCH_ESD_CHECK_PERIOD));
#endif /* #if NVT_TOUCH_ESD_PROTECT */

	//---set device node---
#if NVT_TOUCH_PROC
	ret = nvt_flash_proc_init();
	if (ret != 0) {
		NVT_ERR("nvt flash proc init failed. ret=%d\n", ret);
		goto err_flash_proc_init_failed;
	}
#endif

#if NVT_TOUCH_EXT_PROC
	ret = nvt_extra_proc_init();
	if (ret != 0) {
		NVT_ERR("nvt extra proc init failed. ret=%d\n", ret);
		goto err_extra_proc_init_failed;
	}
#endif

#if NVT_TOUCH_MP
	ret = nvt_mp_proc_init();
	if (ret != 0) {
		NVT_ERR("nvt mp proc init failed. ret=%d\n", ret);
		goto err_mp_proc_init_failed;
	}
#endif

#if IS_ENABLED(NVT_DRM_PANEL_NOTIFY)
	ts->drm_panel_notif.notifier_call = nvt_drm_panel_notifier_callback;
	if (active_panel) {
		ret = drm_panel_notifier_register(active_panel, &ts->drm_panel_notif);
		if (ret < 0) {
			NVT_ERR("register drm_panel_notifier failed. ret=%d\n", ret);
			goto err_register_suspend_resume_failed;
		}
	}
#elif IS_ENABLED(NVT_MSM_DRM_NOTIFY)
	ts->drm_notif.notifier_call = nvt_drm_notifier_callback;
	ret = msm_drm_register_client(&ts->drm_notif);
	if(ret) {
		NVT_ERR("register drm_notifier failed. ret=%d\n", ret);
		goto err_register_suspend_resume_failed;
	}
#elif IS_ENABLED(NVT_FB_NOTIFY)
	ts->fb_notif.notifier_call = nvt_fb_notifier_callback;
	ret = fb_register_client(&ts->fb_notif);
	if(ret) {
		NVT_ERR("register fb_notifier failed. ret=%d\n", ret);
		goto err_register_suspend_resume_failed;
	}
#elif IS_ENABLED(NVT_EARLYSUSPEND_NOTIFY)
	ts->early_suspend.level = EARLY_SUSPEND_LEVEL_BLANK_SCREEN + 1;
	ts->early_suspend.suspend = nvt_ts_early_suspend;
	ts->early_suspend.resume = nvt_ts_late_resume;
	ret = register_early_suspend(&ts->early_suspend);
	if(ret) {
		NVT_ERR("register early suspend failed. ret=%d\n", ret);
		goto err_register_suspend_resume_failed;
	}
#elif IS_ENABLED(NVT_QCOM_PANEL_EVENT_NOTIFY)
	if (active_panel) {
		cookie = panel_event_notifier_register(PANEL_EVENT_NOTIFICATION_PRIMARY,
				PANEL_EVENT_NOTIFIER_CLIENT_PRIMARY_TOUCH, active_panel,
				&nvt_panel_notifier_callback, ts);
	}

	if (!cookie) {
		NVT_ERR("register qcom panel_event_notifier failed\n");
		goto err_register_suspend_resume_failed;
	}

	notifier_cookie = cookie;
#elif IS_ENABLED(NVT_MTK_DRM_NOTIFY)   //use here
    ts->disp_notifier.notifier_call = nvt_mtk_drm_notifier_callback;
	ret = mtk_disp_notifier_register(NVT_SPI_NAME, &ts->disp_notifier);
    if (ret) {
        NVT_ERR("register mtk_disp_notifier failed\n");
        goto err_register_suspend_resume_failed;
    }
#endif

	bTouchIsAwake = 1;

#if NVT_CUST_PROC_CMD
	ts->edge_reject_state = 0;
	ts->game_mode_state = 0;
	ts->pen_state = 0;
	ts->fw_pen_state = 0;
	INIT_DELAYED_WORK(&ts_restore_cmd_work, nvt_restore_cmd_func);
	nvt_restore_ready = true;
	ts->probe_state = 1;
#endif
//+enlink,fangzhihua.wt ,20240426,add patch
#if IS_ENABLED(NVT_PLATFORM_DRIVER)
	/* ts platform deivce */
	ret = nvt_ts_platform_device_init();
	if (ret) {
		NVT_ERR("nvt_ts_platform_device_init failed\n");
		goto err_platform_device_init_failed;
	}

	ret = nvt_ts_platform_driver_init();
	if (ret) {
		NVT_ERR("nvt_ts_platform_driver_init failed\n");
		goto err_platform_driver_init_failed;
	}
//-penlink,fangzhihua.wt ,20240426,add patch
#endif
	NVT_LOG("end\n");

	mutex_lock(&ts->lock);
	nvt_health_start();
	mutex_unlock(&ts->lock);

#if BOOT_UPDATE_FIRMWARE
	/* Stock waits for the first panel RESX/DSI sequence before loading FW. */
	nvt_boot_fw_deadline = jiffies + msecs_to_jiffies(14000);
	nvt_fw_retries = 0;
	nvt_queue_fw_update(0);
#else
	nvt_irq_enable(true);
#endif
	return 0;
//+penlink,fangzhihua.wt ,20240426,add patch
#if IS_ENABLED(NVT_PLATFORM_DRIVER)
err_platform_driver_init_failed:
	platform_device_unregister(nvt_ts_pdev);
err_platform_device_init_failed:
	kfree(nvt_ts_pdev);
	nvt_ts_pdev = NULL;
#endif
//-penlink,fangzhihua.wt ,20240426,add patch
#if IS_ENABLED(NVT_DRM_PANEL_NOTIFY)
	if (active_panel) {
		if (drm_panel_notifier_unregister(active_panel, &ts->drm_panel_notif))
			NVT_ERR("Error occurred while unregistering drm_panel_notifier.\n");
	}
#elif IS_ENABLED(NVT_MSM_DRM_NOTIFY)
	if (msm_drm_unregister_client(&ts->drm_notif))
		NVT_ERR("Error occurred while unregistering drm_notifier.\n");
#elif IS_ENABLED(NVT_FB_NOTIFY)
	if (fb_unregister_client(&ts->fb_notif))
		NVT_ERR("Error occurred while unregistering fb_notifier.\n");
#elif IS_ENABLED(NVT_EARLYSUSPEND_NOTIFY)
	unregister_early_suspend(&ts->early_suspend);
#elif IS_ENABLED(NVT_QCOM_PANEL_EVENT_NOTIFY)
	if (active_panel && notifier_cookie)
		panel_event_notifier_unregister(notifier_cookie);
#elif IS_ENABLED(NVT_MTK_DRM_NOTIFY)
    mtk_disp_notifier_unregister(&ts->disp_notifier);
#endif

#if IS_ENABLED(NVT_DRM_PANEL_NOTIFY) || IS_ENABLED(NVT_MSM_DRM_NOTIFY) || IS_ENABLED(NVT_FB_NOTIFY) || IS_ENABLED(NVT_EARLYSUSPEND_NOTIFY) || IS_ENABLED(NVT_QCOM_PANEL_EVENT_NOTIFY) || IS_ENABLED(NVT_MTK_DRM_NOTIFY)
err_register_suspend_resume_failed:
#endif

#if NVT_TOUCH_MP
	nvt_mp_proc_deinit();
err_mp_proc_init_failed:
#endif
#if NVT_TOUCH_EXT_PROC
	nvt_extra_proc_deinit();
err_extra_proc_init_failed:
#endif
#if NVT_TOUCH_PROC
	nvt_flash_proc_deinit();
err_flash_proc_init_failed:
#endif
#if NVT_TOUCH_ESD_PROTECT
	if (nvt_esd_check_wq) {
		cancel_delayed_work_sync(&nvt_esd_check_work);
		destroy_workqueue(nvt_esd_check_wq);
		nvt_esd_check_wq = NULL;
	}
err_create_nvt_esd_check_wq_failed:
#endif
#if BOOT_UPDATE_FIRMWARE
	if (nvt_fwu_wq) {
		cancel_delayed_work_sync(&ts->nvt_fwu_work);
		destroy_workqueue(nvt_fwu_wq);
		nvt_fwu_wq = NULL;
	}
err_create_nvt_fwu_wq_failed:
#endif
#if WAKEUP_GESTURE
	device_init_wakeup(&ts->client->dev, 0);
#endif
	free_irq(client->irq, ts);
err_int_request_failed:
	if (ts->pen_support) {
		input_unregister_device(ts->pen_input_dev);
		ts->pen_input_dev = NULL;
	}
//+peridot-2133,fangzhihua.wt ,change,20240419, fix for TP chanrging state
  	if(ts->nvt_charger_notify_wq)
  	{
  		cancel_delayed_work_sync(&ts->charger_notify_work);
 		destroy_workqueue(ts->nvt_charger_notify_wq);
  		ts->nvt_charger_notify_wq = NULL;
  	}
//-peridot-2133,fangzhihua.wt ,change,20240419, fix for TP chanrging state

err_pen_input_register_device_failed:
	if (ts->pen_support) {
		if (ts->pen_input_dev) {
			input_free_device(ts->pen_input_dev);
			ts->pen_input_dev = NULL;
		}
	}
err_pen_input_dev_alloc_failed:
	input_unregister_device(ts->input_dev);
	ts->input_dev = NULL;
err_input_register_device_failed:
	if (ts->input_dev) {
		input_free_device(ts->input_dev);
		ts->input_dev = NULL;
	}
err_input_dev_alloc_failed:
err_chipvertrim_failed:
	mutex_destroy(&ts->xbuf_lock);
	mutex_destroy(&ts->lock);
	nvt_gpio_deconfig(ts);
err_gpio_config_failed:
err_spi_setup:
err_ckeck_full_duplex:
	spi_set_drvdata(client, NULL);
	if (ts->rbuf) {
		kfree(ts->rbuf);
		ts->rbuf = NULL;
	}
err_malloc_rbuf:
	if (ts->xbuf) {
		kfree(ts->xbuf);
		ts->xbuf = NULL;
	}
err_malloc_xbuf:
	if (ts) {
		kfree(ts);
		ts = NULL;
	}
	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen driver release function.

return:
	Executive outcomes. 0---succeed.
*******************************************************/
//static int32_t nvt_ts_remove(struct spi_device *client)
static void nvt_ts_remove(struct spi_device *client)
{
	NVT_LOG("Removing driver...\n");
	mutex_lock(&ts->lock);
	WRITE_ONCE(bTouchIsAwake, 0);
	WRITE_ONCE(ts->fw_update_stat, 0);
#if NVT_CUST_PROC_CMD
	WRITE_ONCE(nvt_restore_ready, false);
#endif
	nvt_irq_enable(false);
#if WAKEUP_GESTURE
	nvt_irq_wake_disable();
#endif
	mutex_unlock(&ts->lock);
	synchronize_irq(client->irq);
	WRITE_ONCE(nvt_health_armed, false);
	cancel_delayed_work_sync(&nvt_health_work);
//+penlink,fangzhihua.wt ,20240426,add patch
#if IS_ENABLED(NVT_PLATFORM_DRIVER)
	platform_device_unregister(nvt_ts_pdev);
#endif
//-penlink,fangzhihua.wt ,20240426,add patch
#if IS_ENABLED(NVT_DRM_PANEL_NOTIFY)
	if (active_panel) {
		if (drm_panel_notifier_unregister(active_panel, &ts->drm_panel_notif))
			NVT_ERR("Error occurred while unregistering drm_panel_notifier.\n");
	}
#elif IS_ENABLED(NVT_MSM_DRM_NOTIFY)
	if (msm_drm_unregister_client(&ts->drm_notif))
		NVT_ERR("Error occurred while unregistering drm_notifier.\n");
#elif IS_ENABLED(NVT_FB_NOTIFY)
	if (fb_unregister_client(&ts->fb_notif))
		NVT_ERR("Error occurred while unregistering fb_notifier.\n");
#elif IS_ENABLED(NVT_EARLYSUSPEND_NOTIFY)
	unregister_early_suspend(&ts->early_suspend);
#elif IS_ENABLED(NVT_QCOM_PANEL_EVENT_NOTIFY)
	if (active_panel && notifier_cookie)
		panel_event_notifier_unregister(notifier_cookie);
#elif IS_ENABLED(NVT_MTK_DRM_NOTIFY)
    mtk_disp_notifier_unregister(&ts->disp_notifier);
#endif

#if NVT_TOUCH_MP
	nvt_mp_proc_deinit();
#endif
#if NVT_TOUCH_EXT_PROC
	nvt_extra_proc_deinit();
#endif
#if NVT_TOUCH_PROC
	nvt_flash_proc_deinit();
#endif

#if NVT_TOUCH_ESD_PROTECT
	if (nvt_esd_check_wq) {
		cancel_delayed_work_sync(&nvt_esd_check_work);
		nvt_esd_check_enable(false);
		destroy_workqueue(nvt_esd_check_wq);
		nvt_esd_check_wq = NULL;
	}
#endif

#if BOOT_UPDATE_FIRMWARE
	if (nvt_fwu_wq) {
		cancel_delayed_work_sync(&ts->nvt_fwu_work);
#if NVT_CUST_PROC_CMD
		cancel_delayed_work_sync(&ts_restore_cmd_work);
#endif
		destroy_workqueue(nvt_fwu_wq);
		nvt_fwu_wq = NULL;
	}
	nvt_fw_cache_free();
#endif
//+peridot-2133,fangzhihua.wt ,change,20240419, fix for TP chanrging state
	if (ts->charger_notif_registered) {
		power_supply_unreg_notifier(&ts->charger_notif);
		ts->charger_notif_registered = false;
	}
  	if(ts->nvt_charger_notify_wq)
  	{
  		cancel_delayed_work_sync(&ts->charger_notify_work);
 		destroy_workqueue(ts->nvt_charger_notify_wq);
  		ts->nvt_charger_notify_wq = NULL;
  	}
//-peridot-2133,fangzhihua.wt ,change,20240419, fix for TP chanrging state

#if WAKEUP_GESTURE
	device_init_wakeup(&ts->client->dev, 0);
#endif

	nvt_irq_enable(false);
	free_irq(client->irq, ts);

	mutex_destroy(&ts->xbuf_lock);
	mutex_destroy(&ts->lock);

	nvt_gpio_deconfig(ts);

	if (ts->pen_support) {
		if (ts->pen_input_dev) {
			input_unregister_device(ts->pen_input_dev);
			ts->pen_input_dev = NULL;
		}
	}

	if (ts->input_dev) {
		input_unregister_device(ts->input_dev);
		ts->input_dev = NULL;
	}

	spi_set_drvdata(client, NULL);

	if (ts->xbuf) {
		kfree(ts->xbuf);
		ts->xbuf = NULL;
	}

	if (ts) {
		kfree(ts);
		ts = NULL;
	}

	//return 0;
}

static void nvt_ts_shutdown(struct spi_device *client)
{
	NVT_LOG("Shutdown driver...\n");
	mutex_lock(&ts->lock);
	WRITE_ONCE(bTouchIsAwake, 0);
	WRITE_ONCE(ts->fw_update_stat, 0);
#if NVT_CUST_PROC_CMD
	WRITE_ONCE(nvt_restore_ready, false);
#endif
	nvt_irq_enable(false);
#if WAKEUP_GESTURE
	nvt_irq_wake_disable();
#endif
	mutex_unlock(&ts->lock);
	synchronize_irq(client->irq);
	WRITE_ONCE(nvt_health_armed, false);
	cancel_delayed_work_sync(&nvt_health_work);

	nvt_irq_enable(false);
//+penlink,fangzhihua.wt ,20240426,add patch
#if IS_ENABLED(NVT_PLATFORM_DRIVER)
	platform_device_unregister(nvt_ts_pdev);
#endif
//-penlink,fangzhihua.wt ,20240426,add patch
#if IS_ENABLED(NVT_DRM_PANEL_NOTIFY)
	if (active_panel) {
		if (drm_panel_notifier_unregister(active_panel, &ts->drm_panel_notif))
			NVT_ERR("Error occurred while unregistering drm_panel_notifier.\n");
	}
#elif IS_ENABLED(NVT_MSM_DRM_NOTIFY)
	if (msm_drm_unregister_client(&ts->drm_notif))
		NVT_ERR("Error occurred while unregistering drm_notifier.\n");
#elif IS_ENABLED(NVT_FB_NOTIFY)
	if (fb_unregister_client(&ts->fb_notif))
		NVT_ERR("Error occurred while unregistering fb_notifier.\n");
#elif IS_ENABLED(NVT_EARLYSUSPEND_NOTIFY)
	unregister_early_suspend(&ts->early_suspend);
#elif IS_ENABLED(NVT_QCOM_PANEL_EVENT_NOTIFY)
	if (active_panel && notifier_cookie)
		panel_event_notifier_unregister(notifier_cookie);
#elif IS_ENABLED(NVT_MTK_DRM_NOTIFY)
    mtk_disp_notifier_unregister(&ts->disp_notifier);
#endif

#if NVT_TOUCH_MP
	nvt_mp_proc_deinit();
#endif
#if NVT_TOUCH_EXT_PROC
	nvt_extra_proc_deinit();
#endif
#if NVT_TOUCH_PROC
	nvt_flash_proc_deinit();
#endif

#if NVT_TOUCH_ESD_PROTECT
	if (nvt_esd_check_wq) {
		cancel_delayed_work_sync(&nvt_esd_check_work);
		nvt_esd_check_enable(false);
		destroy_workqueue(nvt_esd_check_wq);
		nvt_esd_check_wq = NULL;
	}
#endif /* #if NVT_TOUCH_ESD_PROTECT */

#if BOOT_UPDATE_FIRMWARE
	if (nvt_fwu_wq) {
		cancel_delayed_work_sync(&ts->nvt_fwu_work);
#if NVT_CUST_PROC_CMD
		cancel_delayed_work_sync(&ts_restore_cmd_work);
#endif
		destroy_workqueue(nvt_fwu_wq);
		nvt_fwu_wq = NULL;
	}
	nvt_fw_cache_free();
#endif
//+peridot-2133,fangzhihua.wt ,change,20240419, fix for TP chanrging state
	if (ts->charger_notif_registered) {
		power_supply_unreg_notifier(&ts->charger_notif);
		ts->charger_notif_registered = false;
	}
  	if(ts->nvt_charger_notify_wq)
  	{
  		cancel_delayed_work_sync(&ts->charger_notify_work);
 		destroy_workqueue(ts->nvt_charger_notify_wq);
  		ts->nvt_charger_notify_wq = NULL;
  	}
//-peridot-2133,fangzhihua.wt ,change,20240419, fix for TP chanrging state


#if WAKEUP_GESTURE
	device_init_wakeup(&ts->client->dev, 0);
#endif
}

/*******************************************************
Description:
	Novatek touchscreen driver suspend function.

return:
	Executive outcomes. 0---succeed.
*******************************************************/
static int32_t __maybe_unused nvt_ts_suspend(struct device *dev)
{
	uint8_t buf[4] = {0};
	int __maybe_unused ret;

	NVT_LOG("start\n");

	mutex_lock(&ts->lock);
	if (!bTouchIsAwake) {
		mutex_unlock(&ts->lock);
		NVT_LOG("Touch is already suspend\n");
		return 0;
	}
	/* Close command/recovery admission before draining workers without lock. */
	WRITE_ONCE(bTouchIsAwake, 0);
	WRITE_ONCE(ts->fw_update_stat, 0);
	nvt_irq_enable(false);
	nvt_invalidate_page_cache();
	nvt_reset_health_evidence();
	mutex_unlock(&ts->lock);
	synchronize_irq(ts->client->irq);
#if NVT_TOUCH_EXT_PROC && NVT_CUST_PROC_CMD
	nvt_rek_cancel();
#endif

	/* Stop health work before panel powerdown. */
	WRITE_ONCE(nvt_health_armed, false);
	cancel_delayed_work_sync(&nvt_health_work);
#if BOOT_UPDATE_FIRMWARE
	cancel_delayed_work_sync(&ts->nvt_fwu_work);
#endif
#if NVT_CUST_PROC_CMD
	cancel_delayed_work_sync(&ts_restore_cmd_work);
#endif
	
	NVT_LOG("%s,fzh, hallup_to_enable=%d   bDoubleWakeupflag=%d \n", __func__, hallup_to_enable,bDoubleWakeupflag);//hallup_to_enable=0:open keyboard
	hall_last_cover_state = hallup_to_enable;//peridot-12531,fangzhihua.wt,20240822,fix large current after pogokeyboard close when TP gesture wakeup function is on.

#if NVT_TOUCH_ESD_PROTECT
	NVT_LOG("cancel delayed work sync\n");
	cancel_delayed_work_sync(&nvt_esd_check_work);
	nvt_esd_check_enable(false);
#endif /* #if NVT_TOUCH_ESD_PROTECT */

//+peridot-2133,fangzhihua.wt ,change,20240419, fix for TP chanrging state
	cancel_delayed_work_sync(&ts->charger_notify_work);
//-peridot-2133,fangzhihua.wt ,change,20240419, fix for TP chanrging state

	mutex_lock(&ts->lock);

	ret = nvt_set_page(ts->mmap->EVENT_BUF_ADDR | EVENT_MAP_HOST_CMD);
	if (ret < 0)
		goto suspend_done;
#if WAKEUP_GESTURE
	//---write command to enter "wakeup gesture mode"---
//+peridot-12531,fangzhihua.wt,20240822,fix large current after pogokeyboard close when TP gesture wakeup function is on.
	if (bDoubleWakeupflag && !hallup_to_enable){
        	set_boe_tp_wakeup_flag(hallup_to_enable);
        	set_tm_tp_wakeup_flag(hallup_to_enable);
        	set_tm_paper_tp_wakeup_flag(hallup_to_enable);
	}
	if (bDoubleWakeupflag && (hallup_to_enable)){
//-peridot-12531,fangzhihua.wt,20240822,fix large current after pogokeyboard close when TP gesture wakeup function is on.
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = 0x13;
		ret = CTP_SPI_WRITE(ts->client, buf, 2);
		if (ret < 0)
			goto suspend_done;
		if (!nvt_irq_wake_enabled) {
			ret = enable_irq_wake(ts->client->irq);
			if (!ret)
				nvt_irq_wake_enabled = true;
		}
		nvt_irq_enable(true);
		NVT_LOG("Enabled touch wakeup gesture\n");
	}else{
		//---write command to enter "deep sleep mode"---
		buf[0] = EVENT_MAP_HOST_CMD;
		buf[1] = 0x11;
		ret = CTP_SPI_WRITE(ts->client, buf, 2);
	}
#else // WAKEUP_GESTURE
	//---write command to enter "deep sleep mode"---
	buf[0] = EVENT_MAP_HOST_CMD;
	buf[1] = 0x11;
	ret = CTP_SPI_WRITE(ts->client, buf, 2);
#endif // WAKEUP_GESTURE

suspend_done:
	if (ret)
		NVT_ERR("suspend command/wake setup failed: %d\n", ret);
	msleep(50);
	nvt_release_contacts();
	mutex_unlock(&ts->lock);

//+chklst-98554,fangzhihua.wt,add,20240338,add pinctrl to cs,irq,int
#ifdef CONFIG_SPI_CS_ONTROL
#if WAKEUP_GESTURE
//+peridot-12531,fangzhihua.wt,20240822,fix large current after pogokeyboard close when TP gesture wakeup function is on.
	if ((!bDoubleWakeupflag)||!hallup_to_enable){
		NVT_LOG("%s,fzh2, hallup_to_enable=%d   bDoubleWakeupflag=%d \n", __func__, hallup_to_enable,bDoubleWakeupflag);
//-peridot-12531,fangzhihua.wt,20240822,fix large current after pogokeyboard close when TP gesture wakeup function is on.
		nvt_set_cs(0);
		if (nt36532_ts_gpio_suspend()< 0)
			NVT_LOG("Failed to select int suspend state");
	}
#else
	nvt_set_cs(0);
	if (nt36532_ts_gpio_suspend()< 0)
		NVT_LOG("Failed to select rst/eint suspend state");
#endif
#endif
//-chklst-98554,fangzhihua.wt,add,20240338,add pinctrl to cs,irq,int
	NVT_LOG("end\n");

	return ret;
}

/*******************************************************
Description:
	Novatek touchscreen driver resume function.

return:
	Executive outcomes. 0---succeed.
*******************************************************/
static int32_t __maybe_unused nvt_ts_resume(struct device *dev)
{
	int __maybe_unused ret;

	mutex_lock(&ts->lock);
	if (bTouchIsAwake) {
		mutex_unlock(&ts->lock);
		NVT_LOG("Touch is already resume\n");
		return 0;
	}
	nvt_irq_enable(false);
#if WAKEUP_GESTURE
	nvt_irq_wake_disable();
#endif
	nvt_invalidate_page_cache();
	mutex_unlock(&ts->lock);
	synchronize_irq(ts->client->irq);

	NVT_LOG("%s,fzh...., hall_last_cover_state=%d   bDoubleWakeupflag=%d \n", __func__, hall_last_cover_state,bDoubleWakeupflag);

//+chklst-98554,fangzhihua.wt,add,20240338,add pinctrl to cs,irq,int
#ifdef CONFIG_SPI_CS_ONTROL
#if WAKEUP_GESTURE
//peridot-12531,fangzhihua.wt,20240822,fix large current after pogokeyboard close when TP gesture wakeup function is on.
	if (bDoubleWakeupflag){
        	set_boe_tp_wakeup_flag(1);
        	set_tm_tp_wakeup_flag(1);
        	set_tm_paper_tp_wakeup_flag(1);
	}
/* +PERIDOT-12531,fangzhihua.wt,20240918,add to fix current is biger than that needed 1-2mA after screenoff then close keyboard */
	/*if (!bDoubleWakeupflag||!hall_last_cover_state ){
		nvt_set_cs(1);
		if (nt36532_ts_gpio_active()< 0)
			NVT_LOG("Failed to select int suspend state");
	}
#else
	nvt_set_cs(1);
	if (nt36532_ts_gpio_active()< 0)
		NVT_LOG("Failed to select int suspend state");
	*/
#endif
	nvt_set_cs(1);
	nt36532_ts_gpio_active();
/* -PERIDOT-12531,fangzhihua.wt,20240918,add to fix current is biger than that needed 1-2mA after screenoff then close keyboard */
#endif
//-chklst-98554,fangzhihua.wt,add,20240338,add pinctrl to cs,irq,int
	mutex_lock(&ts->lock);

	NVT_LOG("start\n");
	// please make sure display reset(RESX) sequence and mipi dsi cmds sent before this
#if NVT_TOUCH_SUPPORT_HW_RST
	if (gpio_is_valid(ts->reset_gpio))
		gpio_set_value(ts->reset_gpio, 1);
#endif

#if BOOT_UPDATE_FIRMWARE
	nvt_fw_retries = 0;
#endif
	WRITE_ONCE(ts->fw_update_stat, 0);
	WRITE_ONCE(bTouchIsAwake, 1);
	nvt_release_contacts();

#if NVT_TOUCH_ESD_PROTECT
	nvt_esd_check_enable(false);
	queue_delayed_work(nvt_esd_check_wq, &nvt_esd_check_work,
			msecs_to_jiffies(NVT_TOUCH_ESD_CHECK_PERIOD));
#endif /* #if NVT_TOUCH_ESD_PROTECT */

	/* Arm passive health checks while the panel is on. */
	nvt_health_start();
#if BOOT_UPDATE_FIRMWARE
	/* Deep sleep loses the controller's volatile runtime image. The firmware
	 * worker reloads SRAM from RAM cache and enables IRQ once ready. */
	nvt_queue_fw_update(50);
#else
	ret = nvt_check_fw_reset_state(RESET_STATE_REK_FINISH);
	if (!ret)
		WRITE_ONCE(ts->fw_update_stat, 1);
	nvt_fw_update_complete(ret);
#endif
	mutex_unlock(&ts->lock);
	NVT_LOG("end\n");

	return 0;
}


#if IS_ENABLED(NVT_DRM_PANEL_NOTIFY)
static int nvt_drm_panel_notifier_callback(struct notifier_block *self, unsigned long event, void *data)
{
	struct drm_panel_notifier *evdata = data;
	int *blank;
	struct nvt_ts_data *ts =
		container_of(self, struct nvt_ts_data, drm_panel_notif);

	if (!evdata)
		return 0;

	if (!(event == DRM_PANEL_EARLY_EVENT_BLANK ||
		event == DRM_PANEL_EVENT_BLANK)) {
		//NVT_LOG("event(%lu) not need to process\n", event);
		return 0;
	}

	if (evdata->data && ts) {
		blank = evdata->data;
		if (event == DRM_PANEL_EARLY_EVENT_BLANK) {
			if (*blank == DRM_PANEL_BLANK_POWERDOWN) {
				NVT_LOG("event=%lu, *blank=%d\n", event, *blank);
				nvt_ts_suspend(&ts->client->dev);
			}
		} else if (event == DRM_PANEL_EVENT_BLANK) {
			if (*blank == DRM_PANEL_BLANK_UNBLANK) {
				NVT_LOG("event=%lu, *blank=%d\n", event, *blank);
				nvt_ts_resume(&ts->client->dev);
			}
		}
	}

	return 0;
}
#elif IS_ENABLED(NVT_MSM_DRM_NOTIFY)
static int nvt_drm_notifier_callback(struct notifier_block *self, unsigned long event, void *data)
{
	struct msm_drm_notifier *evdata = data;
	int *blank;
	struct nvt_ts_data *ts =
		container_of(self, struct nvt_ts_data, drm_notif);

	if (!evdata || (evdata->id != 0))
		return 0;

	if (evdata->data && ts) {
		blank = evdata->data;
		if (event == MSM_DRM_EARLY_EVENT_BLANK) {
			if (*blank == MSM_DRM_BLANK_POWERDOWN) {
				NVT_LOG("event=%lu, *blank=%d\n", event, *blank);
				nvt_ts_suspend(&ts->client->dev);
			}
		} else if (event == MSM_DRM_EVENT_BLANK) {
			if (*blank == MSM_DRM_BLANK_UNBLANK) {
				NVT_LOG("event=%lu, *blank=%d\n", event, *blank);
				nvt_ts_resume(&ts->client->dev);
			}
		}
	}

	return 0;
}
#elif IS_ENABLED(NVT_FB_NOTIFY)
static int nvt_fb_notifier_callback(struct notifier_block *self, unsigned long event, void *data)
{
	struct fb_event *evdata = data;
	int *blank;
	struct nvt_ts_data *ts =
		container_of(self, struct nvt_ts_data, fb_notif);

	if (evdata && evdata->data && event == FB_EARLY_EVENT_BLANK) {
		blank = evdata->data;
		if (*blank == FB_BLANK_POWERDOWN) {
			NVT_LOG("event=%lu, *blank=%d\n", event, *blank);
			nvt_ts_suspend(&ts->client->dev);
		}
	} else if (evdata && evdata->data && event == FB_EVENT_BLANK) {
		blank = evdata->data;
		if (*blank == FB_BLANK_UNBLANK) {
			NVT_LOG("event=%lu, *blank=%d\n", event, *blank);
			nvt_ts_resume(&ts->client->dev);
		}
	}

	return 0;
}
#elif IS_ENABLED(NVT_EARLYSUSPEND_NOTIFY)
/*******************************************************
Description:
	Novatek touchscreen driver early suspend function.

return:
	n.a.
*******************************************************/
static void nvt_ts_early_suspend(struct early_suspend *h)
{
	nvt_ts_suspend(ts->client, PMSG_SUSPEND);
}

/*******************************************************
Description:
	Novatek touchscreen driver late resume function.

return:
	n.a.
*******************************************************/
static void nvt_ts_late_resume(struct early_suspend *h)
{
	nvt_ts_resume(ts->client);
}
#elif IS_ENABLED(NVT_QCOM_PANEL_EVENT_NOTIFY)
static void nvt_panel_notifier_callback(enum panel_event_notifier_tag tag,
		struct panel_event_notification *notification, void *client_data)
{
	struct nvt_ts_data *ts = client_data;

	if (!notification) {
		NVT_ERR("Invalid notification\n");
		return;
	}

	NVT_LOG("Notification type:%d, early_trigger:%d",
			notification->notif_type,
			notification->notif_data.early_trigger);

	switch (notification->notif_type) {
		case DRM_PANEL_EVENT_UNBLANK:
			if (notification->notif_data.early_trigger)
				NVT_LOG("resume notification pre commit\n");
			else
				nvt_ts_resume(&ts->client->dev);
			break;

		case DRM_PANEL_EVENT_BLANK:
			if (notification->notif_data.early_trigger)
				nvt_ts_suspend(&ts->client->dev);
			else
				NVT_LOG("suspend notification post commit\n");
			break;

		case DRM_PANEL_EVENT_BLANK_LP:
			NVT_LOG("received lp event\n");
			break;

		case DRM_PANEL_EVENT_FPS_CHANGE:
			NVT_LOG("Received fps change old fps:%d new fps:%d\n",
					notification->notif_data.old_fps,
					notification->notif_data.new_fps);
			break;
		default:
			NVT_LOG("notification serviced :%d\n",
					notification->notif_type);
			break;
	}
}
#elif IS_ENABLED(NVT_MTK_DRM_NOTIFY)
static int nvt_mtk_drm_notifier_callback(struct notifier_block *nb,
		unsigned long event, void *data)
{
    int *blank = (int *)data;

    if (!blank) {
        NVT_ERR("Invalid blank\n");
        return -1;
    }

    mutex_lock(&nvt_lifecycle_lock);
    if (event == MTK_DISP_EARLY_EVENT_BLANK) {
        if (*blank == MTK_DISP_BLANK_POWERDOWN) {
			NVT_LOG("event=%lu, *blank=%d\n", event, *blank);
            nvt_ts_suspend(&ts->client->dev);
        }
	} else if (event == MTK_DISP_EVENT_BLANK) {
		if (*blank == MTK_DISP_BLANK_UNBLANK) {
			NVT_LOG("event=%lu, *blank=%d\n", event, *blank);
			nvt_ts_resume(&ts->client->dev);
		}
	}
    mutex_unlock(&nvt_lifecycle_lock);

    return 0;
}
#endif

#if NVT_PM_WAIT_BUS_RESUME_COMPLETE
static int nvt_ts_pm_suspend(struct device *dev)
{
	mutex_lock(&ts->lock);
	WRITE_ONCE(ts->dev_pm_suspend, true);
	nvt_reset_health_evidence();
	reinit_completion(&ts->dev_pm_resume_completion);
	mutex_unlock(&ts->lock);

	return 0;
}

static int nvt_ts_pm_resume(struct device *dev)
{
	mutex_lock(&ts->lock);
	WRITE_ONCE(ts->dev_pm_suspend, false);
	nvt_reset_health_evidence();
	complete_all(&ts->dev_pm_resume_completion);
#if BOOT_UPDATE_FIRMWARE
	if (bTouchIsAwake && ts->fw_update_stat != 1 && nvt_fw_retries < 3)
		nvt_queue_fw_update(200);
#endif
	mutex_unlock(&ts->lock);

	return 0;
}

static const struct dev_pm_ops nvt_ts_dev_pm_ops = {
	.suspend = nvt_ts_pm_suspend,
	.resume  = nvt_ts_pm_resume,
};
#endif /* NVT_PM_WAIT_BUS_RESUME_COMPLETE */

static const struct spi_device_id nvt_ts_id[] = {
	{ NVT_SPI_NAME, 0 },
	{ }
};

#ifdef CONFIG_OF
static struct of_device_id nvt_match_table[] = {
	{ .compatible = "novatek,NVT-ts-spi",},
	{ },
};
#endif

static struct spi_driver nvt_spi_driver = {
	.probe		= nvt_ts_probe,
	.remove		= nvt_ts_remove,
	.shutdown	= nvt_ts_shutdown,
	.id_table	= nvt_ts_id,
	.driver = {
		.name	= NVT_SPI_NAME,
		.owner	= THIS_MODULE,
#ifdef CONFIG_OF
		.of_match_table = nvt_match_table,
#endif
#if NVT_PM_WAIT_BUS_RESUME_COMPLETE
		.pm = &nvt_ts_dev_pm_ops,
#endif /* NVT_PM_WAIT_BUS_RESUME_COMPLETE */
	},
};

/*******************************************************
Description:
	Driver Install function.

return:
	Executive Outcomes. 0---succeed. not 0---failed.
********************************************************/
static int32_t __init nvt_driver_init(void)
{
	int32_t ret = 0;
//+ fangzhihua.wt,20240429,add Lenove DDA patch
	int alloc_ret;
	dev_t dev;
	int cdev_err;
//- fangzhihua.wt,20240429,add Lenove DDA patch

	NVT_LOG("start\n");
//+P98300AA1-2658,fangzhihua.wt,add,20240228, add tp info
	gpio_184 = gpio_get_value(DISP_ID0_DET);
	gpio_183 = gpio_get_value(DISP_ID1_DET);
	NVT_LOG("gpio_184 = %d,  gpio_183 = %d ", gpio_184,gpio_183);
//-P98300AA1-2658,fangzhihua.wt,add,20240228, add tp info
	//---add spi driver---
	ret = spi_register_driver(&nvt_spi_driver);
	if (ret) {
		NVT_ERR("failed to add spi driver");
		goto err_driver;
	}
//+ fangzhihua.wt,20240429,add Lenove DDA patch
	pen_report_num = 0;
	pen_frame_no = 0;
	pen_buffer_wp = 0;

	/* get not assigned major numbers */
	alloc_ret = alloc_chrdev_region(&dev, MINOR_NUMBER_START, NUMBER_MINOR_NUMBER, PENRAW_DRIVER_NAME);
	if (alloc_ret != 0) {
		printk(KERN_ERR "failed to alloc_chrdev_region()\n");
		return -EINVAL;
	}

	/* get one number from the not-assigend numbers */
	major_number = MAJOR(dev);

	/* initialize cdev and function table */
	cdev_init(&penraw_char_dev, &penraw_fops);
	penraw_char_dev.owner = THIS_MODULE;

	/* register the driver */
	cdev_err = cdev_add(&penraw_char_dev, dev, NUMBER_MINOR_NUMBER);
	if (cdev_err != 0) {
		printk(KERN_ERR "failed to cdev_add()\n");
		unregister_chrdev_region(dev, NUMBER_MINOR_NUMBER);
		return -EINVAL;
	}

	/* register a class */
	penraw_char_dev_class = class_create(THIS_MODULE, PENRAW_DEVICE_NAME);
	if (IS_ERR(penraw_char_dev_class)) {
		printk(KERN_ERR "class_create()\n");
		cdev_del(&penraw_char_dev);
		unregister_chrdev_region(dev, NUMBER_MINOR_NUMBER);
		return -EINVAL;
	}

	/* create "/sys/class/my_device/my_device" */
	device_create(penraw_char_dev_class, NULL, MKDEV(major_number, 0), NULL, PENRAW_DEVICE_NAME);
//- fangzhihua.wt,20240429,add Lenove DDA patch

	NVT_LOG("finished\n");

err_driver:
	return ret;
}

/*******************************************************
Description:
	Driver uninstall function.

return:
	n.a.
********************************************************/
static void __exit nvt_driver_exit(void)
{
//+ fangzhihua.wt,20240429,add Lenove DDA patch
	dev_t dev = MKDEV(major_number, MINOR_NUMBER_START);

	spi_unregister_driver(&nvt_spi_driver);
	/* remove "/dev/lenovo_penraw */
	device_destroy(penraw_char_dev_class, MKDEV(major_number, 0));

	/* remove class */
	class_destroy(penraw_char_dev_class);

	/* remove driver */
	cdev_del(&penraw_char_dev);

	/* release the major number */
	unregister_chrdev_region(dev, NUMBER_MINOR_NUMBER);
//- fangzhihua.wt,20240429,add Lenove DDA patch
}

#if IS_ENABLED(NVT_DRM_PANEL_NOTIFY)
late_initcall(nvt_driver_init);
#else
module_init(nvt_driver_init);
#endif
module_exit(nvt_driver_exit);

MODULE_DESCRIPTION("Novatek Touchscreen Driver");
MODULE_LICENSE("GPL");
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 4, 0)
MODULE_IMPORT_NS(VFS_internal_I_am_really_a_filesystem_and_am_NOT_a_driver);
#endif
