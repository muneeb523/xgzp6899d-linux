# SPDX-License-Identifier: GPL-2.0-only
#
# Out-of-tree build of the xgzp6899d IIO driver.
#   make              build against the running kernel
#   make KERNEL_SRC=/path/to/kernel/build
#   make dtbo         build the Raspberry Pi test overlay
#   make sim          build the simulated-sensor test module (tests/)
# Inside Yocto, module.bbclass passes KERNEL_SRC.

ifneq ($(KERNELRELEASE),)

obj-m := xgzp6899d.o

else

KERNEL_SRC ?= /lib/modules/$(shell uname -r)/build

all modules:
	$(MAKE) -C $(KERNEL_SRC) M=$(CURDIR) modules

modules_install:
	$(MAKE) -C $(KERNEL_SRC) M=$(CURDIR) modules_install

clean:
	$(MAKE) -C $(KERNEL_SRC) M=$(CURDIR) clean
	$(MAKE) -C tests KERNEL_SRC=$(KERNEL_SRC) clean
	rm -f dts/*.dtbo

sim:
	$(MAKE) -C tests KERNEL_SRC=$(KERNEL_SRC)

dtbo:
	dtc -@ -I dts -O dtb -o dts/xgzp6899d-rpi.dtbo dts/xgzp6899d-rpi-overlay.dts

.PHONY: all modules modules_install clean dtbo sim

endif
