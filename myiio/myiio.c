#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/iio/triggered_buffer.h>
#include <linux/iio/trigger_consumer.h>
#include <linux/module.h>
#include <linux/i2c.h>
#include <linux/regmap.h>
#include <linux/iio/iio.h>
#include <linux/delay.h>
#include <linux/iio/buffer.h>
#include <linux/hrtimer.h>
#include <linux/iio/trigger.h>
#include <linux/clk.h>





#define DEV_NAME "myiio"

#define REG_WHO_AM_I     0x75
#define REG_PWR_MGMT_1   0x6B
#define REG_PWR_MGMT_2   0x6C
#define REG_ACCEL_XOUT_H 0x3B
#define REG_GYRO_XOUT_H  0x43

struct myiio_state {
	struct regmap *map;
    s16 calibbias[6];      /* accel 0-2, gyro 3-5 */
    struct hrtimer timer;
	struct iio_trigger *trig;
	unsigned int rate;      /* 当前频率 Hz */
	ktime_t period;         /* 对应周期 */
};

static const struct regmap_config myiio_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0x75,
	.cache_type = REGCACHE_NONE,
};

#define MYIIO_CHAN(_type, _mod, _idx) {                                 \
	.type = _type,                                                  \
	.modified = 1,                                                  \
	.channel2 = _mod,                                               \
	.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) |                  \
			      BIT(IIO_CHAN_INFO_CALIBBIAS),             \
	.info_mask_shared_by_type = BIT(IIO_CHAN_INFO_SCALE),           \
	.scan_index = _idx,                                             \
	.scan_type = {                                                  \
		.sign = 's',                                            \
		.realbits = 16,                                         \
		.storagebits = 16,                                      \
		.endianness = IIO_BE,                                   \
	},                                                              \
}

static const struct iio_chan_spec myiio_channels[] = {
	MYIIO_CHAN(IIO_ACCEL,    IIO_MOD_X, 0),
	MYIIO_CHAN(IIO_ACCEL,    IIO_MOD_Y, 1),
	MYIIO_CHAN(IIO_ACCEL,    IIO_MOD_Z, 2),
	MYIIO_CHAN(IIO_ANGL_VEL, IIO_MOD_X, 3),
	MYIIO_CHAN(IIO_ANGL_VEL, IIO_MOD_Y, 4),
	MYIIO_CHAN(IIO_ANGL_VEL, IIO_MOD_Z, 5),
    IIO_CHAN_SOFT_TIMESTAMP(6), 
};


static int myiio_chan_index(const struct iio_chan_spec *chan)
{
	switch (chan->channel2) {
	case IIO_MOD_X:
		return 0;
	case IIO_MOD_Y:
		return 1;
	case IIO_MOD_Z:
		return 2;
	default:
		return -EINVAL;
	}
}

static int myiio_read_raw(struct iio_dev *indio_dev,
			  struct iio_chan_spec const *chan,
			  int *val, int *val2, long mask)
{
	struct myiio_state *st = iio_priv(indio_dev);
	u8 buf[2];
	int idx, slot, ret;

	idx = myiio_chan_index(chan);      /* 0/1/2 */
	if (idx < 0)
		return -EINVAL;

	slot = (chan->type == IIO_ANGL_VEL) ? idx + 3 : idx;

	switch (mask) {
	case IIO_CHAN_INFO_RAW:
		ret = regmap_bulk_read(st->map,
				       (chan->type == IIO_ANGL_VEL ?
					REG_GYRO_XOUT_H : REG_ACCEL_XOUT_H)
				       + idx * 2, buf, 2);
		if (ret)
			return ret;
		*val = (s16)((buf[0] << 8) | buf[1]);
		*val -= st->calibbias[slot];
		return IIO_VAL_INT;

	case IIO_CHAN_INFO_CALIBBIAS:
		*val = st->calibbias[slot];
		return IIO_VAL_INT;

	case IIO_CHAN_INFO_SCALE:
		if (chan->type == IIO_ANGL_VEL) {
			/* ±250°/s: 1/131 °/s → rad/s = 0.000133090 */
			*val = 0;
			*val2 = 133090;
			return IIO_VAL_INT_PLUS_NANO;
		}
		*val = 0;
		*val2 = 598;
		return IIO_VAL_INT_PLUS_MICRO;
	}

	return -EINVAL;
}



static int myiio_write_raw(struct iio_dev *indio_dev,
			   struct iio_chan_spec const *chan,
			   int val, int val2, long mask)
{
	struct myiio_state *st = iio_priv(indio_dev);
	int idx, slot;

	idx = myiio_chan_index(chan);
	if (idx < 0)
		return -EINVAL;

	slot = (chan->type == IIO_ANGL_VEL) ? idx + 3 : idx;

	switch (mask) {
	case IIO_CHAN_INFO_CALIBBIAS:
		st->calibbias[slot] = (s16)val;
		return 0;
	}

	return -EINVAL;
}

static enum hrtimer_restart myiio_timer_fn(struct hrtimer *t)
{
	struct myiio_state *st = container_of(t, struct myiio_state, timer);

	iio_trigger_poll(st->trig);
	hrtimer_forward_now(t, st->period);   /* 100Hz */
	return HRTIMER_RESTART;
}

static int myiio_trig_set_state(struct iio_trigger *trig, bool state)
{
	struct iio_dev *indio_dev = iio_trigger_get_drvdata(trig);
	struct myiio_state *st = iio_priv(indio_dev);

	if (state)
		hrtimer_start(&st->timer, ms_to_ktime(10), HRTIMER_MODE_REL);
	else
		hrtimer_cancel(&st->timer);

	return 0;
}

static const struct iio_trigger_ops myiio_trig_ops = {
	.set_trigger_state = myiio_trig_set_state,
};


static irqreturn_t myiio_trigger_handler(int irq, void *p)
{
	struct iio_poll_func *pf = p;
	struct iio_dev *indio_dev = pf->indio_dev;
	struct myiio_state *st = iio_priv(indio_dev);
	u8 buf[16] = {0};
	int ret;

	/* 按 scan_index 顺序：accel x/y/z 然后 gyro x/y/z */
	ret = regmap_bulk_read(st->map, REG_ACCEL_XOUT_H, buf, 6);
	if (ret)
		goto done;

	ret = regmap_bulk_read(st->map, REG_GYRO_XOUT_H, buf + 6, 6);
	if (ret)
		goto done;

	iio_push_to_buffers_with_timestamp(indio_dev, buf,
					   iio_get_time_ns(indio_dev));

done:
	iio_trigger_notify_done(indio_dev->trig);
	return IRQ_HANDLED;
}

/* ============ rate 属性：运行时可变采样率 ============ */

static ssize_t rate_show(struct device *dev,
			 struct device_attribute *attr, char *buf)
{
	struct iio_dev *indio_dev = dev_to_iio_dev(dev);
	struct myiio_state *st = iio_priv(indio_dev);

	return sprintf(buf, "%u\n", st->rate);
}

static ssize_t rate_store(struct device *dev,
			  struct device_attribute *attr,
			  const char *buf, size_t len)
{
	struct iio_dev *indio_dev = dev_to_iio_dev(dev);
	struct myiio_state *st = iio_priv(indio_dev);
	unsigned int rate;
	int ret;

	ret = kstrtouint(buf, 10, &rate);
	if (ret)
		return ret;

	if (rate < 1 || rate > 1000)
		return -EINVAL;

	hrtimer_cancel(&st->timer);
	st->rate = rate;
	st->period = ns_to_ktime(NSEC_PER_SEC / rate);
	hrtimer_start(&st->timer, st->period, HRTIMER_MODE_REL);

	return len;
}


static DEVICE_ATTR_RW(rate);

static struct attribute *myiio_attributes[] = {
	&dev_attr_rate.attr,
	NULL,
};

static const struct attribute_group myiio_attribute_group = {
	.attrs = myiio_attributes,
};

/* ============ rate 属性结束 ============ */

static const struct iio_info myiio_info = {
	.read_raw  = myiio_read_raw,
	.write_raw = myiio_write_raw,
	.attrs     = &myiio_attribute_group,   /* ← 只加这一行 */
};



static int myiio_probe(struct i2c_client *client,
		       const struct i2c_device_id *id)
{
	struct iio_dev *indio_dev;
	struct myiio_state *st;
	unsigned int whoami;
	int ret;

	indio_dev = devm_iio_device_alloc(&client->dev, sizeof(*st));
	if (!indio_dev)
		return -ENOMEM;

	st = iio_priv(indio_dev);

	st->map = devm_regmap_init_i2c(client, &myiio_regmap_config);
		struct clk *clk;

	clk = devm_clk_get(&client->dev, NULL);
	if (IS_ERR(clk))
		dev_info(&client->dev, "clk_get failed: %ld\n", PTR_ERR(clk));
	else
		dev_info(&client->dev, "clk rate = %lu\n", clk_get_rate(clk));

	if (IS_ERR(st->map))
		return PTR_ERR(st->map);

	ret = regmap_read(st->map, REG_WHO_AM_I, &whoami);
	if (ret)
		return ret;
	dev_info(&client->dev, "WHO_AM_I = 0x%02x\n", whoami);

	regmap_write(st->map, REG_PWR_MGMT_1, 0x00);
	regmap_write(st->map, REG_PWR_MGMT_2, 0x00);
	msleep(50);

	indio_dev->name = DEV_NAME;
	indio_dev->info = &myiio_info;
	indio_dev->modes = INDIO_DIRECT_MODE;      /* 去掉 INDIO_BUFFER_SOFTWARE */
	indio_dev->channels = myiio_channels;
	indio_dev->num_channels = ARRAY_SIZE(myiio_channels);

	st->rate = 100;
    st->period = ns_to_ktime(NSEC_PER_SEC / st->rate);
	/* 1. hrtimer */
	hrtimer_init(&st->timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	st->timer.function = myiio_timer_fn;

	/* 2. trigger */
		st->trig = devm_iio_trigger_alloc(&client->dev, "%s-dev%d",
					  indio_dev->name, indio_dev->id);
        	i2c_set_clientdata(client, indio_dev);

	if (!st->trig)
		return -ENOMEM;

	st->trig->owner = THIS_MODULE;
	st->trig->dev.parent = &client->dev;
	st->trig->ops = &myiio_trig_ops;
	iio_trigger_set_drvdata(st->trig, indio_dev);


	ret = devm_iio_trigger_register(&client->dev, st->trig);
	if (ret)
		return ret;

			indio_dev->trig = st->trig;

	/* 3. buffer */
	ret = devm_iio_triggered_buffer_setup(&client->dev, indio_dev,
					      NULL, myiio_trigger_handler,
					      NULL);
	if (ret)
		return ret;

	/* 4. 注册设备 */
	ret = iio_device_register(indio_dev);
	if (ret)
		return ret;

	dev_info(&client->dev, "probe ok\n");
	return 0;
}

static int myiio_remove(struct i2c_client *client)
{
	struct iio_dev *indio_dev = i2c_get_clientdata(client);

	iio_device_unregister(indio_dev);
	dev_info(&client->dev, "removed\n");
	return 0;
}


static const struct of_device_id myiio_of_match[] = {
	{ .compatible = "invensense,mpu6050" },
	{ }
};
MODULE_DEVICE_TABLE(of, myiio_of_match);

static const struct i2c_device_id myiio_id[] = {
	{ "mpu6050", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, myiio_id);

static struct i2c_driver myiio_driver = {
	.probe = myiio_probe,
	.remove = myiio_remove,
	.driver = {
		.name = DEV_NAME,
		.of_match_table = myiio_of_match,
	},
	.id_table = myiio_id,
};
module_i2c_driver(myiio_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MPU6050 IIO minimal driver");
