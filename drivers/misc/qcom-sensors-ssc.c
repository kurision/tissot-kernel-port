// SPDX-License-Identifier: GPL-2.0-only
/*
 * /dev/sensors for the Qualcomm sensor daemon (sensors.qti) on MSM8953.
 *
 * Adapted from the timer part of drivers/sensors/sensors_ssc.c in the
 * downstream msm-4.9 kernel. Copyright (c) 2012-2018, The Linux Foundation.
 *
 * On MSM8953 the sensor core (SSC) runs on the ADSP, which remoteproc
 * boots, so the SLPI loader half of the downstream driver is not needed.
 * What the daemon still needs is DSPS_IOCTL_READ_SLOW_TIMER: the QTimer
 * count scaled to the DSP's 32768 Hz clock, which it uses to convert
 * sensor sample timestamps into Android time. Without /dev/sensors,
 * sns_time_init fails and the daemon gives the HAL no usable timebase.
 */

#include <linux/compat.h>
#include <linux/fs.h>
#include <linux/ioctl.h>
#include <linux/math64.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/uaccess.h>
#include <clocksource/arm_arch_timer.h>

#define DSPS_IOCTL_MAGIC		'd'
/* The downstream uapi declares the size as a pointer, so the command
 * number differs between 64-bit and 32-bit callers; accept both. */
#define DSPS_IOCTL_READ_SLOW_TIMER	_IOR(DSPS_IOCTL_MAGIC, 3, unsigned int *)
#define DSPS_IOCTL_READ_SLOW_TIMER32	_IOR(DSPS_IOCTL_MAGIC, 3, compat_uptr_t)

/*
 * 19.2 MHz QTimer ticks to 32768 Hz: x * 32768 / 19200000, computed as
 * (x << 4) / 0x249f so a 56-bit tick count cannot overflow.
 */
#define QTICK_DIV_FACTOR		0x249f

static u32 sns_read_qtimer(void)
{
	return (u32)div_u64(arch_timer_read_counter() << 4, QTICK_DIV_FACTOR);
}

static long sensors_ssc_ioctl(struct file *file, unsigned int cmd,
			      unsigned long arg)
{
	switch (cmd) {
	case DSPS_IOCTL_READ_SLOW_TIMER:
	case DSPS_IOCTL_READ_SLOW_TIMER32:
		return put_user(sns_read_qtimer(), (u32 __user *)arg);
	default:
		return -EINVAL;
	}
}

static long sensors_ssc_compat_ioctl(struct file *file, unsigned int cmd,
				     unsigned long arg)
{
	return sensors_ssc_ioctl(file, cmd, (unsigned long)compat_ptr(arg));
}

static const struct file_operations sensors_ssc_fops = {
	.owner		= THIS_MODULE,
	.unlocked_ioctl	= sensors_ssc_ioctl,
	.compat_ioctl	= sensors_ssc_compat_ioctl,
};

static struct miscdevice sensors_ssc_dev = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "sensors",
	.fops	= &sensors_ssc_fops,
};

module_misc_device(sensors_ssc_dev);

MODULE_DESCRIPTION("Qualcomm sensor daemon timer interface (/dev/sensors)");
MODULE_LICENSE("GPL");
