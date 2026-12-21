# SPDX-License-Identifier: GPL-2.0-only
#
# Test fixture: emulated I2C adapter with a simulated XGZP6899D.
#   make -C tests              build against the running kernel

ifneq ($(KERNELRELEASE),)

obj-m := xgzp6899d-sim.o

else

KERNEL_SRC ?= /lib/modules/$(shell uname -r)/build

all modules:
	$(MAKE) -C $(KERNEL_SRC) M=$(CURDIR) modules

clean:
	$(MAKE) -C $(KERNEL_SRC) M=$(CURDIR) clean

.PHONY: all modules clean

endif
