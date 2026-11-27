# SPDX-License-Identifier: GPL-2.0
# Out of tree: make -C <kernel> M=$PWD modules
CONFIG_SSW101B ?= m

ssw101b-y := \
		usb.o \
		fwio.o \
		txrx.o \
		main.o \
		queue.o \
		bh.o \
		wsm.o \
		sta.o \
		scan.o \
		debug.o

obj-$(CONFIG_SSW101B) += ssw101b.o
