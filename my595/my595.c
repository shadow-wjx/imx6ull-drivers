#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/module.h>
#include <linux/spi/spi.h>
#include <linux/of.h>
#include <linux/device.h>
#include <linux/gpio/consumer.h>
#include <linux/sysfs.h>
#include <linux/slab.h>
#include <linux/delay.h>

#define DEV_NAME "my595"

struct my595_dev {
	struct spi_device *spi;
	struct gpio_desc *latch;
	u8 value;
	struct class *cls;
	struct device *dev;
};

static struct my595_dev *my595;

static ssize_t value_show(struct device *dev, struct device_attribute *attr,
			  char *buf)
{
	struct my595_dev *d = dev_get_drvdata(dev);

	return sprintf(buf, "%u\n", d->value);
}

static ssize_t value_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	struct my595_dev *d = dev_get_drvdata(dev);
	u8 val;
	int ret;

	ret = kstrtou8(buf, 0, &val);
	if (ret)
		return ret;

	ret = spi_write(d->spi, &val, 1);
	if (ret) {
		dev_err(dev, "spi_write failed: %d\n", ret);
		return ret;
	}

	if (d->latch) {
		gpiod_set_value(d->latch, 1);
		udelay(1);
		gpiod_set_value(d->latch, 0);
	}

	d->value = val;
	dev_info(dev, "write 0x%02x\n", val);
	return count;
}
static DEVICE_ATTR_RW(value);

static struct attribute *my595_attrs[] = {
	&dev_attr_value.attr,
	NULL,
};
ATTRIBUTE_GROUPS(my595);

static int my595_probe(struct spi_device *spi)
{
	int ret;

	my595 = devm_kzalloc(&spi->dev, sizeof(*my595), GFP_KERNEL);
	if (!my595)
		return -ENOMEM;

	my595->spi = spi;

	spi->mode = SPI_MODE_0;
	spi->bits_per_word = 8;
	ret = spi_setup(spi);
	if (ret) {
		dev_err(&spi->dev, "spi_setup failed: %d\n", ret);
		return ret;
	}

	my595->latch = devm_gpiod_get_optional(&spi->dev, "latch",
					       GPIOD_OUT_LOW);
	if (IS_ERR(my595->latch)) {
		dev_warn(&spi->dev, "get latch gpio failed\n");
		my595->latch = NULL;
	}

	my595->cls = class_create(THIS_MODULE, DEV_NAME);
	if (IS_ERR(my595->cls))
		return PTR_ERR(my595->cls);

	my595->dev = device_create_with_groups(my595->cls, &spi->dev, 0, my595,
					       my595_groups, DEV_NAME);
	if (IS_ERR(my595->dev)) {
		class_destroy(my595->cls);
		return PTR_ERR(my595->dev);
	}

	dev_info(&spi->dev, "probe ok, mode=%d, max_speed=%u\n",
		 spi->mode, spi->max_speed_hz);
	return 0;
}

static int my595_remove(struct spi_device *spi)
{
	device_destroy(my595->cls, 0);
	class_destroy(my595->cls);
	dev_info(&spi->dev, "removed\n");
	return 0;
}

static const struct of_device_id my595_of_match[] = {
	{ .compatible = "fairchild,74hc595" },
	{ }
};
MODULE_DEVICE_TABLE(of, my595_of_match);

static const struct spi_device_id my595_id[] = {
	{ "74hc595", 0 },
	{ }
};
MODULE_DEVICE_TABLE(spi, my595_id);

static struct spi_driver my595_driver = {
	.probe = my595_probe,
	.remove = my595_remove,
	.driver = {
		.name = DEV_NAME,
		.of_match_table = my595_of_match,
	},
	.id_table = my595_id,
};
module_spi_driver(my595_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("74HC595 SPI driver");
