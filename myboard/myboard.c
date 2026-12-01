#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/math64.h>

#include <linux/ktime.h>
#include <linux/hrtimer.h>
#include <linux/ioctl.h>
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
#include <linux/workqueue.h>
#include <linux/input.h>

#define DEV_NAME    "myboard"
#define DEBOUNCE_MS 20
#define LONG_PRESS_MS 1000
#define DOUBLE_CLICK_MS 300


static const unsigned int myboard_keys[] = {
	KEY_PROG1,   /* 短按 */
	KEY_PROG2,   /* 长按 */
	KEY_PROG3,   /* 双击 */
};


#define MYBOARD_MAGIC 'k'

struct myboard_status {
	int led;
	int pressed;
	unsigned int count;
};

#define MYBOARD_GET_STATUS _IOR(MYBOARD_MAGIC, 0, struct myboard_status)
#define MYBOARD_SET_LED    _IOW(MYBOARD_MAGIC, 1, int)
#define MYBOARD_RESET      _IO(MYBOARD_MAGIC, 2)

struct myboard_dev {
	dev_t devid;
	struct cdev cdev;
	struct class *cls;
	struct device *dev;
	struct input_dev *input;

	struct gpio_desc *led;
	struct gpio_desc *key;
	struct delayed_work long_press_work;   /* 新增 */
	struct delayed_work click_work;        /* 新增：双击窗口 */
	int long_pressed;                      /* 新增：这次按键是否已判为长按 */
	int click_pending;                     /* 新增：有一次短按在等第二次 */
	unsigned int long_press_ms;      /* 新增 */
	unsigned int double_click_ms;    /* 新增 */
	struct hrtimer pwm_timer;
	s64 period_ns;
	s64 duty_ns;
	s64 step_ns;
	int pwm_state;
	unsigned int pwm_tick;
	unsigned int breathe_on;

	int irq;
	struct tasklet_struct tlet;
	u64 irq_time, tlet_sum, thread_sum;
	u32 tlet_cnt, thread_cnt;
	spinlock_t lock;
	int pressed;
	unsigned int count;
	unsigned long last_jiffies;
	atomic_t event;
	wait_queue_head_t wq;
};

static struct myboard_dev *board;
static void myboard_breathe_start(struct myboard_dev *d);
static void myboard_breathe_stop(struct myboard_dev *d);

static int myboard_open(struct inode *inode, struct file *filp)
{
	filp->private_data = board;
	return 0;
}

static ssize_t myboard_read(struct file *filp, char __user *buf,
			    size_t count, loff_t *ppos)
{
	struct myboard_dev *d = filp->private_data;
	char kbuf[64];
	int len, pressed, led;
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
	total = d->count;
	spin_unlock_irqrestore(&d->lock, flags);

	led = gpiod_get_value(d->led);

	len = snprintf(kbuf, sizeof(kbuf), "key %s, total %u, led %s\n",
		       pressed ? "pressed" : "released", total,
		       led ? "on" : "off");
	if (len > count)
		len = count;
	if (copy_to_user(buf, kbuf, len))
		return -EFAULT;
	return len;
}

static ssize_t myboard_write(struct file *filp, const char __user *buf,
			     size_t count, loff_t *ppos)
{
	struct myboard_dev *d = filp->private_data;
	char kbuf[32];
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

		if (d->breathe_on)
		myboard_breathe_stop(d);

	if (!strcmp(kbuf, "on")) {
		gpiod_set_value(d->led, 1);
		pr_info("led on\n");
	} else if (!strcmp(kbuf, "off")) {
		gpiod_set_value(d->led, 0);
		pr_info("led off\n");
	} else if (!strcmp(kbuf, "reset")) {
		spin_lock_irqsave(&d->lock, flags);
		d->count = 0;
		spin_unlock_irqrestore(&d->lock, flags);
		pr_info("count reset\n");
	} else {
		return -EINVAL;
	}
	return count;
}

static unsigned int myboard_poll(struct file *filp, poll_table *wait)
{
	struct myboard_dev *d = filp->private_data;
	unsigned int mask = 0;

	poll_wait(filp, &d->wq, wait);
	if (atomic_read(&d->event))
		mask |= POLLIN | POLLRDNORM;
	return mask;
}

static long myboard_ioctl(struct file *filp, unsigned int cmd,
			  unsigned long arg)
{
	struct myboard_dev *d = filp->private_data;
	struct myboard_status st;
	unsigned long flags;
	int val;

	switch (cmd) {
	case MYBOARD_GET_STATUS:
		spin_lock_irqsave(&d->lock, flags);
		st.pressed = d->pressed;
		st.count = d->count;
		spin_unlock_irqrestore(&d->lock, flags);
		st.led = gpiod_get_value(d->led);
		if (copy_to_user((void __user *)arg, &st, sizeof(st)))
			return -EFAULT;
		return 0;

		case MYBOARD_SET_LED:
		if (get_user(val, (int __user *)arg))
			return -EFAULT;
		if (d->breathe_on)
			myboard_breathe_stop(d);
		gpiod_set_value(d->led, !!val);
		return 0;


	case MYBOARD_RESET:
		spin_lock_irqsave(&d->lock, flags);
		d->count = 0;
		spin_unlock_irqrestore(&d->lock, flags);
		return 0;

	default:
		return -ENOTTY;
	}
}

static const struct file_operations myboard_fops = {
	.owner = THIS_MODULE,
	.open = myboard_open,
	.read = myboard_read,
	.write = myboard_write,
	.poll = myboard_poll,
	.unlocked_ioctl = myboard_ioctl,
};

static ssize_t count_show(struct device *dev, struct device_attribute *attr,
			  char *buf)
{
	struct myboard_dev *d = dev_get_drvdata(dev);
	unsigned int c;
	unsigned long flags;

	spin_lock_irqsave(&d->lock, flags);
	c = d->count;
	spin_unlock_irqrestore(&d->lock, flags);

	return sprintf(buf, "%u\n", c);
}
static ssize_t long_press_ms_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	struct myboard_dev *d = dev_get_drvdata(dev);

	return sprintf(buf, "%u\n", d->long_press_ms);
}

static ssize_t long_press_ms_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct myboard_dev *d = dev_get_drvdata(dev);
	unsigned int val;
	int ret;

	ret = kstrtouint(buf, 0, &val);
	if (ret)
		return ret;
	if (val < 100 || val > 10000)
		return -EINVAL;

	d->long_press_ms = val;
	return count;
}
static DEVICE_ATTR_RW(long_press_ms);

static ssize_t double_click_ms_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct myboard_dev *d = dev_get_drvdata(dev);

	return sprintf(buf, "%u\n", d->double_click_ms);
}

static ssize_t double_click_ms_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct myboard_dev *d = dev_get_drvdata(dev);
	unsigned int val;
	int ret;

	ret = kstrtouint(buf, 0, &val);
	if (ret)
		return ret;
	if (val < 50 || val > 1000)
		return -EINVAL;

	d->double_click_ms = val;
	return count;
}
static DEVICE_ATTR_RW(double_click_ms);

static ssize_t breathe_show(struct device *dev,
			    struct device_attribute *attr, char *buf)
{
	struct myboard_dev *d = dev_get_drvdata(dev);

	return sprintf(buf, "%u\n", d->breathe_on);
}

static ssize_t breathe_store(struct device *dev,
			     struct device_attribute *attr,
			     const char *buf, size_t count)
{
	struct myboard_dev *d = dev_get_drvdata(dev);
	unsigned int val;
	int ret;

	ret = kstrtouint(buf, 0, &val);
	if (ret)
		return ret;

	if (val && !d->breathe_on)
		myboard_breathe_start(d);
	else if (!val && d->breathe_on)
		myboard_breathe_stop(d);

	return count;
}
static DEVICE_ATTR_RW(breathe);


static DEVICE_ATTR_RO(count);

static struct attribute *myboard_attrs[] = {
	&dev_attr_count.attr,
	&dev_attr_long_press_ms.attr,
	&dev_attr_double_click_ms.attr,
	&dev_attr_breathe.attr,
	NULL,
};
ATTRIBUTE_GROUPS(myboard);

static void myboard_long_press(struct work_struct *work)
{
	struct myboard_dev *d = container_of(work, struct myboard_dev,
					     long_press_work.work);

	d->long_pressed = 1;
	input_report_key(d->input, KEY_PROG2, 1);
	input_sync(d->input);
	pr_info("long press -> KEY_PROG2\n");
}

static void myboard_click_timeout(struct work_struct *work)
{
	struct myboard_dev *d = container_of(work, struct myboard_dev,
					     click_work.work);

	if (!d->click_pending)
		return;

	/* 300ms 内没有第二次，确认是单击 */
	d->click_pending = 0;
	input_report_key(d->input, KEY_PROG1, 1);
	input_report_key(d->input, KEY_PROG1, 0);
	input_sync(d->input);
	pr_info("single click -> KEY_PROG1\n");
}

static enum hrtimer_restart myboard_pwm_timer(struct hrtimer *t)
{
	struct myboard_dev *d = container_of(t, struct myboard_dev, pwm_timer);
	s64 next;

	if (!d->breathe_on)
		return HRTIMER_NORESTART;

	/* 每 4 个周期（20ms）调整一次亮度 */
	if (++d->pwm_tick >= 4) {
		d->pwm_tick = 0;
		d->duty_ns += d->step_ns;
		if (d->duty_ns >= d->period_ns) {
			d->duty_ns = d->period_ns;
			d->step_ns = -d->step_ns;
		} else if (d->duty_ns <= 0) {
			d->duty_ns = 0;
			d->step_ns = -d->step_ns;
		}
	}

	/* 边界：全灭 / 全亮，不做 0 延时切换 */
	if (d->duty_ns <= 0) {
		gpiod_set_value(d->led, 0);
		d->pwm_state = 0;
		next = d->period_ns;
	} else if (d->duty_ns >= d->period_ns) {
		gpiod_set_value(d->led, 1);
		d->pwm_state = 0;
		next = d->period_ns;
	} else if (d->pwm_state) {
		d->pwm_state = 0;
		gpiod_set_value(d->led, 0);
		next = d->period_ns - d->duty_ns;
	} else {
		d->pwm_state = 1;
		gpiod_set_value(d->led, 1);
		next = d->duty_ns;
	}

	hrtimer_forward_now(t, ns_to_ktime(next));
	return HRTIMER_RESTART;
}

static void myboard_breathe_start(struct myboard_dev *d)
{
	d->period_ns = 5000000;          /* 5ms，200Hz */
	d->duty_ns = 0;
	d->step_ns = d->period_ns / 100; /* 100 步到满，2 秒一个呼吸 */
	d->pwm_state = 0;
	d->pwm_tick = 0;
	d->breathe_on = 1;
	hrtimer_start(&d->pwm_timer, ns_to_ktime(d->period_ns),
		      HRTIMER_MODE_REL);
}

static void myboard_breathe_stop(struct myboard_dev *d)
{
	d->breathe_on = 0;
	hrtimer_cancel(&d->pwm_timer);
	gpiod_set_value(d->led, 0);
}



/* 下半部：内核线程上下文，可以睡眠 */
static irqreturn_t myboard_thread(int irq, void *dev_id)
{
	struct myboard_dev *d = dev_id;
	int pressed;
	unsigned long flags;
	u64 delta;

	delta = ktime_get_ns() - d->irq_time;
	d->thread_sum += delta;
	d->thread_cnt++;

	spin_lock_irqsave(&d->lock, flags);
	d->pressed = gpiod_get_value(d->key);
	d->count++;
	pressed = d->pressed;
	spin_unlock_irqrestore(&d->lock, flags);

	if (pressed) {
		/* 按下：只启动长按定时器，不动 LED */
		schedule_delayed_work(&d->long_press_work,
				      msecs_to_jiffies(d->long_press_ms));
		pr_info("key pressed (total %u)\n", d->count);
	} else {
		cancel_delayed_work_sync(&d->long_press_work);

		if (d->long_pressed) {
			input_report_key(d->input, KEY_PROG2, 0);
			d->long_pressed = 0;
			if (d->click_pending) {
				d->click_pending = 0;
				cancel_delayed_work_sync(&d->click_work);
				input_report_key(d->input, KEY_PROG1, 1);
				input_report_key(d->input, KEY_PROG1, 0);
			}
		} else if (d->click_pending) {
			d->click_pending = 0;
			cancel_delayed_work_sync(&d->click_work);
			input_report_key(d->input, KEY_PROG3, 1);
			input_report_key(d->input, KEY_PROG3, 0);
			pr_info("double click -> KEY_PROG3\n");
		} else {
			d->click_pending = 1;
			schedule_delayed_work(&d->click_work,
					      msecs_to_jiffies(d->double_click_ms));
		}

		input_sync(d->input);
		pr_info("key released (total %u)\n", d->count);
	}

	atomic_set(&d->event, 1);
	wake_up_interruptible(&d->wq);
	return IRQ_HANDLED;
}


static void myboard_tasklet(unsigned long data)
{
	struct myboard_dev *d = (struct myboard_dev *)data;

	d->tlet_sum += ktime_get_ns() - d->irq_time;
	d->tlet_cnt++;
}

/* 上半部：硬中断上下文，只做最轻的事 —— 去抖 + 打时间戳 */
static irqreturn_t myboard_hardirq(int irq, void *dev_id)
{
    struct myboard_dev *d = dev_id;
    unsigned long now = jiffies;

    if (time_before(now, d->last_jiffies + msecs_to_jiffies(DEBOUNCE_MS)))
        return IRQ_HANDLED;          /* 抖动，吞掉，不唤醒线程 */

    d->last_jiffies = now;
    d->irq_time = ktime_get_ns();
    tasklet_schedule(&d->tlet);      /* 保留，用于对比测量 */
    return IRQ_WAKE_THREAD;
}

static int myboard_probe(struct platform_device *pdev)
{
	int ret, i;

	board = devm_kzalloc(&pdev->dev, sizeof(*board), GFP_KERNEL);
	if (!board)
		return -ENOMEM;

	board->led = devm_gpiod_get(&pdev->dev, "led", GPIOD_OUT_LOW);
	if (IS_ERR(board->led)) {
		dev_err(&pdev->dev, "get led gpio failed\n");
		return PTR_ERR(board->led);
	}

	board->key = devm_gpiod_get(&pdev->dev, "key", GPIOD_IN);
	if (IS_ERR(board->key)) {
		dev_err(&pdev->dev, "get key gpio failed\n");
		return PTR_ERR(board->key);
	}

	board->irq = gpiod_to_irq(board->key);
	if (board->irq < 0) {
		dev_err(&pdev->dev, "gpiod_to_irq failed: %d\n", board->irq);
		return board->irq;
	}

	atomic_set(&board->event, 0);
	init_waitqueue_head(&board->wq);
	tasklet_init(&board->tlet, myboard_tasklet, (unsigned long)board);	/* 新增 */
	INIT_DELAYED_WORK(&board->long_press_work, myboard_long_press);
	INIT_DELAYED_WORK(&board->click_work, myboard_click_timeout);   /* 新增 */
	spin_lock_init(&board->lock);
	board->long_press_ms = LONG_PRESS_MS;
	board->double_click_ms = DOUBLE_CLICK_MS;
	hrtimer_init(&board->pwm_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	board->pwm_timer.function = myboard_pwm_timer;

		ret = devm_request_threaded_irq(&pdev->dev, board->irq,
					myboard_hardirq, myboard_thread,
					IRQF_TRIGGER_FALLING | IRQF_TRIGGER_RISING |
					IRQF_ONESHOT, DEV_NAME, board);

	if (ret) {
		dev_err(&pdev->dev, "request_irq %d failed: %d\n",
			board->irq, ret);
		return ret;
	}

		board->input = devm_input_allocate_device(&pdev->dev);
	if (!board->input)
		return -ENOMEM;

	board->input->name = "myboard keys";
	board->input->phys = "myboard/input0";
	board->input->dev.parent = &pdev->dev;

	for (i = 0; i < ARRAY_SIZE(myboard_keys); i++)
		input_set_capability(board->input, EV_KEY, myboard_keys[i]);

	ret = input_register_device(board->input);
	if (ret) {
		dev_err(&pdev->dev, "register input failed: %d\n", ret);
		return ret;
	}

	ret = alloc_chrdev_region(&board->devid, 0, 1, DEV_NAME);
	if (ret)
		return ret;

	cdev_init(&board->cdev, &myboard_fops);
	board->cdev.owner = THIS_MODULE;
	ret = cdev_add(&board->cdev, board->devid, 1);
	if (ret)
		goto err_cdev;

	board->cls = class_create(THIS_MODULE, DEV_NAME);
	if (IS_ERR(board->cls)) {
		ret = PTR_ERR(board->cls);
		goto err_class;
	}

		board->dev = device_create_with_groups(board->cls, &pdev->dev,
					       board->devid, board,
					       myboard_groups, DEV_NAME);
	if (IS_ERR(board->dev)) {
		ret = PTR_ERR(board->dev);
		goto err_device;
	}

	dev_info(&pdev->dev, "probe ok, irq=%d major=%d\n",
		 board->irq, MAJOR(board->devid));
	return 0;

err_device:
	class_destroy(board->cls);
err_class:
	cdev_del(&board->cdev);
err_cdev:
	unregister_chrdev_region(board->devid, 1);
	return ret;
}

static int myboard_remove(struct platform_device *pdev)
{
	devm_free_irq(&pdev->dev, board->irq, board);
	myboard_breathe_stop(board);
	cancel_delayed_work_sync(&board->long_press_work);
	cancel_delayed_work_sync(&board->click_work);        /* 新增 */
	tasklet_kill(&board->tlet);

	if (board->tlet_cnt)
		pr_info("avg tasklet %llu ns (%u times), thread %llu ns (%u times)\n",
			div_u64(board->tlet_sum, board->tlet_cnt), board->tlet_cnt,
			board->thread_cnt ? div_u64(board->thread_sum,
						    board->thread_cnt) : 0,
			board->thread_cnt);

	device_destroy(board->cls, board->devid);
	class_destroy(board->cls);
	cdev_del(&board->cdev);
	unregister_chrdev_region(board->devid, 1);
	dev_info(&pdev->dev, "removed\n");
	return 0;
}


static const struct of_device_id myboard_of_match[] = {
	{.compatible = "embedfire,myboard" },
	{ }
};

MODULE_DEVICE_TABLE(of, myboard_of_match);

static struct platform_driver myboard_driver = {
	.probe = myboard_probe,
	.remove = myboard_remove,
	.driver = {
		   .name = DEV_NAME,
		   .of_match_table = myboard_of_match,
		    },
};

module_platform_driver(myboard_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("board IO driver: led + key");
