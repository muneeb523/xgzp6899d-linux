# xgzp6899d-linux

[![CI](https://github.com/muneeb523/xgzp6899d-linux/actions/workflows/ci.yml/badge.svg)](https://github.com/muneeb523/xgzp6899d-linux/actions/workflows/ci.yml)

Linux IIO driver for the **CFSensor XGZP6899D** calibrated differential pressure
sensor (I2C), with its device-tree binding, a Raspberry Pi test overlay, a Yocto
layer, and a simulated sensor so CI can load and test the real driver on a real
kernel without hardware. Written from the public datasheet (V3.2, 2025-08-12).

There is no driver for this sensor family in mainline Linux (`drivers/iio/pressure/`,
checked December 2026). The aim is to get this one accepted upstream.

## Status

| Step | State |
|---|---|
| Driver and binding written from the datasheet | done |
| Builds against kernel headers, `W=1` and sparse clean (CI) | passes on every push (GitHub runner, kernel 7.0, gcc 15, sparse built from source) |
| `checkpatch.pl --strict` clean (CI) | passes, driver and test module |
| Binding passes `dt-doc-validate`, example passes `dt-validate` (CI) | passes |
| Driver loaded against the simulated sensor on the runner's kernel (CI) | 29 of 29 checks pass on kernel 7.0 |
| Yocto recipe (scarthgap) | written, not yet built |
| Tested on real hardware | not yet |
| Pressure checked against a reference manometer | not yet |
| Sent to linux-iio | not yet |

## What userspace sees

| sysfs file | Meaning |
|---|---|
| `in_pressure_input` | differential pressure in kPa (P1 minus P2) |
| `in_temp_raw`, `in_temp_offset`, `in_temp_scale` | temperature in milli °C = (raw + offset) × scale |

Each read starts one conversion.

## Design notes

- **Single-shot conversions.** Write `0x01` to register `0x01`, then poll bit 5 of the
  same register (data ready) every 1 ms, giving up after 50 ms. The datasheet example
  waits a fixed 20 ms; polling returns as soon as the conversion is done.
- **Pressure is exported processed, in kPa with nano precision.** A raw + scale pair
  would print the scale with too few significant digits on the small ranges
  (2.38e-7 kPa per count on a ±500 Pa part), and userspace would lose accuracy.
- **Temperature is exact as raw / offset / scale.** The datasheet formula
  `(raw - Byte1) / 2^Shift_N + 25` maps onto IIO with offset `25·2^Shift_N - Byte1`
  and scale `1000 / 2^Shift_N`. Byte1 and Shift_N are factory values in registers
  `0x20` and `0x21`, read once at probe.
- **Registers are read one at a time.** Auto-increment is not documented.
- **The address register (`0x00`) is checked against the bus address.** A mismatch is
  logged, not fatal: CFSensor sells custom-address variants.
- **Current kernel idioms.** `guard(mutex)` scoped locking, `devm_mutex_init`,
  `devm_regulator_get_enable`, `dev_err_probe`, `read_poll_timeout`, and properties read
  through the `device_property_*` API, so the driver works with device tree, ACPI or a
  software node.
- **Open question, full-scale mapping on bidirectional parts.** The datasheet writes
  `P = raw / 2^21 × (PMAX − PMIN)`. For the −500…+500 Pa variant, another source
  gives `raw / 2^21 × 500`, i.e. 2^21 counts equal the largest magnitude of the range,
  not the span: a factor of 2. Positive-only and negative-only parts give the same
  result either way. The driver uses the largest magnitude. **This must be confirmed
  with a reference manometer before submission.**

## Testing without hardware: the simulated sensor

`tests/xgzp6899d-sim.c` is a test-only kernel module: an emulated I2C adapter with one
simulated XGZP6899D on it, following the datasheet's register map. It creates the
I2C client with a software node that carries the same properties a device tree would,
so the real driver binds to it exactly as it would on a board.

`tests/run-sim-test.sh` loads both and checks what userspace sees:

- pressure for 8 raw values (zero, ±2^20, full scale, ±1 count, the 24-bit extremes)
  and for two ranges (−500…+500 Pa, 0…40 kPa), each worked out by hand from the
  datasheet formula;
- temperature raw, offset and scale, with positive and negative factory coefficients;
- one conversion per read, a time-out when data-ready never sets, and recovery after;
- probe failures with a clear log line for a missing range, an inverted range, a range
  too large, and implausible factory coefficients;
- unbinding and rebinding the driver.

```sh
sudo apt install linux-headers-$(uname -r)
make && make sim
sudo sh tests/run-sim-test.sh
```

CI runs this on every push, on the GitHub runner's own kernel.

## Try it on a Raspberry Pi

Wiring: sensor pin 6 (VDD) to 3.3 V (header pin 1), pin 2 (GND) to header pin 6,
pin 4 (SDA) to header pin 3, pin 3 (SCL) to header pin 5. Set `pmin`/`pmax` in
`dts/xgzp6899d-rpi-overlay.dts` to the range printed on your part.

```sh
sudo apt install device-tree-compiler linux-headers-rpi-v8   # headers for your Pi's kernel
sudo raspi-config nonint do_i2c 0                            # enable I2C1
i2cdetect -y 1                                               # the sensor answers at 58

make && make dtbo
sudo dtoverlay dts/xgzp6899d-rpi.dtbo                        # add the node at runtime
sudo insmod xgzp6899d.ko
dmesg | tail

d=$(dirname "$(grep -l xgzp6899d /sys/bus/iio/devices/iio:device*/name)")
cat "$d/in_pressure_input"
echo "($(cat $d/in_temp_raw) + $(cat $d/in_temp_offset)) * $(cat $d/in_temp_scale) / 1000" | bc -l
```

### Checking the pressure against a reference

A U-tube water manometer is enough for the small ranges: 1 mm of water = 9.81 Pa.
Record, for each point, the manometer reading and `in_pressure_input`:

1. Both ports open: zero offset.
2. Five points across the positive range, five across the negative range.
3. The same points again on the way back (hysteresis).

Put the table in `test-results/` with the part number and date.

## Build in Yocto

`meta-cfsensor/` holds a module recipe (scarthgap). A build check for QEMU:

```sh
pip install kas
kas build kas/qemuarm64.yml
```

## Road to mainline

1. Confirm the full-scale mapping on a bidirectional part and a positive-only part.
2. Patch series against the IIO tree:
   - `dt-bindings: vendor-prefixes: add CFSensor`
   - `dt-bindings: iio: pressure: add cfsensor,xgzp6899d`
   - `iio: pressure: add CFSensor XGZP6899D driver` (+ Kconfig, Makefile, MAINTAINERS)
3. `checkpatch.pl --strict` and `make dt_binding_check` clean.
4. Send with `git send-email` to the addresses from `scripts/get_maintainer.pl`.

## License

GPL-2.0-only (driver), GPL-2.0-only OR BSD-2-Clause (binding).
