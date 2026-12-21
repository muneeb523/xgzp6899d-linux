// SPDX-License-Identifier: GPL-2.0-only
/*
 * Test fixture, not a driver: an emulated I2C adapter with one simulated
 * XGZP6899D on it, so the real driver can be loaded and exercised on any
 * kernel without hardware (CI runs it on a GitHub runner).
 *
 * Register model, from the datasheet:
 *   0x00        reads back the I2C address
 *   0x01        write 0x01 to start a conversion; bit 5 = data ready. Here
 *               the bit sets on the second read after the start, so the
 *               driver's poll loop is exercised.
 *   0x04..0x06  24-bit pressure, two's complement, MSB first
 *   0x07..0x08  16-bit temperature, two's complement, MSB first
 *   0x20, 0x21  factory temperature coefficients
 *
 * The client is created with a software node carrying the same properties
 * a device tree would give (cfsensor,pmin-pascal / cfsensor,pmax-pascal).
 *
 * Copyright (C) 2026 Muneeb ur Rehman
 */

#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/property.h>

#define SIM_ADDR		0x58
#define SIM_REG_ADDR		0x00
#define SIM_REG_CTRL		0x01
#define SIM_REG_DATA		0x04
#define SIM_REG_TCOEF1		0x20
#define SIM_REG_TCOEF2		0x21
#define SIM_CTRL_START		0x01
#define SIM_CTRL_DATA_READY	0x20

/* Writable at run time: results of the next conversion and fault injection */
static int pressure_raw = 0x100000;
module_param(pressure_raw, int, 0644);
MODULE_PARM_DESC(pressure_raw, "24-bit pressure result of the next conversion");

static int temp_raw = 0x0c00;
module_param(temp_raw, int, 0644);
MODULE_PARM_DESC(temp_raw, "16-bit temperature result of the next conversion");

static bool never_ready;
module_param(never_ready, bool, 0644);
MODULE_PARM_DESC(never_ready, "1 = data-ready never sets, the driver must time out");

static unsigned int conversions;
module_param(conversions, uint, 0444);
MODULE_PARM_DESC(conversions, "number of conversions started so far");

/* Load time only: what the driver reads at probe */
static int tcoef1 = 0x0a;
module_param(tcoef1, int, 0444);
MODULE_PARM_DESC(tcoef1, "register 0x20: bit 7 sign, bits 6:0 exponent");

static int tcoef2 = 80;
module_param(tcoef2, int, 0444);
MODULE_PARM_DESC(tcoef2, "register 0x21: 10 x Shift_N");

static int pmin = -500;
module_param(pmin, int, 0444);
MODULE_PARM_DESC(pmin, "cfsensor,pmin-pascal given to the driver");

static int pmax = 500;
module_param(pmax, int, 0444);
MODULE_PARM_DESC(pmax, "cfsensor,pmax-pascal given to the driver");

static bool no_range;
module_param(no_range, bool, 0444);
MODULE_PARM_DESC(no_range, "1 = leave out the range properties, probe must fail");

/* Accessed only from smbus_xfer, which the I2C core serialises per adapter */
static u8 sim_regs[256];
static bool sim_busy;
static unsigned int sim_busy_reads;

static void sim_start_conversion(void)
{
	sim_regs[SIM_REG_CTRL] = SIM_CTRL_START;
	sim_busy = true;
	sim_busy_reads = 0;
	conversions++;
}

static void sim_finish_conversion(void)
{
	u32 p = (u32)READ_ONCE(pressure_raw) & 0xffffff;
	u16 t = (u16)READ_ONCE(temp_raw);

	sim_regs[SIM_REG_DATA + 0] = p >> 16;
	sim_regs[SIM_REG_DATA + 1] = p >> 8;
	sim_regs[SIM_REG_DATA + 2] = p;
	sim_regs[SIM_REG_DATA + 3] = t >> 8;
	sim_regs[SIM_REG_DATA + 4] = t;
	sim_regs[SIM_REG_CTRL] = SIM_CTRL_DATA_READY;
	sim_busy = false;
}

static int sim_smbus_xfer(struct i2c_adapter *adap, u16 addr,
			  unsigned short flags, char read_write, u8 command,
			  int size, union i2c_smbus_data *data)
{
	if (addr != SIM_ADDR)
		return -ENXIO;
	if (size != I2C_SMBUS_BYTE_DATA)
		return -EOPNOTSUPP;

	if (read_write == I2C_SMBUS_WRITE) {
		sim_regs[command] = data->byte;
		if (command == SIM_REG_CTRL && (data->byte & SIM_CTRL_START))
			sim_start_conversion();
		return 0;
	}

	if (command == SIM_REG_CTRL && sim_busy && !READ_ONCE(never_ready) &&
	    ++sim_busy_reads >= 2)
		sim_finish_conversion();

	data->byte = sim_regs[command];
	return 0;
}

static u32 sim_functionality(struct i2c_adapter *adap)
{
	return I2C_FUNC_SMBUS_BYTE_DATA;
}

static const struct i2c_algorithm sim_algo = {
	.smbus_xfer = sim_smbus_xfer,
	.functionality = sim_functionality,
};

static struct i2c_adapter sim_adapter = {
	.owner = THIS_MODULE,
	.algo = &sim_algo,
	.name = "xgzp6899d-sim",
};

/* Two properties and the terminating empty entry */
static struct property_entry sim_props[3];

static const struct software_node sim_swnode = {
	.properties = sim_props,
};

static struct i2c_client *sim_client;

static int __init sim_init(void)
{
	struct i2c_board_info info = {
		I2C_BOARD_INFO("xgzp6899d", SIM_ADDR),
		.swnode = &sim_swnode,
	};
	int ret;

	sim_regs[SIM_REG_ADDR] = SIM_ADDR;
	sim_regs[SIM_REG_TCOEF1] = tcoef1;
	sim_regs[SIM_REG_TCOEF2] = tcoef2;

	if (!no_range) {
		sim_props[0] = PROPERTY_ENTRY_U32("cfsensor,pmin-pascal", (u32)pmin);
		sim_props[1] = PROPERTY_ENTRY_U32("cfsensor,pmax-pascal", (u32)pmax);
	}

	ret = i2c_add_adapter(&sim_adapter);
	if (ret)
		return ret;

	sim_client = i2c_new_client_device(&sim_adapter, &info);
	if (IS_ERR(sim_client)) {
		i2c_del_adapter(&sim_adapter);
		return PTR_ERR(sim_client);
	}

	return 0;
}

static void __exit sim_exit(void)
{
	i2c_unregister_device(sim_client);
	i2c_del_adapter(&sim_adapter);
}

module_init(sim_init);
module_exit(sim_exit);

MODULE_AUTHOR("Muneeb ur Rehman");
MODULE_DESCRIPTION("Simulated XGZP6899D on an emulated I2C adapter (test fixture)");
MODULE_LICENSE("GPL");
