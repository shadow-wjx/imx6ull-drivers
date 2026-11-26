#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/module.h>
#include <linux/i2c.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/uaccess.h>
#include <linux/delay.h>
#include <linux/slab.h>

#define DEV_NAME "mpu6050"

#define REG_WHO_AM_I     0x75
#define REG_PWR_MGMT_1   0x6B
#define REG_ACCEL_XOUT_H 0x3B

struct mpu_dev {
	dev_t devid;
	struct cdev cdev;
	struct class *cls;
	struct device *dev;
	struct i2c_client *client;
};

static struct mpu_dev *mpu;

static int mpu_open(struct inode *inode, struct file *filp)
{
	filp->private_data = mpu;
	return 0;
}

static ssize_t mpu_read(struct file *filp, char __user *buf,
			size_t count, loff_t *ppos)
{
	struct mpu_dev *d = filp->private_data;
	u8 raw[6];
	s16 ax, ay, az;
	char kbuf[64];
	int len;

	if (*ppos > 0)
		return 0;

	if (i2c_smbus_read_i2c_block_data(d->client, REG_ACCEL_XOUT_H,
					  6, raw) != 6) {
		pr_err("read accel failed\n");
		return -EIO;
	}

	ax = (s16)((raw[0] << 8) | raw[1]);
	ay = (s16)((raw[2] << 8) | raw[3]);
	az = (s16)((raw[4] << 8) | raw[5]);

	len = snprintf(kbuf, sizeof(kbuf), "ax=%d ay=%d az=%d\n", ax, ay, az);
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

static int mpu_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
	int ret;

	mpu = devm_kzalloc(&client->dev, sizeof(*mpu), GFP_KERNEL);
	if (!mpu)
		return -ENOMEM;
	mpu->client = client;

	ret = i2c_smbus_read_byte_data(client, REG_WHO_AM_I);
	if (ret < 0) {
		dev_err(&client->dev, "read WHO_AM_I failed: %d\n", ret);
		return ret;
	}
	dev_info(&client->dev, "WHO_AM_I = 0x%02x\n", ret);
	if (ret != 0x68)
		dev_warn(&client->dev, "unexpected chip id\n");

	ret = i2c_smbus_write_byte_data(client, REG_PWR_MGMT_1, 0x00);
	if (ret < 0) {
		dev_err(&client->dev, "wake up failed: %d\n", ret);
		return ret;
	}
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

	mpu->dev = device_create(mpu->cls, &client->dev, mpu->devid,
				 NULL, DEV_NAME);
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
