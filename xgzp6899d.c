// SPDX-License-Identifier: GPL-2.0-only
/*
 * CFSensor XGZP6899D calibrated differential pressure sensor, I2C interface
 *
 * Copyright (C) 2026 Muneeb ur Rehman
 *
 * Datasheet: XGZP6899D_DataSheet_EN_V3.2 (2025-08-12), https://www.cfsensor.com
 *
 * One start command gives one pressure and one temperature conversion.
 * 7-bit I2C address 0x58 (factory default).
 */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/cleanup.h>
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/iio/iio.h>
#include <linux/iopoll.h>
#include <linux/kernel.h>
#include <linux/math64.h>
#include <linux/minmax.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>

#define XGZP6899D_REG_ADDR              0x00    /* reads back the I2C address */
#define XGZP6899D_REG_CTRL              0x01
#define XGZP6899D_REG_DATA              0x04    /* 0x04..0x06 pressure, 0x07..0x08 temperature */
#define XGZP6899D_REG_TCOEF1            0x20
#define XGZP6899D_REG_TCOEF2            0x21

#define XGZP6899D_CTRL_START            0x01
#define XGZP6899D_CTRL_DATA_READY       BIT(5)

#define XGZP6899D_TCOEF1_SIGN           BIT(7)
#define XGZP6899D_TCOEF1_EXP            GENMASK(6, 0)

/* 2^21 counts correspond to the full-scale pressure */
#define XGZP6899D_PRESS_FS_SHIFT        21
/* The widest range in the datasheet is 700 kPa; this keeps the maths in s64 */
#define XGZP6899D_MAX_FS_PA             1000000

/*
 * The datasheet example waits a fixed 20 ms after the start command.
 * Polling the data-ready bit returns as soon as the conversion is done.
 */
#define XGZP6899D_POLL_US               1000
#define XGZP6899D_TIMEOUT_US            50000

struct xgzp6899d_data {
	struct i2c_client *client;
	/* Serialises a start command with the read of its result */
	struct mutex lock;
	u32 fs_pa;                      /* pressure at 2^21 counts, in Pa */
	int temp_offset;                /* in raw counts */
	unsigned int temp_shift;        /* Shift_N in the datasheet */
};

static int xgzp6899d_measure(struct xgzp6899d_data *data, s32 *press, s16 *temp)
{
	struct i2c_client *client = data->client;
	u8 buf[5];
	int ret, val, i;

	guard(mutex)(&data->lock);

	ret = i2c_smbus_write_byte_data(client, XGZP6899D_REG_CTRL,
					XGZP6899D_CTRL_START);
	if (ret)
		return ret;

	/* Data-ready goes high when the result is available */
	ret = read_poll_timeout(i2c_smbus_read_byte_data, val,
				val < 0 || (val & XGZP6899D_CTRL_DATA_READY),
				XGZP6899D_POLL_US, XGZP6899D_TIMEOUT_US, true,
				client, XGZP6899D_REG_CTRL);
	if (ret)
		return ret;
	if (val < 0)
		return val;

	/* Register auto-increment is not documented: read one at a time */
	for (i = 0; i < ARRAY_SIZE(buf); i++) {
		ret = i2c_smbus_read_byte_data(client, XGZP6899D_REG_DATA + i);
		if (ret < 0)
			return ret;
		buf[i] = ret;
	}

	*press = sign_extend32(buf[0] << 16 | buf[1] << 8 | buf[2], 23);
	*temp = (s16)(buf[3] << 8 | buf[4]);

	return 0;
}

static int xgzp6899d_read_raw(struct iio_dev *indio_dev,
			      struct iio_chan_spec const *chan,
			      int *val, int *val2, long mask)
{
	struct xgzp6899d_data *data = iio_priv(indio_dev);
	s32 press, rem;
	s16 temp;
	s64 tmp;
	int ret;

	switch (mask) {
	case IIO_CHAN_INFO_RAW:
	case IIO_CHAN_INFO_PROCESSED:
		ret = xgzp6899d_measure(data, &press, &temp);
		if (ret)
			return ret;

		if (chan->type == IIO_TEMP) {
			*val = temp;
			return IIO_VAL_INT;
		}

		/*
		 * kPa = raw / 2^21 * fs_pa / 1000, computed in nano-kPa.
		 * A raw + scale pair would print the scale with too few
		 * significant digits on the small ranges: 2.38e-7 kPa per
		 * count on a +/-500 Pa part.
		 */
		tmp = div_s64((s64)press * data->fs_pa * 1000000,
			      1 << XGZP6899D_PRESS_FS_SHIFT);
		*val = div_s64_rem(tmp, 1000000000, &rem);
		*val2 = rem;
		return IIO_VAL_INT_PLUS_NANO;

	case IIO_CHAN_INFO_SCALE:
		/* milli-degree Celsius per count: 1000 / 2^Shift_N */
		*val = 1000;
		*val2 = data->temp_shift;
		return IIO_VAL_FRACTIONAL_LOG2;

	case IIO_CHAN_INFO_OFFSET:
		*val = data->temp_offset;
		return IIO_VAL_INT;

	default:
		return -EINVAL;
	}
}

static const struct iio_chan_spec xgzp6899d_channels[] = {
	{
		.type = IIO_PRESSURE,
		.info_mask_separate = BIT(IIO_CHAN_INFO_PROCESSED),
	},
	{
		.type = IIO_TEMP,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) |
				      BIT(IIO_CHAN_INFO_OFFSET) |
				      BIT(IIO_CHAN_INFO_SCALE),
	},
};

static const struct iio_info xgzp6899d_info = {
	.read_raw = xgzp6899d_read_raw,
};

/*
 * Temperature in degree Celsius = (raw - Byte1) / 2^Shift_N + 25, where
 * Byte1 = +/-2^exp comes from register 0x20 (bit 7 sign, bits 6:0 exponent)
 * and Shift_N = register 0x21 / 10 (integer division). Both are factory
 * values, read once.
 */
static int xgzp6899d_read_temp_coeffs(struct xgzp6899d_data *data)
{
	struct device *dev = &data->client->dev;
	unsigned int exp;
	int c1, c2, byte1;

	c1 = i2c_smbus_read_byte_data(data->client, XGZP6899D_REG_TCOEF1);
	if (c1 < 0)
		return c1;

	c2 = i2c_smbus_read_byte_data(data->client, XGZP6899D_REG_TCOEF2);
	if (c2 < 0)
		return c2;

	exp = FIELD_GET(XGZP6899D_TCOEF1_EXP, c1);
	data->temp_shift = c2 / 10;

	if (exp > 24 || data->temp_shift > 24)
		return dev_err_probe(dev, -EINVAL,
				     "implausible temperature coefficients 0x%02x 0x%02x\n",
				     c1, c2);

	byte1 = 1 << exp;
	if (c1 & XGZP6899D_TCOEF1_SIGN)
		byte1 = -byte1;

	data->temp_offset = 25 * (1 << data->temp_shift) - byte1;

	return 0;
}

static int xgzp6899d_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct xgzp6899d_data *data;
	struct iio_dev *indio_dev;
	s32 pmin, pmax;
	u32 prop;
	int ret;

	if (!i2c_check_functionality(client->adapter,
				     I2C_FUNC_SMBUS_BYTE_DATA))
		return -EOPNOTSUPP;

	indio_dev = devm_iio_device_alloc(dev, sizeof(*data));
	if (!indio_dev)
		return -ENOMEM;

	data = iio_priv(indio_dev);
	data->client = client;

	ret = devm_mutex_init(dev, &data->lock);
	if (ret)
		return ret;

	ret = device_property_read_u32(dev, "cfsensor,pmin-pascal", &prop);
	if (ret)
		return dev_err_probe(dev, ret, "cfsensor,pmin-pascal missing\n");
	pmin = (s32)prop;

	ret = device_property_read_u32(dev, "cfsensor,pmax-pascal", &prop);
	if (ret)
		return dev_err_probe(dev, ret, "cfsensor,pmax-pascal missing\n");
	pmax = (s32)prop;

	if (pmin >= pmax)
		return dev_err_probe(dev, -EINVAL,
				     "pmin %d Pa is not below pmax %d Pa\n",
				     pmin, pmax);

	/*
	 * The datasheet writes the transfer function as
	 * raw / 2^21 * (PMAX - PMIN). For a bidirectional part another
	 * source gives raw / 2^21 * 500 for the -500..+500 Pa variant, i.e.
	 * 2^21 counts equal the largest magnitude of the range, not the span.
	 * Positive-only and negative-only parts give the same result either
	 * way. This driver uses the largest magnitude.
	 * TODO: confirm against a reference manometer before submission.
	 */
	data->fs_pa = max(abs(pmin), abs(pmax));
	if (data->fs_pa > XGZP6899D_MAX_FS_PA)
		return dev_err_probe(dev, -EINVAL,
				     "range above %d Pa not supported\n",
				     XGZP6899D_MAX_FS_PA);

	ret = devm_regulator_get_enable(dev, "vdd");
	if (ret)
		return dev_err_probe(dev, ret, "failed to enable vdd supply\n");

	/* The datasheet gives no start-up time */
	fsleep(10000);

	ret = i2c_smbus_read_byte_data(client, XGZP6899D_REG_ADDR);
	if (ret < 0)
		return dev_err_probe(dev, ret, "no response from sensor\n");
	if (ret != client->addr)
		dev_info(dev, "address register reads 0x%02x, expected 0x%02x\n",
			 ret, client->addr);

	ret = xgzp6899d_read_temp_coeffs(data);
	if (ret)
		return ret;

	indio_dev->name = "xgzp6899d";
	indio_dev->info = &xgzp6899d_info;
	indio_dev->modes = INDIO_DIRECT_MODE;
	indio_dev->channels = xgzp6899d_channels;
	indio_dev->num_channels = ARRAY_SIZE(xgzp6899d_channels);

	return devm_iio_device_register(dev, indio_dev);
}

static const struct of_device_id xgzp6899d_of_match[] = {
	{ .compatible = "cfsensor,xgzp6899d" },
	{ }
};
MODULE_DEVICE_TABLE(of, xgzp6899d_of_match);

static const struct i2c_device_id xgzp6899d_id[] = {
	{ "xgzp6899d" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, xgzp6899d_id);

static struct i2c_driver xgzp6899d_driver = {
	.driver = {
		.name = "xgzp6899d",
		.of_match_table = xgzp6899d_of_match,
	},
	.probe = xgzp6899d_probe,
	.id_table = xgzp6899d_id,
};
module_i2c_driver(xgzp6899d_driver);

MODULE_AUTHOR("Muneeb ur Rehman");
MODULE_DESCRIPTION("CFSensor XGZP6899D differential pressure sensor driver");
MODULE_LICENSE("GPL");
