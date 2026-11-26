#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/module.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/uaccess.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/gpio/consumer.h>
#include <linux/slab.h>
#include <linux/string.h>

#define DEV_NAME "myled"

struct myled_dev {
    dev_t             devid;
    struct cdev       cdev;
    struct class     *cls;
    struct device    *dev;
    struct gpio_desc *led;
};

static struct myled_dev *myled;

static int myled_open(struct inode *inode, struct file *filp)
{
    filp->private_data = myled;
    return 0;
}

static ssize_t myled_read(struct file *filp, char __user *buf,
                          size_t count, loff_t *ppos)
{
    struct myled_dev *d = filp->private_data;
    char kbuf[32];
    int len, val;

    /* 已经读过了，返回 0 表示 EOF，否则 cat 会无限循环 */
    if (*ppos > 0)
        return 0;

    val = gpiod_get_value(d->led);
    len = snprintf(kbuf, sizeof(kbuf), "LED is %s\n", val ? "on" : "off");

    if (len > count)
        len = count;

    if (copy_to_user(buf, kbuf, len))
        return -EFAULT;

    *ppos += len;
    return len;
}

static ssize_t myled_write(struct file *filp, const char __user *buf,
                           size_t count, loff_t *ppos)
{
    struct myled_dev *d = filp->private_data;
    char kbuf[16];

    if (count == 0)
        return 0;
    if (count > sizeof(kbuf) - 1)
        return -EINVAL;

    if (copy_from_user(kbuf, buf, count))
        return -EFAULT;
    kbuf[count] = '\0';

    /* echo 会自动补一个 '\n'，先去掉 */
    if (count > 0 && kbuf[count - 1] == '\n')
        kbuf[count - 1] = '\0';

    if (!strcmp(kbuf, "on") || !strcmp(kbuf, "1")) {
        gpiod_set_value(d->led, 1);
        pr_info("LED on\n");
    } else if (!strcmp(kbuf, "off") || !strcmp(kbuf, "0")) {
        gpiod_set_value(d->led, 0);
        pr_info("LED off\n");
    } else {
        pr_info("unknown command: \"%s\"\n", kbuf);
        return -EINVAL;
    }

    return count;
}

static const struct file_operations myled_fops = {
    .owner = THIS_MODULE,
    .open  = myled_open,
    .read  = myled_read,
    .write = myled_write,
};

static int myled_probe(struct platform_device *pdev)
{
    int ret;

    myled = devm_kzalloc(&pdev->dev, sizeof(*myled), GFP_KERNEL);
    if (!myled)
        return -ENOMEM;

    myled->led = devm_gpiod_get(&pdev->dev, "led", GPIOD_OUT_LOW);
    if (IS_ERR(myled->led)) {
        dev_err(&pdev->dev, "get led gpio failed: %ld\n", PTR_ERR(myled->led));
        return PTR_ERR(myled->led);
    }

    ret = alloc_chrdev_region(&myled->devid, 0, 1, DEV_NAME);
    if (ret)
        return ret;

    cdev_init(&myled->cdev, &myled_fops);
    myled->cdev.owner = THIS_MODULE;
    ret = cdev_add(&myled->cdev, myled->devid, 1);
    if (ret)
        goto err_cdev;

    myled->cls = class_create(THIS_MODULE, DEV_NAME);
    if (IS_ERR(myled->cls)) {
        ret = PTR_ERR(myled->cls);
        goto err_class;
    }

    myled->dev = device_create(myled->cls, &pdev->dev, myled->devid,
                               NULL, DEV_NAME);
    if (IS_ERR(myled->dev)) {
        ret = PTR_ERR(myled->dev);
        goto err_device;
    }

    dev_info(&pdev->dev, "probe ok, major=%d\n", MAJOR(myled->devid));
    return 0;

err_device:
    class_destroy(myled->cls);
err_class:
    cdev_del(&myled->cdev);
err_cdev:
    unregister_chrdev_region(myled->devid, 1);
    return ret;
}

static int myled_remove(struct platform_device *pdev)
{
    device_destroy(myled->cls, myled->devid);
    class_destroy(myled->cls);
    cdev_del(&myled->cdev);
    unregister_chrdev_region(myled->devid, 1);
    dev_info(&pdev->dev, "removed\n");
    return 0;
}

static const struct of_device_id myled_of_match[] = {
    { .compatible = "embedfire,myled" },
    { }
};
MODULE_DEVICE_TABLE(of, myled_of_match);

static struct platform_driver myled_driver = {
    .probe  = myled_probe,
    .remove = myled_remove,
    .driver = {
        .name           = "myled",
        .of_match_table = myled_of_match,
    },
};
module_platform_driver(myled_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("GPIO LED demo driver");
