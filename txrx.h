/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Datapath interface for ST-Ericsson CW1200 mac80211 drivers
 *
 * Copyright (c) 2010, ST-Ericsson
 * Author: Dmitry Tarnyagin <dmitry.tarnyagin@lockless.no>
 */

#ifndef SSW101B_TXRX_H
#define SSW101B_TXRX_H

#include <linux/list.h>

/* extern */ struct ieee80211_hw;
/* extern */ struct sk_buff;
/* extern */ struct wsm_tx;
/* extern */ struct wsm_rx;
/* extern */ struct wsm_tx_confirm;
/* extern */ struct ssw101b_txpriv;

/* ******************************************************************** */
/* TX implementation							*/

/* Indexes in the bitrate table of the band */
#define SSW101B_CCK_RATES	0x0000000f
#define SSW101B_FIRST_OFDM_RATE	4

u32 ssw101b_rate_mask_to_wsm(struct ssw101b_common *priv,
			       u32 rates);
void ssw101b_tx(struct ieee80211_hw *dev,
	       struct ieee80211_tx_control *control,
	       struct sk_buff *skb);
void ssw101b_skb_dtor(struct ssw101b_common *priv,
		     struct sk_buff *skb,
		     const struct ssw101b_txpriv *txpriv);

/* ******************************************************************** */
/* WSM callbacks							*/

void ssw101b_tx_confirm_cb(struct ssw101b_common *priv,
			  int link_id,
			  struct wsm_tx_confirm *arg);
void ssw101b_rx_cb(struct ssw101b_common *priv,
		  struct wsm_rx *arg,
		  int link_id,
		  struct sk_buff **skb_p);

/* ******************************************************************** */
/* Timeout								*/

void ssw101b_tx_timeout(struct work_struct *work);

/* ******************************************************************** */
/* Security								*/
int ssw101b_alloc_key(struct ssw101b_common *priv);
void ssw101b_free_key(struct ssw101b_common *priv, int idx);
void ssw101b_free_keys(struct ssw101b_common *priv);
int ssw101b_upload_keys(struct ssw101b_common *priv);

/* ******************************************************************** */
/* Workaround for WFD test case 6.1.10					*/
void ssw101b_link_id_reset(struct work_struct *work);

#define SSW101B_LINK_ID_GC_TIMEOUT ((unsigned long)(10 * HZ))

int ssw101b_find_link_id(struct ssw101b_common *priv, const u8 *mac);
int ssw101b_alloc_link_id(struct ssw101b_common *priv, const u8 *mac);
void ssw101b_link_id_work(struct work_struct *work);
void ssw101b_link_id_gc_work(struct work_struct *work);


#endif /* SSW101B_TXRX_H */
