// SPDX-License-Identifier: GPL-2.0-only
/*
 * Datapath implementation for ST-Ericsson CW1200 mac80211 drivers
 *
 * Copyright (c) 2010, ST-Ericsson
 * Author: Dmitry Tarnyagin <dmitry.tarnyagin@lockless.no>
 */

#include <net/mac80211.h>
#include <linux/etherdevice.h>
#include <linux/skbuff.h>

#include "ssw101b.h"
#include "wsm.h"
#include "bh.h"
#include "sta.h"
#include "debug.h"

static int ssw101b_handle_action_rx(struct ssw101b_common *priv,
				    struct sk_buff *skb);

/* ******************************************************************** */

struct ssw101b_txinfo {
	struct sk_buff *skb;
	unsigned int queue;
	struct ieee80211_tx_info *tx_info;
	struct ieee80211_hdr *hdr;
	size_t hdrlen;
	const u8 *da;
	struct ssw101b_sta_priv *sta_priv;
	struct ieee80211_sta *sta;
	struct ssw101b_txpriv txpriv;
};

u32 ssw101b_rate_mask_to_wsm(struct ssw101b_common *priv, u32 rates)
{
	u32 ret = 0;
	int i;

	for (i = 0; i < 32; ++i) {
		if (rates & BIT(i))
			ret |= BIT(priv->rates[i].hw_value);
	}
	return ret;
}

static int
ssw101b_tx_h_calc_link_ids(struct ssw101b_common *priv,
			   struct ssw101b_txinfo *t)
{
	if (t->sta && t->sta_priv->link_id)
		t->txpriv.raw_link_id =
				t->txpriv.link_id =
				t->sta_priv->link_id;
	else if (priv->mode != NL80211_IFTYPE_AP)
		t->txpriv.raw_link_id =
				t->txpriv.link_id = 0;
	else if (is_multicast_ether_addr(t->da)) {
		if (priv->enable_beacon) {
			t->txpriv.raw_link_id = 0;
			t->txpriv.link_id = SSW101B_LINK_ID_AFTER_DTIM;
		} else {
			t->txpriv.raw_link_id = 0;
			t->txpriv.link_id = 0;
		}
	} else {
		t->txpriv.link_id = ssw101b_find_link_id(priv, t->da);
		if (!t->txpriv.link_id)
			t->txpriv.link_id = ssw101b_alloc_link_id(priv, t->da);
		if (!t->txpriv.link_id) {
			wiphy_err(priv->hw->wiphy,
				  "No more link IDs available.\n");
			return -ENOENT;
		}
		t->txpriv.raw_link_id = t->txpriv.link_id;
	}
	if (t->txpriv.raw_link_id)
		priv->link_id_db[t->txpriv.raw_link_id - 1].timestamp =
				jiffies;
	if (t->sta && (t->sta->uapsd_queues & BIT(t->queue)))
		t->txpriv.link_id = SSW101B_LINK_ID_UAPSD;
	return 0;
}

static void
ssw101b_tx_h_pm(struct ssw101b_common *priv,
		struct ssw101b_txinfo *t)
{
	if (ieee80211_is_auth(t->hdr->frame_control)) {
		u32 mask = ~BIT(t->txpriv.raw_link_id);

		spin_lock_bh(&priv->ps_state_lock);
		priv->sta_asleep_mask &= mask;
		priv->pspoll_mask &= mask;
		spin_unlock_bh(&priv->ps_state_lock);
	}
}

static void
ssw101b_tx_h_calc_tid(struct ssw101b_common *priv,
		      struct ssw101b_txinfo *t)
{
	if (ieee80211_is_data_qos(t->hdr->frame_control)) {
		u8 *qos = ieee80211_get_qos_ctl(t->hdr);

		t->txpriv.tid = qos[0] & IEEE80211_QOS_CTL_TID_MASK;
	} else if (ieee80211_is_data(t->hdr->frame_control)) {
		t->txpriv.tid = 0;
	}
}

static int
ssw101b_tx_h_crypt(struct ssw101b_common *priv,
		   struct ssw101b_txinfo *t)
{
	if (!t->tx_info->control.hw_key ||
	    !ieee80211_has_protected(t->hdr->frame_control))
		return 0;

	t->hdrlen += t->tx_info->control.hw_key->iv_len;
	skb_put(t->skb, t->tx_info->control.hw_key->icv_len);

	if (t->tx_info->control.hw_key->cipher == WLAN_CIPHER_SUITE_TKIP)
		skb_put(t->skb, 8); /* MIC space */

	return 0;
}

static int
ssw101b_tx_h_align(struct ssw101b_common *priv,
		   struct ssw101b_txinfo *t,
		  u8 *flags)
{
	size_t offset = (size_t)t->skb->data & 3;

	if (!offset)
		return 0;

	if (offset & 1) {
		wiphy_err(priv->hw->wiphy,
			  "Bug: attempt to transmit a frame with wrong alignment: %zu\n",
			  offset);
		return -EINVAL;
	}

	if (skb_headroom(t->skb) < offset) {
		wiphy_err(priv->hw->wiphy,
			  "Bug: no space allocated for DMA alignment. headroom: %d\n",
			  skb_headroom(t->skb));
		return -ENOMEM;
	}
	skb_push(t->skb, offset);
	t->hdrlen += offset;
	t->txpriv.offset += offset;
	*flags |= WSM_TX_2BYTES_SHIFT;
	ssw101b_debug_tx_align(priv);
	return 0;
}

static int
ssw101b_tx_h_action(struct ssw101b_common *priv,
		    struct ssw101b_txinfo *t)
{
	struct ieee80211_mgmt *mgmt =
		(struct ieee80211_mgmt *)t->hdr;
	if (ieee80211_is_action(t->hdr->frame_control) &&
	    mgmt->u.action.category == WLAN_CATEGORY_BACK)
		return 1;
	else
		return 0;
}

/* Add WSM header */
static struct wsm_tx *
ssw101b_tx_h_wsm(struct ssw101b_common *priv,
		 struct ssw101b_txinfo *t)
{
	struct wsm_tx *wsm;

	if (skb_headroom(t->skb) < sizeof(struct wsm_tx)) {
		wiphy_err(priv->hw->wiphy,
			  "Bug: no space allocated for WSM header. headroom: %d\n",
			  skb_headroom(t->skb));
		return NULL;
	}

	wsm = skb_push(t->skb, sizeof(struct wsm_tx));
	t->txpriv.offset += sizeof(struct wsm_tx);
	memset(wsm, 0, sizeof(*wsm));
	wsm->hdr.usb_len = __cpu_to_le16(max_t(unsigned int, t->skb->len,
					       WSM_TX_MIN_XFER_LEN));
	wsm->hdr.usb_id = __cpu_to_le16(WSM_TX_REQ_ID);
	wsm->hdr.len = __cpu_to_le16(t->skb->len);
	wsm->hdr.id = __cpu_to_le16(WSM_TX_REQ_ID);
	wsm->queue_id = (t->txpriv.raw_link_id << 2) |
			wsm_queue_id_to_wsm(t->queue);
	return wsm;
}

/* BT Coex specific handling */
static void
ssw101b_tx_h_bt(struct ssw101b_common *priv,
		struct ssw101b_txinfo *t,
	       struct wsm_tx *wsm)
{
	u8 priority = 0;

	if (!priv->bt_present)
		return;

	if (ieee80211_is_nullfunc(t->hdr->frame_control)) {
		priority = WSM_EPTA_PRIORITY_MGT;
	} else if (ieee80211_is_data(t->hdr->frame_control)) {
		/* Skip LLC SNAP header (+6) */
		u8 *payload = &t->skb->data[t->hdrlen];
		__be16 *ethertype = (__be16 *)&payload[6];

		if (be16_to_cpu(*ethertype) == ETH_P_PAE)
			priority = WSM_EPTA_PRIORITY_EAPOL;
	} else if (ieee80211_is_assoc_req(t->hdr->frame_control) ||
		ieee80211_is_reassoc_req(t->hdr->frame_control)) {
		struct ieee80211_mgmt *mgt_frame =
				(struct ieee80211_mgmt *)t->hdr;

		if (le16_to_cpu(mgt_frame->u.assoc_req.listen_interval) <
						priv->listen_interval) {
			wiphy_dbg(priv->hw->wiphy, "Modified Listen Interval to %d from %d\n",
				  priv->listen_interval,
				 mgt_frame->u.assoc_req.listen_interval);
			/* Replace listen interval derieved from
			 * the one read from SDD
			 */
			mgt_frame->u.assoc_req.listen_interval = cpu_to_le16(priv->listen_interval);
		}
	}

	if (!priority) {
		if (ieee80211_is_action(t->hdr->frame_control))
			priority = WSM_EPTA_PRIORITY_ACTION;
		else if (ieee80211_is_mgmt(t->hdr->frame_control))
			priority = WSM_EPTA_PRIORITY_MGT;
		else if (wsm->queue_id == WSM_QUEUE_VOICE)
			priority = WSM_EPTA_PRIORITY_VOICE;
		else if (wsm->queue_id == WSM_QUEUE_VIDEO)
			priority = WSM_EPTA_PRIORITY_VIDEO;
		else
			priority = WSM_EPTA_PRIORITY_DATA;
	}

	wiphy_dbg(priv->hw->wiphy, "[TX] EPTA priority %d.\n", priority);

	wsm->flags |= priority << 1;
}

/* The firmware does the rate control: the driver only gives the rate to
 * start from. Frames that are not plain data to an associated station go
 * out at the lowest rate the BSS allows and the firmware keeps it.
 */
static void
ssw101b_tx_h_rate(struct ssw101b_common *priv,
		  struct ssw101b_txinfo *t,
		  struct wsm_tx *wsm)
{
	struct ieee80211_vif *vif = t->tx_info->control.vif;
	__le16 fc = t->hdr->frame_control;
	u32 basic_rates = 0;
	int idx;

	if (ieee80211_is_data(fc) && !ieee80211_is_any_nullfunc(fc) &&
	    t->sta && !(t->tx_info->flags & (IEEE80211_TX_CTL_USE_MINRATE |
					     IEEE80211_TX_CTL_NO_CCK_RATE))) {
		if (t->sta->deflink.ht_cap.ht_supported) {
			wsm->max_tx_rate = WSM_TRANSMIT_RATE_HT_65;
			if (ssw101b_ht_greenfield(&priv->ht_info))
				wsm->ht_tx_parameters |=
					__cpu_to_le32(WSM_HT_TX_GREENFIELD);
			else
				wsm->ht_tx_parameters |=
					__cpu_to_le32(WSM_HT_TX_MIXED);
		} else {
			wsm->max_tx_rate = WSM_TRANSMIT_RATE_54;
		}
		return;
	}

	if (vif)
		basic_rates = vif->bss_conf.basic_rates;
	if (t->tx_info->flags & IEEE80211_TX_CTL_NO_CCK_RATE)
		basic_rates &= ~SSW101B_CCK_RATES;
	if (basic_rates)
		idx = __ffs(basic_rates);
	else if (t->tx_info->flags & IEEE80211_TX_CTL_NO_CCK_RATE)
		idx = SSW101B_FIRST_OFDM_RATE;
	else
		idx = 0;

	wsm->max_tx_rate = priv->rates[idx].hw_value;
	wsm->ht_tx_parameters |= __cpu_to_le32(WSM_HT_TX_USE_MINRATE);
}

/* The firmware confirms a frame only when asked to: ask for the frames
 * whose fate matters to mac80211 or to the driver, and let the bulk of the
 * data go without.
 */
static bool
ssw101b_tx_h_need_confirm(struct ssw101b_txinfo *t)
{
	__le16 fc = t->hdr->frame_control;

	return !ieee80211_is_data(fc) || ieee80211_is_any_nullfunc(fc) ||
	       (t->tx_info->flags & (IEEE80211_TX_CTL_REQ_TX_STATUS |
				     IEEE80211_TX_CTL_INJECTED)) ||
	       (t->tx_info->control.flags & IEEE80211_TX_CTRL_PORT_CTRL_PROTO);
}

static bool
ssw101b_tx_h_pm_state(struct ssw101b_common *priv,
		      struct ssw101b_txinfo *t)
{
	int was_buffered = 1;

	if (t->txpriv.link_id == SSW101B_LINK_ID_AFTER_DTIM &&
	    !priv->buffered_multicasts) {
		priv->buffered_multicasts = true;
		if (priv->sta_asleep_mask)
			queue_work(priv->workqueue,
				   &priv->multicast_start_work);
	}

	if (t->txpriv.raw_link_id && t->txpriv.tid < SSW101B_MAX_TID)
		was_buffered = priv->link_id_db[t->txpriv.raw_link_id - 1].buffered[t->txpriv.tid]++;

	return !was_buffered;
}

/* ******************************************************************** */

void ssw101b_tx(struct ieee80211_hw *dev,
		struct ieee80211_tx_control *control,
	       struct sk_buff *skb)
{
	struct ssw101b_common *priv = dev->priv;
	struct ssw101b_txinfo t = {
		.skb = skb,
		.queue = skb_get_queue_mapping(skb),
		.tx_info = IEEE80211_SKB_CB(skb),
		.hdr = (struct ieee80211_hdr *)skb->data,
		.txpriv.tid = SSW101B_MAX_TID,
	};
	struct ieee80211_sta *sta;
	struct wsm_tx *wsm;
	bool tid_update = false;
	u8 flags = 0;
	int ret;

	if (priv->bh_error)
		goto drop;

	t.hdrlen = ieee80211_hdrlen(t.hdr->frame_control);
	t.da = ieee80211_get_DA(t.hdr);
	if (control) {
		t.sta = control->sta;
		t.sta_priv = (struct ssw101b_sta_priv *)&t.sta->drv_priv;
	}

	if (WARN_ON(t.queue >= 4))
		goto drop;

	ret = ssw101b_tx_h_calc_link_ids(priv, &t);
	if (ret)
		goto drop;

	wiphy_dbg(priv->hw->wiphy, "[TX] TX %d bytes (queue: %d, link_id: %d (%d)).\n",
		  skb->len, t.queue, t.txpriv.link_id,
		 t.txpriv.raw_link_id);

	ssw101b_tx_h_pm(priv, &t);
	ssw101b_tx_h_calc_tid(priv, &t);
	ret = ssw101b_tx_h_crypt(priv, &t);
	if (ret)
		goto drop;
	ret = ssw101b_tx_h_align(priv, &t, &flags);
	if (ret)
		goto drop;
	ret = ssw101b_tx_h_action(priv, &t);
	if (ret)
		goto drop;
	wsm = ssw101b_tx_h_wsm(priv, &t);
	if (!wsm) {
		ret = -ENOMEM;
		goto drop;
	}
	wsm->flags |= flags | WSM_TX_FLAG_EXPIRY_TIME;
	ssw101b_tx_h_bt(priv, &t, wsm);
	ssw101b_tx_h_rate(priv, &t, wsm);
	if (ssw101b_tx_h_need_confirm(&t))
		wsm->ht_tx_parameters |= __cpu_to_le32(WSM_HT_TX_NEED_CONFIRM);

	sta = t.sta;

	spin_lock_bh(&priv->ps_state_lock);
	{
		tid_update = ssw101b_tx_h_pm_state(priv, &t);
		t.txpriv.queued = true;
		BUG_ON(ssw101b_queue_put(&priv->tx_queue[t.queue],
					 t.skb, &t.txpriv));
	}
	spin_unlock_bh(&priv->ps_state_lock);

	if (tid_update && sta)
		ieee80211_sta_set_buffered(sta, t.txpriv.tid, true);

	ssw101b_bh_wakeup(priv);

	return;

drop:
	ssw101b_skb_dtor(priv, skb, &t.txpriv);
}

/* ******************************************************************** */

static int ssw101b_handle_action_rx(struct ssw101b_common *priv,
				    struct sk_buff *skb)
{
	struct ieee80211_mgmt *mgmt = (void *)skb->data;

	/* Filter block ACK negotiation: fully controlled by firmware */
	if (mgmt->u.action.category == WLAN_CATEGORY_BACK)
		return 1;

	return 0;
}

static int ssw101b_handle_pspoll(struct ssw101b_common *priv,
				 struct sk_buff *skb)
{
	struct ieee80211_sta *sta;
	struct ieee80211_pspoll *pspoll = (struct ieee80211_pspoll *)skb->data;
	int link_id = 0;
	u32 pspoll_mask = 0;
	int drop = 1;
	int i;

	if (priv->join_status != SSW101B_JOIN_STATUS_AP)
		goto done;
	if (memcmp(priv->vif->addr, pspoll->bssid, ETH_ALEN))
		goto done;

	rcu_read_lock();
	sta = ieee80211_find_sta(priv->vif, pspoll->ta);
	if (sta) {
		struct ssw101b_sta_priv *sta_priv;

		sta_priv = (struct ssw101b_sta_priv *)&sta->drv_priv;
		link_id = sta_priv->link_id;
		pspoll_mask = BIT(sta_priv->link_id);
	}
	rcu_read_unlock();
	if (!link_id)
		goto done;

	priv->pspoll_mask |= pspoll_mask;
	drop = 0;

	/* Do not report pspols if data for given link id is queued already. */
	for (i = 0; i < 4; ++i) {
		if (ssw101b_queue_get_num_queued(&priv->tx_queue[i],
						 pspoll_mask)) {
			ssw101b_bh_wakeup(priv);
			drop = 1;
			break;
		}
	}
	wiphy_dbg(priv->hw->wiphy, "[RX] PSPOLL: %s\n", drop ? "local" : "fwd");
done:
	return drop;
}

/* ******************************************************************** */

static void ssw101b_tx_status_rate(struct ssw101b_common *priv,
				   struct ieee80211_tx_rate *rate,
				   u8 wsm_rate, int count)
{
	if (wsm_rate > WSM_TRANSMIT_RATE_HT_65)
		return;

	if (wsm_rate >= WSM_TRANSMIT_RATE_HT_6) {
		rate->idx = wsm_rate - WSM_TRANSMIT_RATE_HT_6;
		rate->flags = IEEE80211_TX_RC_MCS;
		if (ssw101b_ht_greenfield(&priv->ht_info))
			rate->flags |= IEEE80211_TX_RC_GREEN_FIELD;
	} else if (wsm_rate >= WSM_TRANSMIT_RATE_6) {
		rate->idx = wsm_rate - WSM_TRANSMIT_RATE_6 +
			    SSW101B_FIRST_OFDM_RATE;
	} else if (wsm_rate <= WSM_TRANSMIT_RATE_11) {
		rate->idx = wsm_rate;
	} else {
		return;
	}
	rate->count = count;
}

void ssw101b_tx_confirm_cb(struct ssw101b_common *priv,
			   int link_id,
			  struct wsm_tx_confirm *arg)
{
	u8 queue_id = ssw101b_queue_get_queue_id(arg->packet_id);
	struct ssw101b_queue *queue = &priv->tx_queue[queue_id];
	struct sk_buff *skb;
	const struct ssw101b_txpriv *txpriv;

	wiphy_dbg(priv->hw->wiphy, "[TX] TX confirm: %d, %d.\n",
		  arg->status, arg->ack_failures);

	if (priv->mode == NL80211_IFTYPE_UNSPECIFIED) {
		/* STA is stopped. */
		return;
	}

	if (WARN_ON(queue_id >= 4))
		return;

	if (arg->status)
		wiphy_dbg(priv->hw->wiphy, "TX failed: %d.\n", arg->status);

	if ((arg->status == WSM_REQUEUE) &&
	    (arg->flags & WSM_TX_STATUS_REQUEUE)) {
		/* "Requeue" means "implicit suspend" */
		struct wsm_suspend_resume suspend = {
			.link_id = link_id,
			.stop = 1,
			.multicast = !link_id,
		};
		ssw101b_suspend_resume(priv, &suspend);
		wiphy_warn(priv->hw->wiphy, "Requeue for link_id %d (try %d). STAs asleep: 0x%.8X\n",
			   link_id,
			   ssw101b_queue_get_generation(arg->packet_id) + 1,
			   priv->sta_asleep_mask);
		ssw101b_queue_requeue(queue, arg->packet_id);
		spin_lock_bh(&priv->ps_state_lock);
		if (!link_id) {
			priv->buffered_multicasts = true;
			if (priv->sta_asleep_mask) {
				queue_work(priv->workqueue,
					   &priv->multicast_start_work);
			}
		}
		spin_unlock_bh(&priv->ps_state_lock);
	} else if (!ssw101b_queue_get_skb(queue, arg->packet_id,
					 &skb, &txpriv)) {
		struct ieee80211_tx_info *tx = IEEE80211_SKB_CB(skb);
		int tx_count = arg->ack_failures;
		int i;

		spin_lock(&priv->bss_loss_lock);
		if (priv->bss_loss_state &&
		    arg->packet_id == priv->bss_loss_confirm_id) {
			if (arg->status) {
				/* Recovery failed */
				__ssw101b_cqm_bssloss_sm(priv, 0, 0, 1);
			} else {
				/* Recovery succeeded */
				__ssw101b_cqm_bssloss_sm(priv, 0, 1, 0);
			}
		}
		spin_unlock(&priv->bss_loss_lock);

		if (!arg->status) {
			tx->flags |= IEEE80211_TX_STAT_ACK;
			++tx_count;
			ssw101b_debug_txed(priv);
			if (arg->flags & WSM_TX_STATUS_AGGREGATION) {
				/* Do not report aggregation to mac80211:
				 * it confuses minstrel a lot.
				 */
				/* tx->flags |= IEEE80211_TX_STAT_AMPDU; */
				ssw101b_debug_txed_agg(priv);
			}
		} else {
			if (tx_count)
				++tx_count;
		}

		/* Pull off any crypto trailers that we added on */
		if (tx->control.hw_key) {
			skb_trim(skb, skb->len - tx->control.hw_key->icv_len);
			if (tx->control.hw_key->cipher == WLAN_CIPHER_SUITE_TKIP)
				skb_trim(skb, skb->len - 8); /* MIC space */
		}

		/* The rate is known only for the frames the firmware
		 * confirms
		 */
		for (i = 0; i < IEEE80211_TX_MAX_RATES; ++i) {
			tx->status.rates[i].count = 0;
			tx->status.rates[i].flags = 0;
			tx->status.rates[i].idx = -1;
		}
		if (!arg->local)
			ssw101b_tx_status_rate(priv, &tx->status.rates[0],
					       arg->tx_rate, tx_count);
		ssw101b_queue_remove(queue, arg->packet_id);
	}
	/* XXX TODO:  Only wake if there are pending transmits.. */
	ssw101b_bh_wakeup(priv);
}

static void ssw101b_notify_buffered_tx(struct ssw101b_common *priv,
				       struct sk_buff *skb, int link_id, int tid)
{
	struct ieee80211_sta *sta;
	struct ieee80211_hdr *hdr;
	u8 *buffered;
	u8 still_buffered = 0;

	if (link_id && tid < SSW101B_MAX_TID) {
		buffered = priv->link_id_db
				[link_id - 1].buffered;

		spin_lock_bh(&priv->ps_state_lock);
		if (!WARN_ON(!buffered[tid]))
			still_buffered = --buffered[tid];
		spin_unlock_bh(&priv->ps_state_lock);

		if (!still_buffered && tid < SSW101B_MAX_TID) {
			hdr = (struct ieee80211_hdr *)skb->data;
			rcu_read_lock();
			sta = ieee80211_find_sta(priv->vif, hdr->addr1);
			if (sta)
				ieee80211_sta_set_buffered(sta, tid, false);
			rcu_read_unlock();
		}
	}
}

void ssw101b_skb_dtor(struct ssw101b_common *priv,
		      struct sk_buff *skb,
		     const struct ssw101b_txpriv *txpriv)
{
	skb_pull(skb, txpriv->offset);
	if (txpriv->queued)
		ssw101b_notify_buffered_tx(priv, skb,
					   txpriv->raw_link_id, txpriv->tid);
	ieee80211_tx_status_skb(priv->hw, skb);
}

void ssw101b_rx_cb(struct ssw101b_common *priv,
		   struct wsm_rx *arg,
		  int link_id,
		  struct sk_buff **skb_p)
{
	struct sk_buff *skb = *skb_p;
	struct ieee80211_rx_status *hdr = IEEE80211_SKB_RXCB(skb);
	struct ieee80211_hdr *frame = (struct ieee80211_hdr *)skb->data;
	struct ieee80211_mgmt *mgmt = (struct ieee80211_mgmt *)skb->data;
	struct ssw101b_link_entry *entry = NULL;

	bool early_data = false;
	bool p2p = priv->vif && priv->vif->p2p;
	size_t hdrlen;

	hdr->flag = 0;

	if (priv->mode == NL80211_IFTYPE_UNSPECIFIED) {
		/* STA is stopped. */
		goto drop;
	}

	if (link_id && link_id <= SSW101B_MAX_STA_IN_AP_MODE) {
		entry =	&priv->link_id_db[link_id - 1];
		if (entry->status == SSW101B_LINK_SOFT &&
		    ieee80211_is_data(frame->frame_control))
			early_data = true;
		entry->timestamp = jiffies;
	} else if (p2p &&
		   ieee80211_is_action(frame->frame_control) &&
		   (mgmt->u.action.category == WLAN_CATEGORY_PUBLIC)) {
		wiphy_dbg(priv->hw->wiphy, "[RX] Going to MAP&RESET link ID\n");
		WARN_ON(work_pending(&priv->linkid_reset_work));
		memcpy(&priv->action_frame_sa[0],
		       ieee80211_get_SA(frame), ETH_ALEN);
		priv->action_linkid = 0;
		schedule_work(&priv->linkid_reset_work);
	}

	if (link_id && p2p &&
	    ieee80211_is_action(frame->frame_control) &&
	    (mgmt->u.action.category == WLAN_CATEGORY_PUBLIC)) {
		/* Link ID already exists for the ACTION frame.
		 * Reset and Remap
		 */
		WARN_ON(work_pending(&priv->linkid_reset_work));
		memcpy(&priv->action_frame_sa[0],
		       ieee80211_get_SA(frame), ETH_ALEN);
		priv->action_linkid = link_id;
		schedule_work(&priv->linkid_reset_work);
	}
	if (arg->status) {
		if (arg->status == WSM_STATUS_MICFAILURE) {
			wiphy_dbg(priv->hw->wiphy, "[RX] MIC failure.\n");
			hdr->flag |= RX_FLAG_MMIC_ERROR;
		} else if (arg->status == WSM_STATUS_NO_KEY_FOUND) {
			wiphy_dbg(priv->hw->wiphy, "[RX] No key found.\n");
			goto drop;
		} else {
			wiphy_dbg(priv->hw->wiphy, "[RX] Receive failure: %d.\n",
				  arg->status);
			goto drop;
		}
	}

	if (skb->len < sizeof(struct ieee80211_pspoll)) {
		wiphy_warn(priv->hw->wiphy, "Malformed SDU rx'ed. Size is lesser than IEEE header.\n");
		goto drop;
	}

	if (ieee80211_is_pspoll(frame->frame_control))
		if (ssw101b_handle_pspoll(priv, skb))
			goto drop;

	hdr->band = ((arg->channel_number & 0xff00) ||
		     (arg->channel_number > 14)) ?
			NL80211_BAND_5GHZ : NL80211_BAND_2GHZ;
	hdr->freq = ieee80211_channel_to_frequency(
			arg->channel_number,
			hdr->band);

	if (arg->rx_rate >= 14) {
		hdr->encoding = RX_ENC_HT;
		hdr->rate_idx = arg->rx_rate - 14;
	} else if (arg->rx_rate >= 4) {
		hdr->rate_idx = arg->rx_rate - 2;
	} else {
		hdr->rate_idx = arg->rx_rate;
	}

	hdr->signal = (s8)arg->rcpi_rssi;
	hdr->antenna = 0;

	hdrlen = ieee80211_hdrlen(frame->frame_control);

	if (WSM_RX_STATUS_ENCRYPTION(arg->flags)) {
		size_t iv_len = 0, icv_len = 0;

		hdr->flag |= RX_FLAG_DECRYPTED | RX_FLAG_IV_STRIPPED;

		/* Oops... There is no fast way to ask mac80211 about
		 * IV/ICV lengths. Even defineas are not exposed.
		 */
		switch (WSM_RX_STATUS_ENCRYPTION(arg->flags)) {
		case WSM_RX_STATUS_WEP:
			iv_len = 4 /* WEP_IV_LEN */;
			icv_len = 4 /* WEP_ICV_LEN */;
			break;
		case WSM_RX_STATUS_TKIP:
			iv_len = 8 /* TKIP_IV_LEN */;
			icv_len = 4 /* TKIP_ICV_LEN */
				+ 8 /*MICHAEL_MIC_LEN*/;
			hdr->flag |= RX_FLAG_MMIC_STRIPPED;
			break;
		case WSM_RX_STATUS_AES:
			iv_len = 8 /* CCMP_HDR_LEN */;
			icv_len = 8 /* CCMP_MIC_LEN */;
			break;
		case WSM_RX_STATUS_WAPI:
			iv_len = 18 /* WAPI_HDR_LEN */;
			icv_len = 16 /* WAPI_MIC_LEN */;
			break;
		default:
			wiphy_warn(priv->hw->wiphy, "Unknown encryption type %d\n",
				   WSM_RX_STATUS_ENCRYPTION(arg->flags));
			goto drop;
		}

		/* Firmware strips ICV in case of MIC failure. */
		if (arg->status == WSM_STATUS_MICFAILURE)
			icv_len = 0;

		if (skb->len < hdrlen + iv_len + icv_len) {
			wiphy_warn(priv->hw->wiphy, "Malformed SDU rx'ed. Size is lesser than crypto headers.\n");
			goto drop;
		}

		/* Remove IV, ICV and MIC */
		skb_trim(skb, skb->len - icv_len);
		memmove(skb->data + iv_len, skb->data, hdrlen);
		skb_pull(skb, iv_len);
	}

	hdr->mactime = 0;

	ssw101b_debug_rxed(priv);
	if (arg->flags & WSM_RX_STATUS_AGGREGATE)
		ssw101b_debug_rxed_agg(priv);

	if (ieee80211_is_action(frame->frame_control) &&
	    (arg->flags & WSM_RX_STATUS_ADDRESS1)) {
		if (ssw101b_handle_action_rx(priv, skb))
			return;
	} else if (ieee80211_is_beacon(frame->frame_control) &&
		   !arg->status && priv->vif &&
		   ether_addr_equal(ieee80211_get_SA(frame), priv->vif->bss_conf.bssid)) {
		const u8 *tim_ie;
		u8 *ies = ((struct ieee80211_mgmt *)
			  (skb->data))->u.beacon.variable;
		size_t ies_len = skb->len - (ies - (u8 *)(skb->data));

		tim_ie = cfg80211_find_ie(WLAN_EID_TIM, ies, ies_len);
		if (tim_ie && tim_ie[1] >= sizeof(struct ieee80211_tim_ie)) {
			struct ieee80211_tim_ie *tim =
				(struct ieee80211_tim_ie *)&tim_ie[2];

			if (priv->join_dtim_period != tim->dtim_period) {
				priv->join_dtim_period = tim->dtim_period;
				queue_work(priv->workqueue,
					   &priv->set_beacon_wakeup_period_work);
			}
		}

		/* Disable beacon filter once we're associated... */
		if (priv->disable_beacon_filter &&
		    (priv->vif->cfg.assoc ||
		     priv->vif->cfg.ibss_joined)) {
			priv->disable_beacon_filter = false;
			queue_work(priv->workqueue,
				   &priv->update_filtering_work);
		}
	}

	if (early_data) {
		spin_lock_bh(&priv->ps_state_lock);
		/* Double-check status with lock held */
		if (entry->status == SSW101B_LINK_SOFT)
			skb_queue_tail(&entry->rx_queue, skb);
		else
			ieee80211_rx_irqsafe(priv->hw, skb);
		spin_unlock_bh(&priv->ps_state_lock);
	} else {
		ieee80211_rx_irqsafe(priv->hw, skb);
	}
	*skb_p = NULL;

	return;

drop:
	/* TODO: update failure counters */
}

/* ******************************************************************** */
/* Security								*/

int ssw101b_alloc_key(struct ssw101b_common *priv)
{
	int idx;

	idx = ffs(~priv->key_map) - 1;
	if (idx < 0 || idx > WSM_KEY_MAX_INDEX)
		return -1;

	priv->key_map |= BIT(idx);
	priv->keys[idx].index = idx;
	return idx;
}

void ssw101b_free_key(struct ssw101b_common *priv, int idx)
{
	BUG_ON(!(priv->key_map & BIT(idx)));
	memset(&priv->keys[idx], 0, sizeof(priv->keys[idx]));
	priv->key_map &= ~BIT(idx);
}

void ssw101b_free_keys(struct ssw101b_common *priv)
{
	memset(&priv->keys, 0, sizeof(priv->keys));
	priv->key_map = 0;
}

int ssw101b_upload_keys(struct ssw101b_common *priv)
{
	int idx, ret = 0;

	for (idx = 0; idx <= WSM_KEY_MAX_INDEX; ++idx)
		if (priv->key_map & BIT(idx)) {
			ret = wsm_add_key(priv, &priv->keys[idx]);
			if (ret < 0)
				break;
		}
	return ret;
}

/* Workaround for WFD test case 6.1.10 */
void ssw101b_link_id_reset(struct work_struct *work)
{
	struct ssw101b_common *priv =
		container_of(work, struct ssw101b_common, linkid_reset_work);
	int temp_linkid;

	if (!priv->action_linkid) {
		/* In GO mode we can receive ACTION frames without a linkID */
		temp_linkid = ssw101b_alloc_link_id(priv,
						    &priv->action_frame_sa[0]);
		WARN_ON(!temp_linkid);
		if (temp_linkid) {
			/* Make sure we execute the WQ */
			flush_workqueue(priv->workqueue);
			/* Release the link ID */
			spin_lock_bh(&priv->ps_state_lock);
			priv->link_id_db[temp_linkid - 1].prev_status =
				priv->link_id_db[temp_linkid - 1].status;
			priv->link_id_db[temp_linkid - 1].status =
				SSW101B_LINK_RESET;
			spin_unlock_bh(&priv->ps_state_lock);
			wsm_lock_tx_async(priv);
			if (queue_work(priv->workqueue,
				       &priv->link_id_work) <= 0)
				wsm_unlock_tx(priv);
		}
	} else {
		spin_lock_bh(&priv->ps_state_lock);
		priv->link_id_db[priv->action_linkid - 1].prev_status =
			priv->link_id_db[priv->action_linkid - 1].status;
		priv->link_id_db[priv->action_linkid - 1].status =
			SSW101B_LINK_RESET_REMAP;
		spin_unlock_bh(&priv->ps_state_lock);
		wsm_lock_tx_async(priv);
		if (queue_work(priv->workqueue, &priv->link_id_work) <= 0)
			wsm_unlock_tx(priv);
		flush_workqueue(priv->workqueue);
	}
}

int ssw101b_find_link_id(struct ssw101b_common *priv, const u8 *mac)
{
	int i, ret = 0;

	spin_lock_bh(&priv->ps_state_lock);
	for (i = 0; i < SSW101B_MAX_STA_IN_AP_MODE; ++i) {
		if (!memcmp(mac, priv->link_id_db[i].mac, ETH_ALEN) &&
		    priv->link_id_db[i].status) {
			priv->link_id_db[i].timestamp = jiffies;
			ret = i + 1;
			break;
		}
	}
	spin_unlock_bh(&priv->ps_state_lock);
	return ret;
}

int ssw101b_alloc_link_id(struct ssw101b_common *priv, const u8 *mac)
{
	int i, ret = 0;
	unsigned long max_inactivity = 0;
	unsigned long now = jiffies;

	spin_lock_bh(&priv->ps_state_lock);
	for (i = 0; i < SSW101B_MAX_STA_IN_AP_MODE; ++i) {
		if (!priv->link_id_db[i].status) {
			ret = i + 1;
			break;
		} else if (priv->link_id_db[i].status != SSW101B_LINK_HARD &&
			   !priv->tx_queue_stats.link_map_cache[i + 1]) {
			unsigned long inactivity =
				now - priv->link_id_db[i].timestamp;
			if (inactivity < max_inactivity)
				continue;
			max_inactivity = inactivity;
			ret = i + 1;
		}
	}
	if (ret) {
		struct ssw101b_link_entry *entry = &priv->link_id_db[ret - 1];

		wiphy_dbg(priv->hw->wiphy, "[AP] STA added, link_id: %d\n", ret);
		entry->status = SSW101B_LINK_RESERVE;
		memcpy(&entry->mac, mac, ETH_ALEN);
		memset(&entry->buffered, 0, SSW101B_MAX_TID);
		skb_queue_head_init(&entry->rx_queue);
		wsm_lock_tx_async(priv);
		if (queue_work(priv->workqueue, &priv->link_id_work) <= 0)
			wsm_unlock_tx(priv);
	} else {
		wiphy_info(priv->hw->wiphy,
			   "[AP] Early: no more link IDs available.\n");
	}

	spin_unlock_bh(&priv->ps_state_lock);
	return ret;
}

void ssw101b_link_id_work(struct work_struct *work)
{
	struct ssw101b_common *priv =
		container_of(work, struct ssw101b_common, link_id_work);
	wsm_flush_tx(priv);
	ssw101b_link_id_gc_work(&priv->link_id_gc_work.work);
	wsm_unlock_tx(priv);
}

void ssw101b_link_id_gc_work(struct work_struct *work)
{
	struct ssw101b_common *priv =
		container_of(work, struct ssw101b_common, link_id_gc_work.work);
	struct wsm_map_link unmap_link = {
		.unmap = 1,
	};
	struct wsm_map_link map_link = {
		.link_id = 0,
	};
	unsigned long now = jiffies;
	unsigned long next_gc = -1;
	long ttl;
	bool need_reset;
	u32 mask;
	int i;

	if (priv->join_status != SSW101B_JOIN_STATUS_AP)
		return;

	wsm_lock_tx(priv);
	spin_lock_bh(&priv->ps_state_lock);
	for (i = 0; i < SSW101B_MAX_STA_IN_AP_MODE; ++i) {
		need_reset = false;
		mask = BIT(i + 1);
		if (priv->link_id_db[i].status == SSW101B_LINK_RESERVE ||
		    (priv->link_id_db[i].status == SSW101B_LINK_HARD &&
		     !(priv->link_id_map & mask))) {
			if (priv->link_id_map & mask) {
				priv->sta_asleep_mask &= ~mask;
				priv->pspoll_mask &= ~mask;
				need_reset = true;
			}
			priv->link_id_map |= mask;
			if (priv->link_id_db[i].status != SSW101B_LINK_HARD)
				priv->link_id_db[i].status = SSW101B_LINK_SOFT;
			memcpy(map_link.mac_addr, priv->link_id_db[i].mac,
			       ETH_ALEN);
			spin_unlock_bh(&priv->ps_state_lock);
			if (need_reset) {
				unmap_link.link_id = i + 1;
				memcpy(unmap_link.mac_addr,
				       priv->link_id_db[i].mac, ETH_ALEN);
				wsm_map_link(priv, &unmap_link);
			}
			map_link.link_id = i + 1;
			wsm_map_link(priv, &map_link);
			next_gc = min(next_gc, SSW101B_LINK_ID_GC_TIMEOUT);
			spin_lock_bh(&priv->ps_state_lock);
		} else if (priv->link_id_db[i].status == SSW101B_LINK_SOFT) {
			ttl = priv->link_id_db[i].timestamp - now +
					SSW101B_LINK_ID_GC_TIMEOUT;
			if (ttl <= 0) {
				need_reset = true;
				priv->link_id_db[i].status = SSW101B_LINK_OFF;
				priv->link_id_map &= ~mask;
				priv->sta_asleep_mask &= ~mask;
				priv->pspoll_mask &= ~mask;
				eth_zero_addr(map_link.mac_addr);
				unmap_link.link_id = i + 1;
				memcpy(unmap_link.mac_addr,
				       priv->link_id_db[i].mac, ETH_ALEN);
				spin_unlock_bh(&priv->ps_state_lock);
				wsm_map_link(priv, &unmap_link);
				spin_lock_bh(&priv->ps_state_lock);
			} else {
				next_gc = min_t(unsigned long, next_gc, ttl);
			}
		} else if (priv->link_id_db[i].status == SSW101B_LINK_RESET ||
				priv->link_id_db[i].status ==
				SSW101B_LINK_RESET_REMAP) {
			int status = priv->link_id_db[i].status;

			priv->link_id_db[i].status =
					priv->link_id_db[i].prev_status;
			priv->link_id_db[i].timestamp = now;
			unmap_link.link_id = i + 1;
			memcpy(unmap_link.mac_addr, priv->link_id_db[i].mac,
			       ETH_ALEN);
			spin_unlock_bh(&priv->ps_state_lock);
			wsm_map_link(priv, &unmap_link);
			if (status == SSW101B_LINK_RESET_REMAP) {
				memcpy(map_link.mac_addr,
				       priv->link_id_db[i].mac,
				       ETH_ALEN);
				map_link.link_id = i + 1;
				wsm_map_link(priv, &map_link);
				next_gc = min(next_gc,
					      SSW101B_LINK_ID_GC_TIMEOUT);
			}
			spin_lock_bh(&priv->ps_state_lock);
		}
		if (need_reset) {
			skb_queue_purge(&priv->link_id_db[i].rx_queue);
			wiphy_dbg(priv->hw->wiphy, "[AP] STA removed, link_id: %d\n",
				  unmap_link.link_id);
		}
	}
	spin_unlock_bh(&priv->ps_state_lock);
	if (next_gc != -1)
		queue_delayed_work(priv->workqueue,
				   &priv->link_id_gc_work, next_gc);
	wsm_unlock_tx(priv);
}
