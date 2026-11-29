// SPDX-License-Identifier: GPL-2.0-only
/*
 * Device handling thread implementation for mac80211 ST-Ericsson CW1200 drivers
 *
 * Copyright (c) 2010, ST-Ericsson
 * Author: Dmitry Tarnyagin <dmitry.tarnyagin@lockless.no>
 *
 * Based on:
 * ST-Ericsson UMAC CW1200 driver, which is
 * Copyright (c) 2010, ST-Ericsson
 * Author: Ajitpal Singh <ajitpal.singh@stericsson.com>
 *
 * USB transport for the SigmaStar SSW101B:
 * Copyright (c) 2026 Angelo Compagnucci <angelo.compagnucci@gmail.com>
 *
 * The framing of the SSW101B messages comes from the AltoBeam APOLLO
 * driver, read in its SigmaStar release, which is
 * Copyright (c) 2016, altobeam
 */

#include <linux/module.h>
#include <net/mac80211.h>
#include <linux/skbuff.h>

#include "ssw101b.h"
#include "bh.h"
#include "wsm.h"
#include "usb.h"
#include "debug.h"

/* Several received frames in one message */
struct wsm_multi_rx {
	__le16 len;
	__le16 id;
	u8 num_frames;
	u8 reserved[3];
} __packed;

/* One sequence number per frame */
#define WSM_MULTI_RX_IND_ID		0x0811
/* One sequence number for the whole message */
#define WSM_SINGLE_SEQ_MULTI_RX_IND_ID	0x0813

/* What the firmware leaves after each frame of a multi receive message,
 * before the padding to a multiple of four bytes
 */
#define WSM_MULTI_RX_FRAME_TRAILER	40

#define WSM_EXCEPTION_IND_ID		0x0800

static int ssw101b_bh(struct ssw101b_common *priv);

static void ssw101b_bh_work(struct work_struct *work)
{
	struct ssw101b_common *priv =
		container_of(work, struct ssw101b_common, bh_work);

	ssw101b_bh(priv);
}

int ssw101b_register_bh(struct ssw101b_common *priv)
{
	priv->bh_workqueue = alloc_workqueue("ssw101b_bh",
					     WQ_MEM_RECLAIM | WQ_HIGHPRI |
					     WQ_CPU_INTENSIVE | WQ_PERCPU, 1);
	if (!priv->bh_workqueue)
		return -ENOMEM;

	INIT_WORK(&priv->bh_work, ssw101b_bh_work);

	atomic_set(&priv->bh_rx, 0);
	atomic_set(&priv->bh_tx, 0);
	atomic_set(&priv->bh_term, 0);
	priv->bh_error = 0;
	priv->hw_bufs_used = 0;
	init_waitqueue_head(&priv->bh_wq);
	init_waitqueue_head(&priv->bh_evt_wq);

	queue_work(priv->bh_workqueue, &priv->bh_work);
	return 0;
}

void ssw101b_unregister_bh(struct ssw101b_common *priv)
{
	atomic_inc(&priv->bh_term);
	wake_up(&priv->bh_wq);

	destroy_workqueue(priv->bh_workqueue);
	priv->bh_workqueue = NULL;

	skb_queue_purge(&priv->rx_queue);
}

/* Something came from the device: a message or the end of a transfer */
void ssw101b_bh_rx_wakeup(struct ssw101b_common *priv)
{
	if (atomic_inc_return(&priv->bh_rx) == 1)
		wake_up(&priv->bh_wq);
}

void ssw101b_bh_wakeup(struct ssw101b_common *priv)
{
	if (priv->bh_error) {
		dev_dbg(priv->pdev, "bh wakeup failed, bh error\n");
		return;
	}

	if (atomic_inc_return(&priv->bh_tx) == 1)
		wake_up(&priv->bh_wq);
}

static inline void wsm_alloc_tx_buffer(struct ssw101b_common *priv)
{
	++priv->hw_bufs_used;
}

int wsm_release_tx_buffer(struct ssw101b_common *priv, int count)
{
	int ret = 0;
	int hw_bufs_used = priv->hw_bufs_used;

	priv->hw_bufs_used -= count;
	if (WARN_ON(priv->hw_bufs_used < 0))
		ret = -1;
	else if (hw_bufs_used >= priv->wsm_caps.input_buffers)
		ret = 1;
	if (!priv->hw_bufs_used)
		wake_up(&priv->bh_evt_wq);
	return ret;
}

/* Handle one message of the device. Consumes the skb. */
static int ssw101b_bh_rx_one(struct ssw101b_common *priv, struct sk_buff *skb,
			     bool check_seq, int *tx)
{
	struct wsm_hdr *wsm = (struct wsm_hdr *)skb->data;
	size_t wsm_len = __le16_to_cpu(wsm->len);
	u16 wsm_id = __le16_to_cpu(wsm->id) & 0xFFF;
	u8 wsm_seq = (__le16_to_cpu(wsm->id) >> 13) & 7;
	int ret;

	if (wsm_len < sizeof(*wsm) || wsm_len > skb->len) {
		dev_err(priv->pdev, "bad message length %zu, %u received\n",
			wsm_len, skb->len);
		goto err;
	}
	skb_trim(skb, wsm_len);

	if (wsm_id == WSM_EXCEPTION_IND_ID) {
		wsm_handle_exception(priv, &skb->data[sizeof(*wsm)],
				     wsm_len - sizeof(*wsm));
		goto err;
	}

	if (!priv->firmware_ready) {
		/* The device is not reset when the driver goes away:
		 * whatever was left to read before the new firmware
		 * starts is dropped.
		 */
		if (wsm_id != WSM_STARTUP_IND_ID) {
			dev_kfree_skb(skb);
			return 0;
		}
	} else if (check_seq && wsm_seq != priv->wsm_rx_seq) {
		dev_err(priv->pdev,
			"message 0x%04x out of sequence: %u, expected %u\n",
			wsm_id, wsm_seq, priv->wsm_rx_seq);
		goto err;
	}
	if (check_seq)
		priv->wsm_rx_seq = (wsm_seq + 1) & 7;

	if (wsm_id & 0x0400) {
		ret = wsm_release_tx_buffer(priv, 1);
		if (ret < 0)
			goto err;
		*tx = 1;
	}

	/* wsm_handle_rx takes care on SKB livetime */
	ret = wsm_handle_rx(priv, wsm_id, wsm, &skb);
	if (ret) {
		dev_err(priv->pdev, "cannot handle message 0x%04x: %d\n",
			wsm_id, ret);
		goto err;
	}

	dev_kfree_skb(skb);
	return 0;

err:
	dev_kfree_skb(skb);
	return -EIO;
}

/* Split a multi receive message into its frames. Does not consume the skb. */
static int ssw101b_bh_rx_multi(struct ssw101b_common *priv,
			       struct sk_buff *skb, bool check_seq, int *tx)
{
	struct wsm_multi_rx *multi = (struct wsm_multi_rx *)skb->data;
	unsigned int frames;
	size_t left, step;
	u8 *pos;
	int ret;

	if (skb->len < sizeof(*multi) ||
	    __le16_to_cpu(multi->len) > skb->len ||
	    __le16_to_cpu(multi->len) < sizeof(*multi)) {
		dev_err(priv->pdev, "bad multi receive message\n");
		return -EIO;
	}

	left = __le16_to_cpu(multi->len) - sizeof(*multi);
	pos = skb->data + sizeof(*multi);

	for (frames = multi->num_frames; frames; frames--) {
		struct wsm_hdr *wsm = (struct wsm_hdr *)pos;
		struct sk_buff *frame;
		size_t wsm_len;

		if (left < sizeof(*wsm))
			break;
		wsm_len = __le16_to_cpu(wsm->len);
		if (wsm_len < sizeof(*wsm) || wsm_len > left)
			break;

		frame = dev_alloc_skb(wsm_len);
		if (!frame)
			return -ENOMEM;
		skb_put_data(frame, pos, wsm_len);

		ret = ssw101b_bh_rx_one(priv, frame, check_seq, tx);
		if (ret)
			return ret;

		step = ALIGN(wsm_len + WSM_MULTI_RX_FRAME_TRAILER, 4);
		if (step >= left)
			left = 0;
		else
			left -= step;
		pos += step;
	}

	if (frames) {
		dev_err(priv->pdev,
			"multi receive message is short of %u frames\n",
			frames);
		return -EIO;
	}

	return 0;
}

static int ssw101b_bh_rx_helper(struct ssw101b_common *priv,
				struct sk_buff *skb, int *tx)
{
	struct wsm_hdr *wsm = (struct wsm_hdr *)skb->data;
	u16 wsm_id = __le16_to_cpu(wsm->id) & 0xFFF;
	u8 wsm_seq = (__le16_to_cpu(wsm->id) >> 13) & 7;
	int ret;

	switch (wsm_id) {
	case WSM_SINGLE_SEQ_MULTI_RX_IND_ID:
		if (wsm_seq != priv->wsm_rx_seq) {
			dev_err(priv->pdev,
				"message 0x%04x out of sequence: %u, expected %u\n",
				wsm_id, wsm_seq, priv->wsm_rx_seq);
			ret = -EIO;
			break;
		}
		priv->wsm_rx_seq = (wsm_seq + 1) & 7;
		ret = ssw101b_bh_rx_multi(priv, skb, false, tx);
		break;
	case WSM_MULTI_RX_IND_ID:
		ret = ssw101b_bh_rx_multi(priv, skb, true, tx);
		break;
	default:
		return ssw101b_bh_rx_one(priv, skb, true, tx);
	}

	dev_kfree_skb(skb);
	return ret;
}

/* The device does not confirm most data frames: once the transfer is over
 * the frame is reported as sent, the firmware does the retries and the rate
 * control by itself.
 */
static void ssw101b_bh_tx_done_frame(struct ssw101b_common *priv,
				     u32 packet_id, int status)
{
	struct wsm_tx_confirm confirm = {
		.packet_id = packet_id,
		.status = status ? WSM_STATUS_FAILURE : WSM_STATUS_SUCCESS,
		.local = true,
	};

	ssw101b_tx_confirm_cb(priv, 0, &confirm);
}

static int ssw101b_bh_tx_done(struct ssw101b_common *priv, int *tx)
{
	enum ssw101b_tx_done done;
	u32 packet_id;
	int status;

	while (ssw101b_usb_tx_done(priv, &done, &packet_id, &status)) {
		/* A transfer slot is free again */
		*tx = 1;

		if (status && status != -ENOENT && status != -ESHUTDOWN)
			dev_err(priv->pdev, "transmit failed: %d\n", status);

		switch (done) {
		case SSW101B_TX_DONE_FRAME:
			if (wsm_release_tx_buffer(priv, 1) < 0)
				return -EIO;
			ssw101b_bh_tx_done_frame(priv, packet_id, status);
			break;
		case SSW101B_TX_DONE_CMD:
			if (wsm_release_tx_buffer(priv, 1) < 0)
				return -EIO;
			wsm_cmd_complete(priv, status);
			break;
		case SSW101B_TX_DONE_NONE:
			break;
		}
	}

	return 0;
}

static int ssw101b_bh_tx_helper(struct ssw101b_common *priv, int *tx_burst)
{
	enum ssw101b_tx_done done = SSW101B_TX_DONE_NONE;
	struct wsm_hdr_tx *wsm;
	u32 packet_id = 0;
	size_t tx_len;
	u8 *data;
	int ret;

	wsm_alloc_tx_buffer(priv);
	ret = wsm_get_tx(priv, &data, &tx_len, tx_burst);
	if (ret <= 0) {
		wsm_release_tx_buffer(priv, 1);
		if (WARN_ON(ret < 0))
			return ret; /* Error */
		return 0; /* No work */
	}

	wsm = (struct wsm_hdr_tx *)data;
	if (WARN_ON(tx_len < sizeof(*wsm) ||
		    __le16_to_cpu(wsm->len) != tx_len)) {
		wsm_release_tx_buffer(priv, 1);
		return -EINVAL;
	}

	atomic_inc(&priv->bh_tx);

	wsm->flag = __cpu_to_le32(WSM_HDR_FLAG_MAGIC | WSM_HDR_FLAG_FIXED |
				  (priv->usb_tx_seq & WSM_HDR_FLAG_SEQ_MASK));
	wsm->id &= __cpu_to_le16(0xffff ^ WSM_TX_SEQ(WSM_TX_SEQ_MAX));
	wsm->id |= __cpu_to_le16(WSM_TX_SEQ(priv->wsm_tx_seq));

	if (data == priv->wsm_cmd.ptr) {
		if (priv->wsm_cmd.cmd == WSM_FIRMWARE_CHECK_ID)
			done = SSW101B_TX_DONE_CMD;
	} else {
		struct wsm_tx *frame = (struct wsm_tx *)data;

		packet_id = frame->packet_id;
		if (!(frame->ht_tx_parameters &
		      __cpu_to_le32(WSM_HT_TX_NEED_CONFIRM)))
			done = SSW101B_TX_DONE_FRAME;
	}

	ret = ssw101b_usb_tx(priv, data, tx_len,
			     __le16_to_cpu(wsm->usb_len), done, packet_id);
	if (ret) {
		dev_err(priv->pdev, "cannot send a %zu byte message: %d\n",
			tx_len, ret);
		wsm_release_tx_buffer(priv, 1);
		return ret;
	}

	wsm_txed(priv, data);
	priv->wsm_tx_seq = (priv->wsm_tx_seq + 1) & WSM_TX_SEQ_MAX;
	priv->usb_tx_seq++;

	if (*tx_burst > 1) {
		ssw101b_debug_tx_burst(priv);
		return 1; /* Work remains */
	}

	return 0;
}

static bool ssw101b_bh_tx_stuck(struct ssw101b_common *priv)
{
	unsigned long timestamp = jiffies;
	int pending = 0;
	long timeout;
	int i;

	/* Get a timestamp of "oldest" frame */
	for (i = 0; i < 4; ++i)
		pending += ssw101b_queue_get_xmit_timestamp(&priv->tx_queue[i],
							    &timestamp,
							    priv->pending_frame_id);

	/* Check if frame transmission is timed out. */
	timeout = timestamp + WSM_CMD_LAST_CHANCE_TIMEOUT + 1 * HZ - jiffies;
	if (pending && timeout < 0) {
		wiphy_warn(priv->hw->wiphy,
			   "Timeout waiting for TX confirm (%d/%d pending, %ld vs %lu).\n",
			   priv->hw_bufs_used, pending, timestamp, jiffies);
		return true;
	}

	return false;
}

static int ssw101b_bh(struct ssw101b_common *priv)
{
	struct sk_buff *skb;
	int rx, tx, term;
	int pending_tx = 0;
	int tx_burst;
	long status;
	int ret;

	for (;;) {
		/* Look for stuck frames while the device owes confirmations */
		if (priv->hw_bufs_used)
			status = 1 * HZ;
		else
			status = MAX_SCHEDULE_TIMEOUT;

		status = wait_event_interruptible_timeout(priv->bh_wq, ({
				rx = atomic_xchg(&priv->bh_rx, 0);
				tx = atomic_xchg(&priv->bh_tx, 0);
				term = atomic_xchg(&priv->bh_term, 0);
				(rx || tx || term || priv->bh_error);
			}), status);

		/* Did an error occur? */
		if ((status < 0 && status != -ERESTARTSYS) ||
		    term || priv->bh_error)
			break;

		if (!status) {  /* wait_event timed out */
			if (priv->hw_bufs_used && ssw101b_bh_tx_stuck(priv))
				break;
			continue;
		}

		tx += pending_tx;
		pending_tx = 0;

		if (ssw101b_bh_tx_done(priv, &tx))
			break;

		ret = 0;
		while (!ret && (skb = skb_dequeue(&priv->rx_queue)))
			ret = ssw101b_bh_rx_helper(priv, skb, &tx);
		if (ret)
			break;

		while (tx) {
			tx = 0;

			tx_burst = priv->wsm_caps.input_buffers -
				priv->hw_bufs_used;
			if (tx_burst <= 0 || !ssw101b_usb_tx_ready(priv)) {
				/* Tried again when a confirmation comes or
				 * a transfer ends
				 */
				pending_tx = 1;
				break;
			}

			ret = ssw101b_bh_tx_helper(priv, &tx_burst);
			if (ret < 0)
				break;
			/* Look for the next frame, unless TX is locked */
			tx = ret || atomic_xchg(&priv->bh_tx, 0);
		}
		if (ret < 0)
			break;
	}

	if (!term) {
		dev_err(priv->pdev, "fatal error, the device is stopped\n");
		priv->bh_error = 1;
		wsm_cmd_complete(priv, -EIO);
	}
	return 0;
}
