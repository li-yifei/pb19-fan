// SPDX-License-Identifier: GPL-2.0-only
/* Minisforum M2 PB19 EC 1.06 fan telemetry and curve control. */
#include <linux/acpi.h>
#include <linux/mutex.h>
#include <linux/string.h>
#include <linux/kstrtox.h>
#include <linux/sysfs.h>
#include <linux/dmi.h>
#include <linux/hwmon.h>
#include <linux/module.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/reboot.h>
#include <linux/suspend.h>
#include <linux/platform_device.h>

static struct platform_device *pdev;
static struct device *hwdev;

static const struct dmi_system_id boards[] = {
	{
		.matches = {
			DMI_EXACT_MATCH(DMI_SYS_VENDOR, "Micro Computer (HK) Tech Limited"),
			DMI_EXACT_MATCH(DMI_PRODUCT_NAME, "M2"),
			DMI_EXACT_MATCH(DMI_BOARD_NAME, "PTBNB"),
			DMI_EXACT_MATCH(DMI_BIOS_VERSION, "PB19V1.14"),
		},
	},
	{}
};

/*
 * PB19 EC 1.06: the ITE ID at the outer index/data pair must match the
 * controller visible through I2EC. Keep the window reserved while bound.
 * Only the first channel has a validated control path.
 */
#define INDEX_PORT 0x4e
#define DATA_PORT  0x4f
#define EC_MODE    0x0f02
#define EC_VALID   0x0f05
#define CURVE_MODE 0x11
#define CURVE_VALID 0x02
#define CURVE_TEMP 0x0f19
#define DUTY_TOP   183

static DEFINE_MUTEX(curve_lock);
static bool have_port, quiesced;
static const u16 row_addr[] = { 0x0f06, 0x0f07, 0x0f08, 0x0f1b, 0x0f1c, 0x0f1d };
static unsigned int active_curve[4];

static u8 sio_read(u8 reg)
{
	outb(reg, INDEX_PORT);
	return inb(DATA_PORT);
}

static void sio_write(u8 reg, u8 val)
{
	outb(reg, INDEX_PORT);
	outb(val, DATA_PORT);
}

static void select_byte(u16 addr)
{
	sio_write(0x2e, 0x11);
	sio_write(0x2f, addr >> 8);
	sio_write(0x2e, 0x10);
	sio_write(0x2f, addr & 0xff);
	sio_write(0x2e, 0x12);
}

static u8 native_read(u16 addr)
{
	select_byte(addr);
	return sio_read(0x2f);
}

static int native_set(u16 addr, u8 val)
{
	select_byte(addr);
	sio_write(0x2f, val);
	return native_read(addr) == val ? 0 : -EIO;
}

static bool native_identity(void)
{
	return sio_read(0x20) == 0x55 && sio_read(0x21) == 0x70 &&
	       sio_read(0x22) == 7 && native_read(0x2000) == 0x55 &&
	       native_read(0x2001) == 0x70 && native_read(0x2002) == 7 &&
	       native_read(0x200d) == 0xcb && native_read(0x0400) == 1 &&
	       native_read(0x0401) == 6;
}

#include "curve_transaction.h"

static int restore_curve(void)
{
	int ret;

	mutex_lock(&curve_lock);
	ret = restore_locked();
	if (have_port)
		outb(0x20, INDEX_PORT);
	mutex_unlock(&curve_lock);
	if (ret)
		pr_err("pb19_fan: firmware curve handback failed: %d\n", ret);
	return ret;
}

static ssize_t fan1_curve_show(struct device *dev, struct device_attribute *attr,
			       char *buf)
{
	ssize_t n;

	mutex_lock(&curve_lock);
	if (state == ACTIVE) {
		if (!native_identity() || native_read(EC_MODE) != CURVE_MODE ||
		    native_read(EC_VALID) != CURVE_VALID)
			state = RECOVERY;
		outb(0x20, INDEX_PORT);
	}
	if (state == RECOVERY)
		n = sysfs_emit(buf, "recovery-required\n");
	else if (state == ACTIVE)
		n = sysfs_emit(buf, "%u %u %u %u\n", active_curve[0], active_curve[1],
			       active_curve[2], active_curve[3]);
	else
		n = sysfs_emit(buf, "firmware\n");
	mutex_unlock(&curve_lock);
	return n;
}

static ssize_t fan1_curve_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	unsigned int values[4], t1, t2, low, mid;
	char **args;
	int argc;
	u8 row[ARRAY_SIZE(row_addr)];
	int i, ret;

	if (memchr(buf, 0, count))
		return -EINVAL;

	if (sysfs_streq(buf, "firmware")) {
		ret = restore_curve();
		return ret ? ret : count;
	}
	args = argv_split(GFP_KERNEL, buf, &argc);
	if (!args)
		return -ENOMEM;
	ret = -EINVAL;
	if (argc == ARRAY_SIZE(values)) {
		for (i = 0; i < argc; i++)
			if (kstrtouint(args[i], 10, &values[i]))
				break;
		if (i == argc)
			ret = 0;
	}
	argv_free(args);
	if (ret)
		return ret;
	t1 = values[0];
	t2 = values[1];
	low = values[2];
	mid = values[3];
	if (t1 < 30 || t2 > 75 || t1 >= t2 || low < 30 || low > mid || mid > 100)
		return -EINVAL;
	row[0] = 2;
	row[1] = t1;
	row[2] = t2;
	row[3] = DIV_ROUND_CLOSEST(low * DUTY_TOP, 100);
	row[4] = DIV_ROUND_CLOSEST(mid * DUTY_TOP, 100);
	row[5] = DUTY_TOP;
	mutex_lock(&curve_lock);
	ret = -EBUSY;
	if (quiesced) {
		mutex_unlock(&curve_lock);
		return -EBUSY;
	}
	ret = -ENODEV;
	if (!native_identity() || native_read(0x00b0) != 1 ||
	    native_read(0x1841) != DUTY_TOP)
		goto out;
	ret = replace_curve(row);
	if (!ret)
		memcpy(active_curve, values, sizeof(active_curve));
out:
	outb(0x20, INDEX_PORT);
	mutex_unlock(&curve_lock);
	return ret ? ret : count;
}

static DEVICE_ATTR_RW(fan1_curve);

static struct attribute *pb19_attrs[] = {
	&dev_attr_fan1_curve.attr,
	NULL
};
ATTRIBUTE_GROUPS(pb19);

/* Freeze curve updates before handing off for shutdown or suspend. */
static int quiesce(void)
{
	int ret;

	mutex_lock(&curve_lock);
	quiesced = true;
	ret = restore_locked();
	outb(0x20, INDEX_PORT);
	if (ret)
		quiesced = false;
	mutex_unlock(&curve_lock);
	return ret;
}

static int reboot_restore(struct notifier_block *nb, unsigned long event, void *data)
{
	if (quiesce())
		pr_err("pb19_fan: shutdown handback failed\n");
	return NOTIFY_DONE;
}

static int pm_restore(struct notifier_block *nb, unsigned long event, void *data)
{
	switch (event) {
	case PM_SUSPEND_PREPARE:
	case PM_HIBERNATION_PREPARE:
	case PM_RESTORE_PREPARE:
		return notifier_from_errno(quiesce());
	case PM_POST_SUSPEND:
	case PM_POST_HIBERNATION:
	case PM_POST_RESTORE:
		mutex_lock(&curve_lock);
		quiesced = false;
		mutex_unlock(&curve_lock);
		break;
	}
	return NOTIFY_DONE;
}

static struct notifier_block reboot_nb = { .notifier_call = reboot_restore };
static struct notifier_block pm_nb = { .notifier_call = pm_restore };

static umode_t pb19_visible(const void *data, enum hwmon_sensor_types type,
			    u32 attr, int channel)
{
	if (type == hwmon_fan && (attr == hwmon_fan_input || attr == hwmon_fan_label))
		return 0444;
	if (have_port && type == hwmon_temp &&
	    (attr == hwmon_temp_input || attr == hwmon_temp_label))
		return 0444;
	if (have_port && type == hwmon_pwm && attr == hwmon_pwm_input)
		return 0444;
	return 0;
}

static int pb19_read(struct device *dev, enum hwmon_sensor_types type,
		     u32 attr, int channel, long *val)
{
	u8 addr, high, low, check;
	int attempt, ret;

	if (channel == 0 && ((type == hwmon_temp && attr == hwmon_temp_input) ||
			     (type == hwmon_pwm && attr == hwmon_pwm_input))) {
		mutex_lock(&curve_lock);
		if (quiesced) {
			mutex_unlock(&curve_lock);
			return -EBUSY;
		}
		ret = -ENODEV;
		if (!native_identity())
			goto native_done;
		if (type == hwmon_temp) {
			/* The curve accumulator can retain its last value under factory control. */
			ret = -ENODATA;
			if (state == ACTIVE && native_read(EC_MODE) == CURVE_MODE &&
			    (native_read(EC_VALID) & CURVE_VALID)) {
				*val = native_read(CURVE_TEMP) * 1000L;
				ret = 0;
			}
		} else if (native_read(0x1841) == DUTY_TOP) {
			u8 duty = native_read(0x1805);

			ret = -ERANGE;
			if (duty <= DUTY_TOP) {
				*val = DIV_ROUND_CLOSEST(duty * 255, DUTY_TOP);
				ret = 0;
			}
		}
native_done:
		outb(0x20, INDEX_PORT);
		mutex_unlock(&curve_lock);
		return ret;
	}
	if (type != hwmon_fan || attr != hwmon_fan_input ||
	    channel < 0 || channel > 1)
		return -EOPNOTSUPP;
	addr = 0x35 + 2 * channel;
	/* A firmware update of the two-byte counter may straddle our reads. */
	for (attempt = 0; attempt < 3; attempt++) {
		ret = ec_read(addr, &high);
		if (ret)
			return ret;
		ret = ec_read(addr + 1, &low);
		if (ret)
			return ret;
		ret = ec_read(addr, &check);
		if (ret)
			return ret;
		if (high == check) {
			*val = (high << 8) | low;
			return 0;
		}
	}
	return -EAGAIN;
}

static int pb19_read_string(struct device *dev, enum hwmon_sensor_types type,
			    u32 attr, int channel, const char **str)
{
	if (type == hwmon_temp && attr == hwmon_temp_label && channel == 0) {
		*str = "EC fan curve";
		return 0;
	}
	if (type == hwmon_fan && attr == hwmon_fan_label && channel >= 0 && channel < 2) {
		*str = channel == 0 ? "EC fan 1" : "EC fan 2";
		return 0;
	}
	return -EOPNOTSUPP;
}

static const struct hwmon_ops pb19_ops = {
	.is_visible = pb19_visible,
	.read = pb19_read,
	.read_string = pb19_read_string,
};
static const struct hwmon_channel_info * const pb19_channels[] = {
	HWMON_CHANNEL_INFO(fan, HWMON_F_INPUT | HWMON_F_LABEL,
			   HWMON_F_INPUT | HWMON_F_LABEL),
	HWMON_CHANNEL_INFO(temp, HWMON_T_INPUT | HWMON_T_LABEL),
	HWMON_CHANNEL_INFO(pwm, HWMON_PWM_INPUT),
	NULL
};
static const struct hwmon_chip_info pb19_chip = {
	.ops = &pb19_ops,
	.info = pb19_channels,
};

static int __init pb19_init(void)
{
	u8 major, minor;
	int ret;

	if (!dmi_check_system(boards))
		return -ENODEV;
	ret = ec_read(0x00, &major);
	if (ret)
		return ret;
	ret = ec_read(0x01, &minor);
	if (ret)
		return ret;
	if (major != 1 || minor != 6)
		return -ENODEV;
	pdev = platform_device_register_simple("pb19-fan", -1, NULL, 0);
	if (IS_ERR(pdev))
		return PTR_ERR(pdev);
	if (!acpi_check_region(INDEX_PORT, 2, "pb19_fan") &&
	    request_region(INDEX_PORT, 2, "pb19_fan")) {
		have_port = native_identity();
		outb(0x20, INDEX_PORT);
		if (!have_port)
			release_region(INDEX_PORT, 2);
	}
	if (have_port) {
		ret = register_reboot_notifier(&reboot_nb);
		if (ret)
			goto release;
		ret = register_pm_notifier(&pm_nb);
		if (ret) {
			unregister_reboot_notifier(&reboot_nb);
			goto release;
		}
	} else {
		dev_info(&pdev->dev, "Native EC unavailable; exposing tachometers only\n");
	}
	hwdev = hwmon_device_register_with_info(&pdev->dev, "pb19_fan", NULL,
						&pb19_chip, have_port ? pb19_groups : NULL);
	if (!IS_ERR(hwdev))
		return 0;
	ret = PTR_ERR(hwdev);
	if (have_port) {
		unregister_pm_notifier(&pm_nb);
		unregister_reboot_notifier(&reboot_nb);
	}
release:
	if (have_port)
		release_region(INDEX_PORT, 2);
	platform_device_unregister(pdev);
	return ret;
}

static void __exit pb19_exit(void)
{
	hwmon_device_unregister(hwdev);
	if (have_port) {
		unregister_pm_notifier(&pm_nb);
		unregister_reboot_notifier(&reboot_nb);
		release_region(INDEX_PORT, 2);
	}
	platform_device_unregister(pdev);
}

module_init(pb19_init);
module_exit(pb19_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Minisforum M2 PB19 fan tachometers and EC curve control");
