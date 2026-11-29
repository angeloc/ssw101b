// SPDX-License-Identifier: GPL-2.0-only
/*
 * Firmware download of the SigmaStar SSW101B mac80211 driver
 *
 * Copyright (c) 2026 Angelo Compagnucci <angelo.compagnucci@gmail.com>
 *
 * The download sequence and the registers come from the AltoBeam APOLLO
 * driver, read in its SigmaStar release, which is
 * Copyright (c) 2016, altobeam
 *
 * The firmware runs from RAM. The CPU of the chip is held in reset while
 * the code and the data are written to their memories through the control
 * endpoint, then it is released and the firmware announces itself with a
 * WSM startup indication on the bulk endpoint.
 */

#include <linux/bits.h>
#include <linux/firmware.h>
#include <linux/minmax.h>

#include "ssw101b.h"
#include "fwio.h"
#include "usb.h"

#define SSW101B_FW_MAGIC		0x34353677

/* The sizes are the ones the AltoBeam driver gives for the two memories */
#define SSW101B_FW_CODE_ADDR		0x00010000
#define SSW101B_FW_CODE_MAX_SIZE	(160 * 1024)
#define SSW101B_FW_DATA_ADDR		0x00800000
#define SSW101B_FW_DATA_MAX_SIZE	(48 * 1024)

#define SSW101B_FW_BLOCK_SIZE		64

/* Registers of the chip. Their names are a guess from what the vendor
 * driver does with them, there is no public documentation.
 */
#define SSW101B_REG_CPU_CTRL		0x16101000
#define SSW101B_CPU_CTRL_RESET		BIT(8)
#define SSW101B_REG_BOOT_CTRL		0x1610102c
#define SSW101B_BOOT_CTRL_VECTOR_MASK	GENMASK(31, 16)
#define SSW101B_BOOT_CTRL_VECTOR_RAM	BIT(16)
#define SSW101B_BOOT_CTRL_RAM_BOOT	(BIT(1) | BIT(0))
#define SSW101B_REG_DOWNLOAD_CTRL	0x1610007c
#define SSW101B_DOWNLOAD_CTRL_ENABLE	BIT(1)
#define SSW101B_REG_IRQ_MASK		0x16100008
#define SSW101B_REG_ABORT_MASK0		0x0b000130
#define SSW101B_REG_ABORT_MASK1		0x0b000134
#define SSW101B_REG_POWER_CTRL		0x0ae0000c

struct ssw101b_fw_header {
	__le32 magic;
	__le32 version;
	__le32 code_len;
	__le32 data_len;
	__le32 reserved[3];
	__le16 reserved2;
	__le16 checksum;
} __packed;

static int ssw101b_fw_update_bits(struct ssw101b_common *priv, u32 addr,
				  u32 mask, u32 val)
{
	u32 reg;
	int ret;

	ret = ssw101b_usb_read32(priv, addr, &reg);
	if (ret)
		return ret;

	return ssw101b_usb_write32(priv, addr, (reg & ~mask) | val);
}

static int ssw101b_fw_mask_irqs(struct ssw101b_common *priv, bool mask)
{
	int ret;

	ret = ssw101b_usb_write32(priv, SSW101B_REG_IRQ_MASK, mask ? ~0 : 0);
	if (ret)
		return ret;

	ret = ssw101b_usb_write32(priv, SSW101B_REG_ABORT_MASK0,
				  mask ? 0xf : 0);
	if (ret)
		return ret;

	return ssw101b_usb_write32(priv, SSW101B_REG_ABORT_MASK1,
				   mask ? 0xf : 0);
}

static int ssw101b_fw_hold_cpu(struct ssw101b_common *priv)
{
	return ssw101b_fw_update_bits(priv, SSW101B_REG_CPU_CTRL,
				      SSW101B_CPU_CTRL_RESET,
				      SSW101B_CPU_CTRL_RESET);
}

static int ssw101b_fw_write(struct ssw101b_common *priv, u32 addr,
			    const u8 *data, size_t len)
{
	size_t block;
	int ret;

	while (len) {
		block = min_t(size_t, len, SSW101B_FW_BLOCK_SIZE);
		ret = ssw101b_usb_write_mem(priv, addr, data, block);
		if (ret)
			return ret;

		addr += block;
		data += block;
		len -= block;
	}

	return 0;
}

int ssw101b_load_firmware(struct ssw101b_common *priv)
{
	const struct ssw101b_fw_header *hdr;
	const struct firmware *fw;
	size_t code_len, data_len;
	int ret;

	ret = request_firmware(&fw, SSW101B_FIRMWARE, priv->pdev);
	if (ret) {
		dev_err(priv->pdev, "cannot load firmware %s: %d\n",
			SSW101B_FIRMWARE, ret);
		return ret;
	}

	hdr = (const struct ssw101b_fw_header *)fw->data;
	if (fw->size < sizeof(*hdr) ||
	    le32_to_cpu(hdr->magic) != SSW101B_FW_MAGIC) {
		dev_err(priv->pdev, "%s is not a firmware file\n",
			SSW101B_FIRMWARE);
		ret = -EINVAL;
		goto out;
	}

	code_len = le32_to_cpu(hdr->code_len);
	data_len = le32_to_cpu(hdr->data_len);
	if (!code_len || code_len > SSW101B_FW_CODE_MAX_SIZE ||
	    data_len > SSW101B_FW_DATA_MAX_SIZE ||
	    fw->size != sizeof(*hdr) + code_len + data_len) {
		dev_err(priv->pdev,
			"%s: bad sizes, code %zu data %zu file %zu\n",
			SSW101B_FIRMWARE, code_len, data_len, fw->size);
		ret = -EINVAL;
		goto out;
	}

	ret = ssw101b_usb_write32(priv, SSW101B_REG_POWER_CTRL, 0);
	if (ret)
		goto out;

	ret = ssw101b_fw_mask_irqs(priv, true);
	if (ret)
		goto out;

	ret = ssw101b_fw_hold_cpu(priv);
	if (ret)
		goto out;

	ret = ssw101b_fw_update_bits(priv, SSW101B_REG_DOWNLOAD_CTRL,
				     SSW101B_DOWNLOAD_CTRL_ENABLE,
				     SSW101B_DOWNLOAD_CTRL_ENABLE);
	if (ret)
		goto out;

	ret = ssw101b_fw_write(priv, SSW101B_FW_CODE_ADDR,
			       fw->data + sizeof(*hdr), code_len);
	if (ret)
		goto out;

	ret = ssw101b_fw_write(priv, SSW101B_FW_DATA_ADDR,
			       fw->data + sizeof(*hdr) + code_len, data_len);
	if (ret)
		goto out;

	ret = ssw101b_fw_mask_irqs(priv, false);
	if (ret)
		goto out;

	/* Boot from the code just written */
	ret = ssw101b_fw_update_bits(priv, SSW101B_REG_BOOT_CTRL,
				     SSW101B_BOOT_CTRL_VECTOR_MASK |
				     SSW101B_BOOT_CTRL_RAM_BOOT,
				     SSW101B_BOOT_CTRL_VECTOR_RAM |
				     SSW101B_BOOT_CTRL_RAM_BOOT);
	if (ret)
		goto out;

	/* The startup indication comes as soon as the CPU runs */
	ret = ssw101b_usb_rx_start(priv);
	if (ret)
		goto out;

	ret = ssw101b_fw_update_bits(priv, SSW101B_REG_CPU_CTRL,
				     SSW101B_CPU_CTRL_RESET, 0);
	if (ret)
		ssw101b_usb_stop(priv);

out:
	release_firmware(fw);
	return ret;
}

/* Put the CPU of the chip back in reset, which also stops the radio */
void ssw101b_stop_firmware(struct ssw101b_common *priv)
{
	ssw101b_fw_hold_cpu(priv);
}
