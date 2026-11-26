ccflags-y += -march=armv7-a

obj-m += myboard.o
KDIR := /home/ubuntu/linux-imx
PWD := $(shell pwd)
all: ; $(MAKE) -C $(KDIR) M=$(PWD) ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- modules
clean: ; $(MAKE) -C $(KDIR) M=$(PWD) ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- clean
