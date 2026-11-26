#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/module.h>
#include <linux/i2c.h>

static void scan_bus(int nr)
{
	struct i2c_adapter *adap;
	int addr, ret, found = 0;

	adap = i2c_get_adapter(nr);
	if (!adap) {
		pr_err("i2c-%d not found\n", nr);
		return;
	}
	pr_info("scanning i2c-%d (%s), func=0x%08x\n", nr, adap->name,
		i2c_get_functionality(adap));

	for (addr = 0x03; addr < 0x78; addr++) {
		ret = i2c_smbus_xfer(adap, addr, 0, I2C_SMBUS_QUICK,
				     I2C_SMBUS_WRITE, 0, NULL);
		if (ret >= 0) {
			pr_info("  i2c-%d: ACK at 0x%02x\n", nr, addr);
			found++;
		} else if (addr == 0x1a || addr == 0x39 ||
			   addr == 0x14 || addr == 0x68) {
			pr_info("  i2c-%d: 0x%02x ret=%d\n", nr, addr, ret);
		}
	}
	pr_info("i2c-%d done, %d device(s)\n", nr, found);
	i2c_put_adapter(adap);
}

static int __init i2cscan_init(void)
{
	scan_bus(0);
	scan_bus(1);
	return -ENODEV;
}

static void __exit i2cscan_exit(void)
{
}

module_init(i2cscan_init);
module_exit(i2cscan_exit);
MODULE_LICENSE("GPL");
