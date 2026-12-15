# Модуль ядра збирає Kbuild (KERNELRELEASE визначено), а програму
# lab13ctl — звичайний make з компілятором тулчейна (CC з Buildroot).
ifneq ($(KERNELRELEASE),)
obj-m := lab13_ring.o
else
KDIR ?= /lib/modules/$(shell uname -r)/build
CC ?= cc
CFLAGS ?= -O2
override CFLAGS += -Wall -Wextra

all: modules lab13ctl

modules:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules

lab13ctl: lab13ctl.c lab13_ioctl.h
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ lab13ctl.c

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
	rm -f lab13ctl

.PHONY: all modules clean
endif
