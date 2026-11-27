# SPDX-License-Identifier: GPL-2.0
ssw101b_core-y := \
		fwio.o \
		txrx.o \
		main.o \
		queue.o \
		hwio.o \
		bh.o \
		wsm.o \
		sta.o \
		scan.o \
		debug.o
ssw101b_core-$(CONFIG_PM)	+= pm.o

# CFLAGS_sta.o += -DDEBUG

ssw101b_wlan_sdio-y := ssw101b_sdio.o
ssw101b_wlan_spi-y := ssw101b_spi.o

obj-$(CONFIG_SSW101B) += ssw101b_core.o
obj-$(CONFIG_SSW101B_WLAN_SDIO) += ssw101b_wlan_sdio.o
obj-$(CONFIG_SSW101B_WLAN_SPI) += ssw101b_wlan_spi.o
