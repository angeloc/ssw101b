/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * USB transport of the SigmaStar SSW101B mac80211 driver
 *
 * Copyright (c) 2026 Angelo Compagnucci <angelo.compagnucci@gmail.com>
 */

#ifndef SSW101B_USB_H
#define SSW101B_USB_H

#include <linux/types.h>

struct ssw101b_common;

/* Longest message the driver sends in one bulk transfer */
#define SSW101B_USB_TX_BUF_SIZE		2048

/* What the bottom half does once a bulk transfer to the device is over */
enum ssw101b_tx_done {
	/* Nothing, the device answers with a confirmation */
	SSW101B_TX_DONE_NONE,
	/* A frame the device does not confirm: confirm it here */
	SSW101B_TX_DONE_FRAME,
	/* A request the device does not answer: complete it here */
	SSW101B_TX_DONE_CMD,
};

int ssw101b_usb_read32(struct ssw101b_common *priv, u32 addr, u32 *val);
int ssw101b_usb_write32(struct ssw101b_common *priv, u32 addr, u32 val);
int ssw101b_usb_write_mem(struct ssw101b_common *priv, u32 addr,
			  const void *buf, size_t len);

int ssw101b_usb_rx_start(struct ssw101b_common *priv);
void ssw101b_usb_stop(struct ssw101b_common *priv);

bool ssw101b_usb_tx_ready(struct ssw101b_common *priv);
int ssw101b_usb_tx(struct ssw101b_common *priv, const void *data, size_t len,
		   size_t xfer_len, enum ssw101b_tx_done done, u32 packet_id);
bool ssw101b_usb_tx_done(struct ssw101b_common *priv,
			 enum ssw101b_tx_done *done, u32 *packet_id,
			 int *status);

#endif /* SSW101B_USB_H */
