// SPDX-License-Identifier: GPL-2.0-only
/*
 * USB transport of the SigmaStar SSW101B mac80211 driver
 *
 * Copyright (c) 2026 Angelo Compagnucci <angelo.compagnucci@gmail.com>
 *
 * The chip has a control endpoint to read and write its registers and
 * memory, used to download the firmware, and a pair of bulk endpoints that
 * carry the WSM messages once the firmware runs.
 */

#include <linux/module.h>
#include <linux/skbuff.h>
#include <linux/slab.h>
#include <linux/usb.h>

#include "ssw101b.h"
#include "bh.h"
#include "fwio.h"
#include "usb.h"

/* Vendor requests on the control endpoint. The address is split between
 * wValue (low half) and wIndex (high half).
 */
#define SSW101B_USB_REQ_READ		0
#define SSW101B_USB_REQ_WRITE		1

#define SSW101B_USB_CTRL_MAX_LEN	64
#define SSW101B_USB_CTRL_TIMEOUT_MS	500

#define SSW101B_USB_RX_URBS		4
/* The device packs several received frames in one transfer */
#define SSW101B_USB_RX_BUF_SIZE		(12 * 1024)
#define SSW101B_USB_RX_MAX_ERRORS	16
#define SSW101B_USB_TX_URBS		8

struct ssw101b_usb;

struct ssw101b_usb_tx {
	struct list_head list;
	struct ssw101b_usb *usb;
	struct urb *urb;
	u8 *buf;
	enum ssw101b_tx_done done;
	u32 packet_id;
};

struct ssw101b_usb {
	struct usb_device *udev;
	struct usb_interface *intf;
	struct ssw101b_common *core;
	unsigned int rx_pipe;
	unsigned int tx_pipe;

	struct usb_anchor rx_anchor;
	struct urb *rx_urb[SSW101B_USB_RX_URBS];
	unsigned int rx_errors;

	struct usb_anchor tx_anchor;
	struct ssw101b_usb_tx tx[SSW101B_USB_TX_URBS];
	spinlock_t tx_lock; /* Protect the two lists below */
	struct list_head tx_free;
	struct list_head tx_done;
};

int ssw101b_usb_read32(struct ssw101b_common *priv, u32 addr, u32 *val)
{
	struct ssw101b_usb *usb = priv->usb;
	__le32 data;
	int ret;

	ret = usb_control_msg_recv(usb->udev, 0, SSW101B_USB_REQ_READ,
				   USB_DIR_IN | USB_TYPE_VENDOR,
				   lower_16_bits(addr), upper_16_bits(addr),
				   &data, sizeof(data),
				   SSW101B_USB_CTRL_TIMEOUT_MS, GFP_KERNEL);
	if (ret) {
		dev_err(priv->pdev, "cannot read register 0x%08x: %d\n",
			addr, ret);
		return ret;
	}

	*val = le32_to_cpu(data);
	return 0;
}

int ssw101b_usb_write_mem(struct ssw101b_common *priv, u32 addr,
			  const void *buf, size_t len)
{
	struct ssw101b_usb *usb = priv->usb;
	int ret;

	if (len > SSW101B_USB_CTRL_MAX_LEN)
		return -EINVAL;

	ret = usb_control_msg_send(usb->udev, 0, SSW101B_USB_REQ_WRITE,
				   USB_DIR_OUT | USB_TYPE_VENDOR,
				   lower_16_bits(addr), upper_16_bits(addr),
				   buf, len, SSW101B_USB_CTRL_TIMEOUT_MS,
				   GFP_KERNEL);
	if (ret)
		dev_err(priv->pdev, "cannot write %zu bytes at 0x%08x: %d\n",
			len, addr, ret);

	return ret;
}

int ssw101b_usb_write32(struct ssw101b_common *priv, u32 addr, u32 val)
{
	__le32 data = cpu_to_le32(val);

	return ssw101b_usb_write_mem(priv, addr, &data, sizeof(data));
}

static void ssw101b_usb_rx_complete(struct urb *urb)
{
	struct ssw101b_usb *usb = urb->context;
	struct ssw101b_common *priv = usb->core;
	struct sk_buff *skb;
	int ret;

	switch (urb->status) {
	case 0:
		usb->rx_errors = 0;
		break;
	case -ENOENT:
	case -ECONNRESET:
	case -ENODEV:
	case -ESHUTDOWN:
		/* Killed, or the device is gone */
		return;
	default:
		if (++usb->rx_errors > SSW101B_USB_RX_MAX_ERRORS) {
			dev_err(priv->pdev, "receive keeps failing: %d\n",
				urb->status);
			return;
		}
		goto resubmit;
	}

	if (urb->actual_length < sizeof(struct wsm_hdr))
		goto resubmit;

	skb = dev_alloc_skb(urb->actual_length);
	if (skb) {
		skb_put_data(skb, urb->transfer_buffer, urb->actual_length);
		skb_queue_tail(&priv->rx_queue, skb);
		ssw101b_bh_rx_wakeup(priv);
	} else {
		dev_warn_ratelimited(priv->pdev,
				     "no memory for a received message\n");
	}

resubmit:
	usb_anchor_urb(urb, &usb->rx_anchor);
	ret = usb_submit_urb(urb, GFP_ATOMIC);
	if (ret) {
		usb_unanchor_urb(urb);
		if (ret != -EPERM && ret != -ENODEV)
			dev_err(priv->pdev, "cannot resubmit a receive urb: %d\n",
				ret);
	}
}

int ssw101b_usb_rx_start(struct ssw101b_common *priv)
{
	struct ssw101b_usb *usb = priv->usb;
	int ret;
	int i;

	for (i = 0; i < SSW101B_USB_RX_URBS; i++) {
		usb_anchor_urb(usb->rx_urb[i], &usb->rx_anchor);
		ret = usb_submit_urb(usb->rx_urb[i], GFP_KERNEL);
		if (ret) {
			usb_unanchor_urb(usb->rx_urb[i]);
			dev_err(priv->pdev, "cannot submit a receive urb: %d\n",
				ret);
			usb_kill_anchored_urbs(&usb->rx_anchor);
			return ret;
		}
	}

	return 0;
}

static void ssw101b_usb_tx_complete(struct urb *urb)
{
	struct ssw101b_usb_tx *tx = urb->context;
	struct ssw101b_usb *usb = tx->usb;
	unsigned long flags;

	spin_lock_irqsave(&usb->tx_lock, flags);
	list_add_tail(&tx->list, &usb->tx_done);
	spin_unlock_irqrestore(&usb->tx_lock, flags);

	ssw101b_bh_rx_wakeup(usb->core);
}

bool ssw101b_usb_tx_ready(struct ssw101b_common *priv)
{
	struct ssw101b_usb *usb = priv->usb;
	unsigned long flags;
	bool ready;

	spin_lock_irqsave(&usb->tx_lock, flags);
	ready = !list_empty(&usb->tx_free);
	spin_unlock_irqrestore(&usb->tx_lock, flags);

	return ready;
}

/* Send one message to the device. @len bytes of @data are copied and the
 * transfer is padded with zeroes up to @xfer_len.
 */
int ssw101b_usb_tx(struct ssw101b_common *priv, const void *data, size_t len,
		   size_t xfer_len, enum ssw101b_tx_done done, u32 packet_id)
{
	struct ssw101b_usb *usb = priv->usb;
	struct ssw101b_usb_tx *tx;
	unsigned long flags;
	int ret;

	if (len > xfer_len || xfer_len > SSW101B_USB_TX_BUF_SIZE)
		return -EMSGSIZE;

	spin_lock_irqsave(&usb->tx_lock, flags);
	tx = list_first_entry_or_null(&usb->tx_free, struct ssw101b_usb_tx,
				      list);
	if (tx)
		list_del(&tx->list);
	spin_unlock_irqrestore(&usb->tx_lock, flags);
	if (!tx)
		return -EBUSY;

	memcpy(tx->buf, data, len);
	memset(tx->buf + len, 0, xfer_len - len);
	tx->done = done;
	tx->packet_id = packet_id;

	usb_fill_bulk_urb(tx->urb, usb->udev, usb->tx_pipe, tx->buf, xfer_len,
			  ssw101b_usb_tx_complete, tx);
	tx->urb->transfer_flags |= URB_ZERO_PACKET;
	usb_anchor_urb(tx->urb, &usb->tx_anchor);
	ret = usb_submit_urb(tx->urb, GFP_KERNEL);
	if (ret) {
		usb_unanchor_urb(tx->urb);
		spin_lock_irqsave(&usb->tx_lock, flags);
		list_add(&tx->list, &usb->tx_free);
		spin_unlock_irqrestore(&usb->tx_lock, flags);
	}

	return ret;
}

/* Fetch one finished transfer, oldest first. Returns false when there is
 * none left.
 */
bool ssw101b_usb_tx_done(struct ssw101b_common *priv,
			 enum ssw101b_tx_done *done, u32 *packet_id,
			 int *status)
{
	struct ssw101b_usb *usb = priv->usb;
	struct ssw101b_usb_tx *tx;
	unsigned long flags;

	spin_lock_irqsave(&usb->tx_lock, flags);
	tx = list_first_entry_or_null(&usb->tx_done, struct ssw101b_usb_tx,
				      list);
	if (tx) {
		*done = tx->done;
		*packet_id = tx->packet_id;
		*status = tx->urb->status;
		list_move_tail(&tx->list, &usb->tx_free);
	}
	spin_unlock_irqrestore(&usb->tx_lock, flags);

	return tx;
}

void ssw101b_usb_stop(struct ssw101b_common *priv)
{
	struct ssw101b_usb *usb = priv->usb;

	unsigned long flags;

	usb_kill_anchored_urbs(&usb->tx_anchor);
	usb_kill_anchored_urbs(&usb->rx_anchor);

	/* Nobody collects the finished transfers any more */
	spin_lock_irqsave(&usb->tx_lock, flags);
	list_splice_tail_init(&usb->tx_done, &usb->tx_free);
	spin_unlock_irqrestore(&usb->tx_lock, flags);
	usb->rx_errors = 0;
}

static void ssw101b_usb_free_urbs(struct ssw101b_usb *usb)
{
	int i;

	for (i = 0; i < SSW101B_USB_RX_URBS; i++) {
		if (usb->rx_urb[i])
			kfree(usb->rx_urb[i]->transfer_buffer);
		usb_free_urb(usb->rx_urb[i]);
	}

	for (i = 0; i < SSW101B_USB_TX_URBS; i++) {
		kfree(usb->tx[i].buf);
		usb_free_urb(usb->tx[i].urb);
	}
}

static int ssw101b_usb_alloc_urbs(struct ssw101b_usb *usb)
{
	struct urb *urb;
	u8 *buf;
	int i;

	for (i = 0; i < SSW101B_USB_RX_URBS; i++) {
		urb = usb_alloc_urb(0, GFP_KERNEL);
		if (!urb)
			return -ENOMEM;
		usb->rx_urb[i] = urb;

		buf = kmalloc(SSW101B_USB_RX_BUF_SIZE, GFP_KERNEL);
		if (!buf)
			return -ENOMEM;
		usb_fill_bulk_urb(urb, usb->udev, usb->rx_pipe, buf,
				  SSW101B_USB_RX_BUF_SIZE,
				  ssw101b_usb_rx_complete, usb);
	}

	for (i = 0; i < SSW101B_USB_TX_URBS; i++) {
		struct ssw101b_usb_tx *tx = &usb->tx[i];

		tx->usb = usb;
		tx->urb = usb_alloc_urb(0, GFP_KERNEL);
		tx->buf = kmalloc(SSW101B_USB_TX_BUF_SIZE, GFP_KERNEL);
		if (!tx->urb || !tx->buf)
			return -ENOMEM;
		list_add_tail(&tx->list, &usb->tx_free);
	}

	return 0;
}

static int ssw101b_usb_probe(struct usb_interface *intf,
			     const struct usb_device_id *id)
{
	struct usb_endpoint_descriptor *ep_in, *ep_out;
	struct ssw101b_usb *usb;
	int ret;

	ret = usb_find_common_endpoints(intf->cur_altsetting, &ep_in, &ep_out,
					NULL, NULL);
	if (ret) {
		dev_err(&intf->dev, "bulk endpoints not found\n");
		return ret;
	}

	usb = devm_kzalloc(&intf->dev, sizeof(*usb), GFP_KERNEL);
	if (!usb)
		return -ENOMEM;

	usb->udev = interface_to_usbdev(intf);
	usb->intf = intf;
	usb->rx_pipe = usb_rcvbulkpipe(usb->udev,
				       usb_endpoint_num(ep_in));
	usb->tx_pipe = usb_sndbulkpipe(usb->udev,
				       usb_endpoint_num(ep_out));
	init_usb_anchor(&usb->rx_anchor);
	init_usb_anchor(&usb->tx_anchor);
	spin_lock_init(&usb->tx_lock);
	INIT_LIST_HEAD(&usb->tx_free);
	INIT_LIST_HEAD(&usb->tx_done);

	ret = ssw101b_usb_alloc_urbs(usb);
	if (ret)
		goto err_free;

	usb_set_intfdata(intf, usb);

	ret = ssw101b_core_probe(usb, &intf->dev, &usb->core);
	if (ret)
		goto err_free;

	return 0;

err_free:
	usb_set_intfdata(intf, NULL);
	ssw101b_usb_free_urbs(usb);
	return ret;
}

static void ssw101b_usb_disconnect(struct usb_interface *intf)
{
	struct ssw101b_usb *usb = usb_get_intfdata(intf);

	ssw101b_core_release(usb->core,
			     usb->udev->state == USB_STATE_NOTATTACHED);
	usb_set_intfdata(intf, NULL);
	ssw101b_usb_free_urbs(usb);
}

static int ssw101b_usb_suspend(struct usb_interface *intf,
			       pm_message_t message)
{
	struct ssw101b_usb *usb = usb_get_intfdata(intf);

	return ssw101b_core_suspend(usb->core);
}

static int ssw101b_usb_resume(struct usb_interface *intf)
{
	struct ssw101b_usb *usb = usb_get_intfdata(intf);

	return ssw101b_core_resume(usb->core, false);
}

static int ssw101b_usb_reset_resume(struct usb_interface *intf)
{
	struct ssw101b_usb *usb = usb_get_intfdata(intf);

	return ssw101b_core_resume(usb->core, true);
}

static const struct usb_device_id ssw101b_usb_ids[] = {
	{ USB_DEVICE(0x1b20, 0x8888) },
	{ }
};
MODULE_DEVICE_TABLE(usb, ssw101b_usb_ids);

static struct usb_driver ssw101b_usb_driver = {
	.name		= "ssw101b",
	.probe		= ssw101b_usb_probe,
	.disconnect	= ssw101b_usb_disconnect,
	.suspend	= pm_ptr(ssw101b_usb_suspend),
	.resume		= pm_ptr(ssw101b_usb_resume),
	.reset_resume	= pm_ptr(ssw101b_usb_reset_resume),
	.id_table	= ssw101b_usb_ids,
	/* The device is told to leave the network when the driver goes */
	.soft_unbind	= 1,
	.disable_hub_initiated_lpm = 1,
};
module_usb_driver(ssw101b_usb_driver);

MODULE_FIRMWARE(SSW101B_FIRMWARE);
