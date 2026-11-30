#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt
#include <linux/module.h>
#include <linux/i2c.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/uaccess.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/regmap.h>


#define DEV_NAME "mpu6050"

#define REG_WHO_AM_I     0x75
#define REG_PWR_MGMT_1   0x6B
#define REG_ACCEL_XOUT_H 0x3B
#define REG_PWR_MGMT_2   0x6C
#define REG_GYRO_CONFIG   0x1B
#define REG_ACCEL_CONFIG  0x1C



struct mpu_dev {
	dev_t devid;
	struct cdev cdev;
	struct class *cls;
	struct device *dev;
	struct i2c_client *client;
	struct regmap *map;  
};

static const struct regmap_config mpu_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0x75,
	.cache_type = REGCACHE_NONE,
};


static struct mpu_dev *mpu;

static int mpu_open(struct inode *inode, struct file *filp)
{
	filp->private_data = mpu;
	return 0;
}

/* 一次读 14 字节：加速度6 + 温度2 + 陀螺仪6，保证同源 */
static int mpu_read_all(struct mpu_dev *d,
			s16 *ax, s16 *ay, s16 *az,
			s16 *gx, s16 *gy, s16 *gz, s16 *traw)
{
	u8 raw[14];
	int ret;

	ret = regmap_bulk_read(d->map, REG_ACCEL_XOUT_H, raw, 14);
	if (ret)
		return -EIO;

	*ax = (s16)((raw[0]  << 8) | raw[1]);
	*ay = (s16)((raw[2]  << 8) | raw[3]);
	*az = (s16)((raw[4]  << 8) | raw[5]);
	*traw = (s16)((raw[6] << 8) | raw[7]);
	*gx = (s16)((raw[8]  << 8) | raw[9]);
	*gy = (s16)((raw[10] << 8) | raw[11]);
	*gz = (s16)((raw[12] << 8) | raw[13]);
	return 0;
}

static ssize_t mpu_read(struct file *filp, char __user *buf,
			size_t count, loff_t *ppos)
{
	struct mpu_dev *d = filp->private_data;
	s16 ax, ay, az, gx, gy, gz, traw;
	char kbuf[128];
	int len, temp_mc, t_int, t_frac;

	if (*ppos > 0)
		return 0;

	if (mpu_read_all(d, &ax, &ay, &az, &gx, &gy, &gz, &traw))
		return -EIO;

	temp_mc = ((s32)traw * 1000) / 340 + 36530;
	t_int = temp_mc / 1000;
	t_frac = temp_mc % 1000;
	if (t_frac < 0)
		t_frac = -t_frac;

	len = snprintf(kbuf, sizeof(kbuf),
		       "ax=%d ay=%d az=%d gx=%d gy=%d gz=%d temp=%d.%03d\n",
		       ax, ay, az, gx, gy, gz, t_int, t_frac);
	if (len > count)
		len = count;
	if (copy_to_user(buf, kbuf, len))
		return -EFAULT;
	*ppos += len;
	return len;
}



static const struct file_operations mpu_fops = {
	.owner = THIS_MODULE,
	.open  = mpu_open,
	.read  = mpu_read,
};


static ssize_t accel_show(struct device *dev, struct device_attribute *attr,
			  char *buf)
{
	struct mpu_dev *d = dev_get_drvdata(dev);
	s16 ax, ay, az, gx, gy, gz, traw;

	if (mpu_read_all(d, &ax, &ay, &az, &gx, &gy, &gz, &traw))
		return -EIO;
	return sprintf(buf, "%d %d %d\n", ax, ay, az);
}

static ssize_t gyro_show(struct device *dev, struct device_attribute *attr,
			 char *buf)
{
	struct mpu_dev *d = dev_get_drvdata(dev);
	s16 ax, ay, az, gx, gy, gz, traw;

	if (mpu_read_all(d, &ax, &ay, &az, &gx, &gy, &gz, &traw))
		return -EIO;
	return sprintf(buf, "%d %d %d\n", gx, gy, gz);
}

static ssize_t temp_show(struct device *dev, struct device_attribute *attr,
			 char *buf)
{
	struct mpu_dev *d = dev_get_drvdata(dev);
	s16 ax, ay, az, gx, gy, gz, traw;
	int mc;

	if (mpu_read_all(d, &ax, &ay, &az, &gx, &gy, &gz, &traw))
		return -EIO;
	mc = ((s32)traw * 1000) / 340 + 36530;
	return sprintf(buf, "%d\n", mc);
}

static DEVICE_ATTR_RO(accel);
static DEVICE_ATTR_RO(gyro);
static DEVICE_ATTR_RO(temp);

static struct attribute *mpu_attrs[] = {
	&dev_attr_accel.attr,
	&dev_attr_gyro.attr,
	&dev_attr_temp.attr,
	NULL,
};
ATTRIBUTE_GROUPS(mpu);


static int mpu_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
	int ret;
	unsigned int val;
	mpu = devm_kzalloc(&client->dev, sizeof(*mpu), GFP_KERNEL);
	if (!mpu)
		return -ENOMEM;
	mpu->client = client;
		mpu->map = devm_regmap_init_i2c(client, &mpu_regmap_config);
	if (IS_ERR(mpu->map)) {
		dev_err(&client->dev, "regmap init failed: %ld\n",
			PTR_ERR(mpu->map));
		return PTR_ERR(mpu->map);
	}


		ret = regmap_read(mpu->map, REG_WHO_AM_I, &val);
	if (ret) {
		dev_err(&client->dev, "read WHO_AM_I failed: %d\n", ret);
		return ret;
	}
	dev_info(&client->dev, "WHO_AM_I = 0x%02x\n", val);
	if (val != 0x68)
		dev_warn(&client->dev, "unexpected chip id\n");


		ret = regmap_write(mpu->map, REG_PWR_MGMT_1, 0x00);
	if (ret) {
		dev_err(&client->dev, "wake up failed: %d\n", ret);
		return ret;
	}

	ret = regmap_write(mpu->map, REG_PWR_MGMT_2, 0x00);
	if (ret) {
		dev_err(&client->dev, "clear standby failed: %d\n", ret);
		return ret;
	}
	regmap_write(mpu->map, REG_ACCEL_CONFIG, 0x00);
	regmap_write(mpu->map, REG_GYRO_CONFIG, 0x00);
	msleep(50);



	ret = alloc_chrdev_region(&mpu->devid, 0, 1, DEV_NAME);
	if (ret)
		return ret;

	cdev_init(&mpu->cdev, &mpu_fops);
	mpu->cdev.owner = THIS_MODULE;
	ret = cdev_add(&mpu->cdev, mpu->devid, 1);
	if (ret)
		goto err_cdev;

	mpu->cls = class_create(THIS_MODULE, DEV_NAME);
	if (IS_ERR(mpu->cls)) {
		ret = PTR_ERR(mpu->cls);
		goto err_class;
	}

	mpu->dev = device_create_with_groups(mpu->cls, &client->dev,
					     mpu->devid, mpu, mpu_groups,
					     DEV_NAME);
	if (IS_ERR(mpu->dev)) {
		ret = PTR_ERR(mpu->dev);
		goto err_device;
	}

	dev_info(&client->dev, "probe ok, major=%d\n", MAJOR(mpu->devid));
	return 0;

err_device:
	class_destroy(mpu->cls);
err_class:
	cdev_del(&mpu->cdev);
err_cdev:
	unregister_chrdev_region(mpu->devid, 1);
	return ret;
}

static int mpu_remove(struct i2c_client *client)
{
	regmap_write(mpu->map, REG_PWR_MGMT_2, 0x3F);
	regmap_write(mpu->map, REG_PWR_MGMT_1, 0x40);
	device_destroy(mpu->cls, mpu->devid);
	class_destroy(mpu->cls);
	cdev_del(&mpu->cdev);
	unregister_chrdev_region(mpu->devid, 1);
	dev_info(&client->dev, "removed\n");
	return 0;
}

static const struct of_device_id mpu_of_match[] = {
	{ .compatible = "invensense,mpu6050" },
	{ }
};
MODULE_DEVICE_TABLE(of, mpu_of_match);

static const struct i2c_device_id mpu_id[] = {
	{ "mpu6050", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, mpu_id);

static struct i2c_driver mpu_driver = {
	.probe  = mpu_probe,
	.remove = mpu_remove,
	.driver = {
		.name = DEV_NAME,
		.of_match_table = mpu_of_match,
	},
	.id_table = mpu_id,
};
module_i2c_driver(mpu_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MPU6050 I2C accel demo");
