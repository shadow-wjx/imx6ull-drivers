#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/workqueue.h>
#include <linux/delay.h>
#include <linux/module.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/uaccess.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/wait.h>
#include <linux/poll.h>
#include <linux/sched.h>
#include <linux/jiffies.h>
#include <linux/slab.h>
#include <linux/atomic.h>

#define DEV_NAME    "mykey"
#define DEBOUNCE_MS 20

struct mykey_dev {
    dev_t             devid;
    struct cdev       cdev;
    struct class     *cls;
    struct device    *dev;
    struct gpio_desc *key;
    int               irq;
    int               pressed;
    unsigned int count;      /* 新增：累计按键次数 */
	spinlock_t lock;         /* 新增：保护 pressed + count 这一对 */
    unsigned long     last_jiffies;
    atomic_t          event;
    wait_queue_head_t wq;
    struct work_struct work;      /* 新增 */
};

static struct mykey_dev *mykey;

static irqreturn_t mykey_irq(int irq, void *dev_id)
{
	struct mykey_dev *d = dev_id;
	unsigned long now = jiffies;

	if (time_before(now, d->last_jiffies + msecs_to_jiffies(DEBOUNCE_MS)))
		return IRQ_HANDLED;
	d->last_jiffies = now;

	spin_lock(&d->lock);
	d->pressed = gpiod_get_value(d->key);
	d->count++;
	spin_unlock(&d->lock);

	schedule_work(&d->work);       /* 丢给下半部，立刻返回 */
	return IRQ_HANDLED;
}


static void mykey_work_handler(struct work_struct *work)
{
	struct mykey_dev *d = container_of(work, struct mykey_dev, work);
	int pressed;
	unsigned int total;
	unsigned long flags;

	msleep(10);        /* 关键：下半部可以睡眠。这行放中断里会 BUG */

	spin_lock_irqsave(&d->lock, flags);
	pressed = d->pressed;
	total   = d->count;
	spin_unlock_irqrestore(&d->lock, flags);

	pr_info("work: %s (total %u)\n", pressed ? "pressed" : "released", total);
	atomic_set(&d->event, 1);
	wake_up_interruptible(&d->wq);
}



static int mykey_open(struct inode *inode, struct file *filp)
{
    filp->private_data = mykey;
    return 0;
}

static ssize_t mykey_read(struct file *filp, char __user *buf,
			  size_t count, loff_t *ppos)
{
	struct mykey_dev *d = filp->private_data;
	char kbuf[48];
	int len, pressed;
	unsigned int total;
	unsigned long flags;

	if (filp->f_flags & O_NONBLOCK) {
		if (!atomic_read(&d->event))
			return -EAGAIN;
	} else {
		if (wait_event_interruptible(d->wq, atomic_read(&d->event)))
			return -ERESTARTSYS;
	}
	atomic_set(&d->event, 0);

	spin_lock_irqsave(&d->lock, flags);
	pressed = d->pressed;
	total   = d->count;
	spin_unlock_irqrestore(&d->lock, flags);

	len = snprintf(kbuf, sizeof(kbuf), "key %s, total %u\n",
		       pressed ? "pressed" : "released", total);
	if (len > count)
		len = count;
	if (copy_to_user(buf, kbuf, len))
		return -EFAULT;
	return len;
}

static ssize_t mykey_write(struct file *filp, const char __user *buf,
			   size_t count, loff_t *ppos)
{
	struct mykey_dev *d = filp->private_data;
	char kbuf[16];
	unsigned long flags;

	if (count == 0)
		return 0;
	if (count > sizeof(kbuf) - 1)
		return -EINVAL;
	if (copy_from_user(kbuf, buf, count))
		return -EFAULT;
	kbuf[count] = '\0';
	if (kbuf[count - 1] == '\n')
		kbuf[count - 1] = '\0';

	if (!strcmp(kbuf, "reset")) {
		spin_lock_irqsave(&d->lock, flags);
		d->count = 0;
		spin_unlock_irqrestore(&d->lock, flags);
		pr_info("count reset\n");
	} else {
		pr_info("unknown cmd: \"%s\"\n", kbuf);
		return -EINVAL;
	}
	return count;
}



static unsigned int mykey_poll(struct file *filp, poll_table *wait)
{
    struct mykey_dev *d = filp->private_data;
    unsigned int mask = 0;

    poll_wait(filp, &d->wq, wait);

    if (atomic_read(&d->event))
        mask |= POLLIN | POLLRDNORM;

    return mask;
}

static const struct file_operations mykey_fops = {
	.owner   = THIS_MODULE,
	.open    = mykey_open,
	.read    = mykey_read,
	.write   = mykey_write,
	.poll    = mykey_poll,
};


static int mykey_probe(struct platform_device *pdev)
{
    int ret;

    mykey = devm_kzalloc(&pdev->dev, sizeof(*mykey), GFP_KERNEL);
    if (!mykey)
        return -ENOMEM;

    mykey->key = devm_gpiod_get(&pdev->dev, "key", GPIOD_IN);
    if (IS_ERR(mykey->key)) {
        dev_err(&pdev->dev, "get key gpio failed: %ld\n",
                PTR_ERR(mykey->key));
        return PTR_ERR(mykey->key);
    }

    mykey->irq = gpiod_to_irq(mykey->key);
    if (mykey->irq < 0) {
        dev_err(&pdev->dev, "gpiod_to_irq failed: %d\n", mykey->irq);
        return mykey->irq;
    }

    atomic_set(&mykey->event, 0);
    init_waitqueue_head(&mykey->wq);
    INIT_WORK(&mykey->work, mykey_work_handler);
    spin_lock_init(&mykey->lock); 

    ret = devm_request_irq(&pdev->dev, mykey->irq, mykey_irq,
                           IRQF_TRIGGER_FALLING | IRQF_TRIGGER_RISING,
                           DEV_NAME, mykey);
    if (ret) {
        dev_err(&pdev->dev, "request_irq %d failed: %d\n",
                mykey->irq, ret);
        return ret;
    }

    ret = alloc_chrdev_region(&mykey->devid, 0, 1, DEV_NAME);
    if (ret)
        return ret;

    cdev_init(&mykey->cdev, &mykey_fops);
    mykey->cdev.owner = THIS_MODULE;
    ret = cdev_add(&mykey->cdev, mykey->devid, 1);
    if (ret)
        goto err_cdev;

    mykey->cls = class_create(THIS_MODULE, DEV_NAME);
    if (IS_ERR(mykey->cls)) {
        ret = PTR_ERR(mykey->cls);
        goto err_class;
    }

    mykey->dev = device_create(mykey->cls, &pdev->dev, mykey->devid,
                               NULL, DEV_NAME);
    if (IS_ERR(mykey->dev)) {
        ret = PTR_ERR(mykey->dev);
        goto err_device;
    }

    dev_info(&pdev->dev, "probe ok, irq=%d major=%d\n",
             mykey->irq, MAJOR(mykey->devid));
    return 0;

err_device:
    class_destroy(mykey->cls);
err_class:
    cdev_del(&mykey->cdev);
err_cdev:
    unregister_chrdev_region(mykey->devid, 1);
    return ret;
}

static int mykey_remove(struct platform_device *pdev)
{
    cancel_work_sync(&mykey->work);    /* 等下半部跑完，再拆资源 */
    device_destroy(mykey->cls, mykey->devid);
    class_destroy(mykey->cls);
    cdev_del(&mykey->cdev);
    unregister_chrdev_region(mykey->devid, 1);
    dev_info(&pdev->dev, "removed\n");
    return 0;
}
static const struct of_device_id mykey_of_match[] = {
    { .compatible = "embedfire,mykey" },
    { }
};
MODULE_DEVICE_TABLE(of, mykey_of_match);

static struct platform_driver mykey_driver = {
    .probe  = mykey_probe,
    .remove = mykey_remove,
    .driver = {
        .name           = "mykey",
        .of_match_table = mykey_of_match,
    },
};
module_platform_driver(mykey_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("GPIO key interrupt demo driver");