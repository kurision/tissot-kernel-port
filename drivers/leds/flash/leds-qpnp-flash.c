// SPDX-License-Identifier: GPL-2.0-only
/*
 * PMI8950 dual-channel flash and torch.
 * Register programming based on the downstream QPNP flash driver.
 * Copyright (c) 2014-2018, The Linux Foundation. All rights reserved.
 */

#include <linux/delay.h>
#include <linux/leds.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>

#define FLASH_TYPE			0x04
#define FLASH_TYPE_LED			0x18
#define FLASH_SUBTYPE			0x05
#define FLASH_SUBTYPE_DUAL		0x01
#define FLASH_FAULT_STATUS		0x08
#define FLASH_OPEN_FAULT		GENMASK(3, 2)
#define FLASH_SAFETY_TIMER		0x40
#define FLASH_MAX_CURRENT		0x41
#define FLASH_CURRENT(n)		(0x42 + (n))
#define FLASH_CLAMP_CURRENT		0x44
#define FLASH_ENABLE			0x46
#define FLASH_MODULE_ENABLE		BIT(7)
#define FLASH_MODULE_MASK		GENMASK(7, 5)
#define FLASH_MODULE_DEFAULT		0x60
#define FLASH_STROBE			0x47
#define FLASH_STROBE_CH(n)		(BIT(7) >> (n))
#define FLASH_STROBE_MASK		0xc4
#define FLASH_HEADROOM_SENSE(n)		(0x5c + (n))
#define FLASH_SEC_ACCESS		0xd0
#define FLASH_UNLOCK			0xa5
#define FLASH_PERPH_RESET		0xda
#define FLASH_TORCH			0xe4
#define FLASH_LEVEL_MASK		GENMASK(6, 0)
#define FLASH_TORCH_LEVEL		0x0f
#define FLASH_STROBE_LEVEL		0x4f
#define FLASH_TORCH_MAX_MA		200
#define FLASH_STROBE_MAX_MA		1000
#define FLASH_MIN_MA			13
#define FLASH_MAX_MS			1280
#define FLASH_CHANNELS			2

struct qpnp_flash_setting {
	u8 reg;
	u8 mask;
	u8 value;
};

struct qpnp_flash {
	struct device *dev;
	struct regmap *regmap;
	struct regulator *supply;
	struct power_supply *battery;
	struct mutex lock;
	unsigned int base;
	unsigned int torch_ma[FLASH_CHANNELS];
	unsigned int flash_ma[FLASH_CHANNELS];
	unsigned int timeout_ms;
	bool supply_on;
	bool charger_active;
	bool shutting_down;
};

struct qpnp_flash_led {
	struct led_classdev cdev;
	unsigned int *current_ma;
};

static int qpnp_flash_update(struct qpnp_flash *flash, unsigned int reg,
			     unsigned int mask, unsigned int value)
{
	return regmap_update_bits(flash->regmap, flash->base + reg, mask, value);
}

static int qpnp_flash_torch_mode(struct qpnp_flash *flash, bool enable)
{
	int ret;

	ret = regmap_write(flash->regmap, flash->base + FLASH_SEC_ACCESS,
			   FLASH_UNLOCK);
	if (ret)
		return ret;

	return qpnp_flash_update(flash, FLASH_TORCH, 0x03, enable ? 0 : 0x03);
}

static int qpnp_flash_off(struct qpnp_flash *flash)
{
	union power_supply_propval inactive = { .intval = 0 };
	int ret, err;

	if (!flash->supply_on && !flash->charger_active)
		return 0;

	ret = qpnp_flash_update(flash, FLASH_STROBE, FLASH_STROBE_MASK, 0);
	usleep_range(2160, 2200);
	err = qpnp_flash_update(flash, FLASH_ENABLE, FLASH_MODULE_MASK,
				FLASH_MODULE_DEFAULT);
	if (!ret)
		ret = err;

	err = qpnp_flash_torch_mode(flash, false);
	if (!ret)
		ret = err;

	if (flash->charger_active) {
		err = power_supply_set_property(flash->battery,
						POWER_SUPPLY_PROP_FLASH_ACTIVE,
						&inactive);
		if (!err)
			flash->charger_active = false;
		if (!ret)
			ret = err;
	}

	if (flash->supply_on) {
		err = regulator_disable(flash->supply);
		if (!err)
			flash->supply_on = false;
		if (!ret)
			ret = err;
	}

	return ret;
}

static int qpnp_flash_on(struct qpnp_flash *flash)
{
	union power_supply_propval active = { .intval = 1 };
	unsigned int curr[FLASH_CHANNELS], fault, limit, level, strobe = 0;
	bool is_flash;
	int i, ret;

	for (i = 0; i < FLASH_CHANNELS; i++)
		curr[i] = READ_ONCE(flash->flash_ma[i]);
	is_flash = curr[0] || curr[1];
	if (!is_flash)
		for (i = 0; i < FLASH_CHANNELS; i++)
			curr[i] = READ_ONCE(flash->torch_ma[i]);
	if (!curr[0] && !curr[1])
		return 0;

	ret = regmap_read(flash->regmap, flash->base + FLASH_FAULT_STATUS, &fault);
	if (ret)
		return ret;
	if (fault & FLASH_OPEN_FAULT)
		return -EIO;

	ret = regulator_enable(flash->supply);
	if (ret)
		return ret;
	flash->supply_on = true;

	if (is_flash) {
		/* Clear the charger state even if its multi-step update fails. */
		flash->charger_active = true;
		ret = power_supply_set_property(flash->battery,
						POWER_SUPPLY_PROP_FLASH_ACTIVE,
						&active);
		if (ret)
			return ret;

		ret = qpnp_flash_update(flash, FLASH_SAFETY_TIMER, FLASH_LEVEL_MASK,
					flash->timeout_ms / 10 - 1);
		if (ret)
			return ret;
	}

	ret = qpnp_flash_torch_mode(flash, !is_flash);
	if (ret)
		return ret;

	limit = is_flash ? FLASH_STROBE_MAX_MA : FLASH_TORCH_MAX_MA;
	level = is_flash ? FLASH_STROBE_LEVEL : FLASH_TORCH_LEVEL;
	for (i = 0; i < FLASH_CHANNELS; i++) {
		unsigned int value = 0;

		if (curr[i]) {
			value = clamp_t(unsigned int, curr[i], FLASH_MIN_MA, limit) * level / limit;
			strobe |= FLASH_STROBE_CH(i);
		}

		ret = qpnp_flash_update(flash, FLASH_CURRENT(i), FLASH_LEVEL_MASK, value);
		if (ret)
			return ret;
		ret = qpnp_flash_update(flash, FLASH_HEADROOM_SENSE(i), 0x81,
					curr[i] ? 0x81 : 0x01);
		if (ret)
			return ret;
	}

	ret = qpnp_flash_update(flash, FLASH_MAX_CURRENT, FLASH_LEVEL_MASK, level);
	if (ret)
		return ret;
	ret = qpnp_flash_update(flash, FLASH_ENABLE,
				is_flash ? FLASH_MODULE_ENABLE : FLASH_MODULE_MASK,
				FLASH_MODULE_ENABLE);
	if (ret)
		return ret;
	if (is_flash)
		usleep_range(1000, 1100);

	return qpnp_flash_update(flash, FLASH_STROBE, FLASH_STROBE_MASK, strobe);
}

static void qpnp_flash_set_current(struct led_classdev *cdev,
				   enum led_brightness brightness)
{
	struct qpnp_flash_led *led = container_of(cdev, struct qpnp_flash_led, cdev);

	WRITE_ONCE(*led->current_ma, brightness);
}

static int qpnp_flash_switch(struct led_classdev *cdev,
			     enum led_brightness brightness)
{
	struct qpnp_flash *flash = dev_get_drvdata(cdev->dev->parent);
	int ret, err;

	mutex_lock(&flash->lock);
	ret = qpnp_flash_off(flash);
	if (!ret && brightness && !flash->shutting_down) {
		ret = qpnp_flash_on(flash);
		if (ret) {
			err = qpnp_flash_off(flash);
			if (err)
				dev_err(flash->dev, "failed to disable flash: %d\n", err);
		}
	}
	mutex_unlock(&flash->lock);

	return ret;
}

static void qpnp_flash_shutdown(struct platform_device *pdev)
{
	struct qpnp_flash *flash = platform_get_drvdata(pdev);
	int ret;

	mutex_lock(&flash->lock);
	flash->shutting_down = true;
	ret = qpnp_flash_off(flash);
	mutex_unlock(&flash->lock);

	if (ret)
		dev_err(flash->dev, "failed to disable flash: %d\n", ret);
}

static void qpnp_flash_cleanup(void *data)
{
	struct platform_device *pdev = data;
	struct qpnp_flash *flash = platform_get_drvdata(pdev);

	qpnp_flash_shutdown(pdev);
	power_supply_put(flash->battery);
}

/* Tissot donor settings: 500 mV headroom, 128 us startup, 200 mA clamp. */
static const struct qpnp_flash_setting qpnp_flash_settings[] = {
	{ FLASH_ENABLE, FLASH_MODULE_MASK, FLASH_MODULE_DEFAULT },
	{ FLASH_STROBE, FLASH_STROBE_MASK, 0 },
	{ 0x48, 0x03, 0 },	/* Safety timer mode */
	{ 0x4a, 0x03, 0x03 },	/* Headroom */
	{ 0x4b, 0x03, 0x03 },	/* Startup delay */
	{ FLASH_CLAMP_CURRENT, FLASH_LEVEL_MASK, 200 * FLASH_STROBE_LEVEL / 1000 },
	{ 0x4f, 0xc0, 0x40 },	/* Charger VREG_OK */
	{ 0x51, 0x80, 0x80 },	/* Fault detection */
	{ 0x4c, 0xe0, 0x20 },	/* Module mask */
	{ 0x52, 0xbf, 0xa0 },	/* Thermal derate, 5% at donor threshold */
	{ 0x54, 0xbf, 0xad },	/* 6.7 us current ramp */
	{ 0x5a, 0xf3, 0xd1 },	/* VPH droop, 3 V and 10 us debounce */
};

static int qpnp_flash_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct qpnp_flash *flash;
	unsigned int val, seen = 0;
	int i, ret;

	flash = devm_kzalloc(dev, sizeof(*flash), GFP_KERNEL);
	if (!flash)
		return -ENOMEM;
	flash->dev = dev;
	flash->timeout_ms = FLASH_MAX_MS;
	flash->regmap = dev_get_regmap(dev->parent, NULL);
	if (!flash->regmap)
		return -ENODEV;
	ret = of_property_read_u32(dev->of_node, "reg", &flash->base);
	if (ret)
		return ret;
	ret = regmap_read(flash->regmap, flash->base + FLASH_TYPE, &val);
	if (ret)
		return ret;
	if (val != FLASH_TYPE_LED)
		return -ENODEV;
	ret = regmap_read(flash->regmap, flash->base + FLASH_SUBTYPE, &val);
	if (ret)
		return ret;
	if (val != FLASH_SUBTYPE_DUAL)
		return dev_err_probe(dev, -ENODEV, "unsupported flash subtype %#x\n", val);

	flash->supply = devm_regulator_get_optional(dev, "flash-enable");
	if (IS_ERR(flash->supply))
		return dev_err_probe(dev, PTR_ERR(flash->supply), "flash supply unavailable\n");
	ret = devm_mutex_init(dev, &flash->lock);
	if (ret)
		return ret;

	flash->battery = power_supply_get_by_name("battery");
	if (!flash->battery)
		return -EPROBE_DEFER;
	platform_set_drvdata(pdev, flash);
	ret = devm_add_action_or_reset(dev, qpnp_flash_cleanup, pdev);
	if (ret)
		return ret;

	for (i = 0; i < ARRAY_SIZE(qpnp_flash_settings); i++) {
		const struct qpnp_flash_setting *setting = &qpnp_flash_settings[i];

		ret = qpnp_flash_update(flash, setting->reg, setting->mask, setting->value);
		if (ret)
			return dev_err_probe(dev, ret, "flash init failed at %#x\n", setting->reg);
	}
	ret = regmap_write(flash->regmap, flash->base + FLASH_SEC_ACCESS, FLASH_UNLOCK);
	if (ret)
		return ret;
	ret = qpnp_flash_update(flash, FLASH_PERPH_RESET, BIT(3), 0);
	if (ret)
		return ret;
	ret = qpnp_flash_torch_mode(flash, false);
	if (ret)
		return ret;

	for_each_available_child_of_node_scoped(dev->of_node, child) {
		struct qpnp_flash_led *led;
		const char *label;
		unsigned int id, index, max_current;

		led = devm_kzalloc(dev, sizeof(*led), GFP_KERNEL);
		if (!led)
			return -ENOMEM;
		ret = of_property_read_u32(child, "qcom,id", &id);
		if (ret)
			return ret;
		ret = of_property_read_string(child, "label", &label);
		if (ret)
			return ret;
		ret = of_property_read_string(child, "qcom,led-name", &led->cdev.name);
		if (ret)
			return ret;
		ret = of_property_read_string(child, "qcom,default-led-trigger",
					      &led->cdev.default_trigger);
		if (ret)
			return ret;

		if (!strcmp(label, "switch") && id == FLASH_CHANNELS) {
			index = 2 * FLASH_CHANNELS;
			led->cdev.max_brightness = 1;
			led->cdev.brightness_set_blocking = qpnp_flash_switch;
			ret = of_property_read_u32(child, "qcom,duration", &val);
			if (ret)
				return ret;
			if (val < 10 || val > FLASH_MAX_MS || val % 10)
				return -EINVAL;
			flash->timeout_ms = val;
		} else if (id < FLASH_CHANNELS) {
			if (!strcmp(label, "flash")) {
				index = id;
				max_current = FLASH_STROBE_MAX_MA;
				led->current_ma = &flash->flash_ma[id];
			} else if (!strcmp(label, "torch")) {
				index = FLASH_CHANNELS + id;
				max_current = FLASH_TORCH_MAX_MA;
				led->current_ma = &flash->torch_ma[id];
			} else {
				return -EINVAL;
			}
			ret = of_property_read_u32(child, "qcom,max-current", &val);
			if (ret)
				return ret;
			if (val < FLASH_MIN_MA || val > max_current)
				return -EINVAL;
			led->cdev.max_brightness = val;
			led->cdev.brightness_set = qpnp_flash_set_current;
		} else {
			return -EINVAL;
		}

		if (seen & BIT(index))
			return -EINVAL;
		seen |= BIT(index);

		ret = devm_led_classdev_register(dev, &led->cdev);
		if (ret)
			return dev_err_probe(dev, ret, "failed to register %s\n", led->cdev.name);
	}

	return seen == GENMASK(2 * FLASH_CHANNELS, 0) ? 0 : -EINVAL;
}

static const struct of_device_id qpnp_flash_of_match[] = {
	{ .compatible = "qcom,pmi8950-flash-led" },
	{ }
};
MODULE_DEVICE_TABLE(of, qpnp_flash_of_match);

static struct platform_driver qpnp_flash_driver = {
	.probe = qpnp_flash_probe,
	.shutdown = qpnp_flash_shutdown,
	.driver = {
		.name = "pmi8950-flash",
		.of_match_table = qpnp_flash_of_match,
	},
};
module_platform_driver(qpnp_flash_driver);

MODULE_DESCRIPTION("Qualcomm PMI8950 camera flash");
MODULE_LICENSE("GPL");
