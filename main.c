// SPDX-License-Identifier: GPL-2.0-only
/*
 * mac80211 glue code for mac80211 ST-Ericsson CW1200 drivers
 *
 * Copyright (c) 2010, ST-Ericsson
 * Author: Dmitry Tarnyagin <dmitry.tarnyagin@lockless.no>
 *
 * Based on:
 * Copyright (c) 2006, Michael Wu <flamingice@sourmilk.net>
 * Copyright (c) 2007-2009, Christian Lamparter <chunkeey@web.de>
 * Copyright 2008, Johannes Berg <johannes@sipsolutions.net>
 *
 * Based on:
 * - the islsm (softmac prism54) driver, which is:
 *   Copyright 2004-2006 Jean-Baptiste Note <jbnote@gmail.com>, et al.
 * - stlc45xx driver
 *   Copyright (C) 2008 Nokia Corporation and/or its subsidiary(-ies).
 */

#include <linux/module.h>
#include <linux/firmware.h>
#include <linux/etherdevice.h>
#include <linux/vmalloc.h>
#include <linux/random.h>
#include <linux/sched.h>
#include <net/mac80211.h>

#include "ssw101b.h"
#include "txrx.h"
#include "fwio.h"
#include "bh.h"
#include "sta.h"
#include "scan.h"
#include "debug.h"
#include "usb.h"

MODULE_AUTHOR("Dmitry Tarnyagin <dmitry.tarnyagin@lockless.no>");
MODULE_AUTHOR("Angelo Compagnucci <angelo.compagnucci@gmail.com>");
MODULE_DESCRIPTION("SigmaStar SSW101B USB Wi-Fi driver");
MODULE_LICENSE("GPL");

#define RATETAB_ENT(_rate, _rateid, _flags)		\
	{						\
		.bitrate	= (_rate),		\
		.hw_value	= (_rateid),		\
		.flags		= (_flags),		\
	}

static struct ieee80211_rate ssw101b_rates[] = {
	RATETAB_ENT(10,  0,   0),
	RATETAB_ENT(20,  1,   0),
	RATETAB_ENT(55,  2,   0),
	RATETAB_ENT(110, 3,   0),
	RATETAB_ENT(60,  6,  0),
	RATETAB_ENT(90,  7,  0),
	RATETAB_ENT(120, 8,  0),
	RATETAB_ENT(180, 9,  0),
	RATETAB_ENT(240, 10, 0),
	RATETAB_ENT(360, 11, 0),
	RATETAB_ENT(480, 12, 0),
	RATETAB_ENT(540, 13, 0),
};

static struct ieee80211_rate ssw101b_mcs_rates[] = {
	RATETAB_ENT(65,  14, IEEE80211_TX_RC_MCS),
	RATETAB_ENT(130, 15, IEEE80211_TX_RC_MCS),
	RATETAB_ENT(195, 16, IEEE80211_TX_RC_MCS),
	RATETAB_ENT(260, 17, IEEE80211_TX_RC_MCS),
	RATETAB_ENT(390, 18, IEEE80211_TX_RC_MCS),
	RATETAB_ENT(520, 19, IEEE80211_TX_RC_MCS),
	RATETAB_ENT(585, 20, IEEE80211_TX_RC_MCS),
	RATETAB_ENT(650, 21, IEEE80211_TX_RC_MCS),
};

#define ssw101b_g_rates		(ssw101b_rates + 0)
#define ssw101b_g_rates_size	(ARRAY_SIZE(ssw101b_rates))
#define ssw101b_n_rates		(ssw101b_mcs_rates)
#define ssw101b_n_rates_size	(ARRAY_SIZE(ssw101b_mcs_rates))


#define CHAN2G(_channel, _freq, _flags) {			\
	.band			= NL80211_BAND_2GHZ,		\
	.center_freq		= (_freq),			\
	.hw_value		= (_channel),			\
	.flags			= (_flags),			\
	.max_antenna_gain	= 0,				\
	.max_power		= 30,				\
}

static struct ieee80211_channel ssw101b_2ghz_chantable[] = {
	CHAN2G(1, 2412, 0),
	CHAN2G(2, 2417, 0),
	CHAN2G(3, 2422, 0),
	CHAN2G(4, 2427, 0),
	CHAN2G(5, 2432, 0),
	CHAN2G(6, 2437, 0),
	CHAN2G(7, 2442, 0),
	CHAN2G(8, 2447, 0),
	CHAN2G(9, 2452, 0),
	CHAN2G(10, 2457, 0),
	CHAN2G(11, 2462, 0),
	CHAN2G(12, 2467, 0),
	CHAN2G(13, 2472, 0),
	CHAN2G(14, 2484, 0),
};

static struct ieee80211_supported_band ssw101b_band_2ghz = {
	.channels = ssw101b_2ghz_chantable,
	.n_channels = ARRAY_SIZE(ssw101b_2ghz_chantable),
	.bitrates = ssw101b_g_rates,
	.n_bitrates = ssw101b_g_rates_size,
	.ht_cap = {
		.cap = IEEE80211_HT_CAP_GRN_FLD |
			(1 << IEEE80211_HT_CAP_RX_STBC_SHIFT) |
			IEEE80211_HT_CAP_MAX_AMSDU,
		.ht_supported = 1,
		.ampdu_factor = IEEE80211_HT_MAX_AMPDU_8K,
		.ampdu_density = IEEE80211_HT_MPDU_DENSITY_NONE,
		.mcs = {
			.rx_mask[0] = 0xFF,
			.rx_highest = __cpu_to_le16(0x41),
			.tx_params = IEEE80211_HT_MCS_TX_DEFINED,
		},
	},
};

static const unsigned long ssw101b_ttl[] = {
	1 * HZ,	/* VO */
	2 * HZ,	/* VI */
	5 * HZ, /* BE */
	10 * HZ	/* BK */
};

static const struct ieee80211_ops ssw101b_ops = {
	.add_chanctx = ieee80211_emulate_add_chanctx,
	.remove_chanctx = ieee80211_emulate_remove_chanctx,
	.change_chanctx = ieee80211_emulate_change_chanctx,
	.switch_vif_chanctx = ieee80211_emulate_switch_vif_chanctx,
	.start			= ssw101b_start,
	.stop			= ssw101b_stop,
	.add_interface		= ssw101b_add_interface,
	.remove_interface	= ssw101b_remove_interface,
	.change_interface	= ssw101b_change_interface,
	.tx			= ssw101b_tx,
	.wake_tx_queue		= ieee80211_handle_wake_tx_queue,
	.hw_scan		= ssw101b_hw_scan,
	.set_tim		= ssw101b_set_tim,
	.sta_notify		= ssw101b_sta_notify,
	.sta_add		= ssw101b_sta_add,
	.sta_remove		= ssw101b_sta_remove,
	.set_key		= ssw101b_set_key,
	.set_rts_threshold	= ssw101b_set_rts_threshold,
	.config			= ssw101b_config,
	.bss_info_changed	= ssw101b_bss_info_changed,
	.prepare_multicast	= ssw101b_prepare_multicast,
	.configure_filter	= ssw101b_configure_filter,
	.conf_tx		= ssw101b_conf_tx,
	.get_stats		= ssw101b_get_stats,
	.ampdu_action		= ssw101b_ampdu_action,
	.flush			= ssw101b_flush,
	/* Intentionally not offloaded:					*/
	/*.channel_switch	= ssw101b_channel_switch,		*/
	/*.remain_on_channel	= ssw101b_remain_on_channel,		*/
	/*.cancel_remain_on_channel = ssw101b_cancel_remain_on_channel,	*/
};

static int ssw101b_ba_rx_tids = -1;
static int ssw101b_ba_tx_tids = -1;
module_param(ssw101b_ba_rx_tids, int, 0644);
module_param(ssw101b_ba_tx_tids, int, 0644);
MODULE_PARM_DESC(ssw101b_ba_rx_tids, "Block ACK RX TIDs");
MODULE_PARM_DESC(ssw101b_ba_tx_tids, "Block ACK TX TIDs");

static struct ieee80211_hw *ssw101b_init_common(void)
{
	int i, band;
	struct ieee80211_hw *hw;
	struct ssw101b_common *priv;

	hw = ieee80211_alloc_hw(sizeof(struct ssw101b_common), &ssw101b_ops);
	if (!hw)
		return NULL;

	priv = hw->priv;
	priv->hw = hw;
	priv->mode = NL80211_IFTYPE_UNSPECIFIED;
	priv->rates = ssw101b_rates; /* TODO: fetch from FW */
	priv->mcs_rates = ssw101b_n_rates;
	if (ssw101b_ba_rx_tids != -1)
		priv->ba_rx_tid_mask = ssw101b_ba_rx_tids;
	else
		priv->ba_rx_tid_mask = 0xFF; /* Enable RX BLKACK for all TIDs */
	if (ssw101b_ba_tx_tids != -1)
		priv->ba_tx_tid_mask = ssw101b_ba_tx_tids;
	else
		priv->ba_tx_tid_mask = 0xff; /* Enable TX BLKACK for all TIDs */

	ieee80211_hw_set(hw, NEED_DTIM_BEFORE_ASSOC);
	ieee80211_hw_set(hw, TX_AMPDU_SETUP_IN_HW);
	ieee80211_hw_set(hw, AMPDU_AGGREGATION);
	ieee80211_hw_set(hw, CONNECTION_MONITOR);
	ieee80211_hw_set(hw, REPORTS_TX_ACK_STATUS);
	ieee80211_hw_set(hw, SUPPORTS_DYNAMIC_PS);
	ieee80211_hw_set(hw, SIGNAL_DBM);
	ieee80211_hw_set(hw, SUPPORTS_PS);

	hw->wiphy->interface_modes = BIT(NL80211_IFTYPE_STATION) |
					  BIT(NL80211_IFTYPE_ADHOC) |
					  BIT(NL80211_IFTYPE_AP) |
					  BIT(NL80211_IFTYPE_MESH_POINT) |
					  BIT(NL80211_IFTYPE_P2P_CLIENT) |
					  BIT(NL80211_IFTYPE_P2P_GO);

	hw->wiphy->flags |= WIPHY_FLAG_AP_UAPSD;

	hw->queues = 4;

	priv->rts_threshold = -1;

	hw->max_rates = 8;
	hw->max_rate_tries = 15;
	hw->extra_tx_headroom = WSM_TX_EXTRA_HEADROOM +
		8;  /* TKIP IV */

	hw->sta_data_size = sizeof(struct ssw101b_sta_priv);

	hw->wiphy->bands[NL80211_BAND_2GHZ] = &ssw101b_band_2ghz;

	/* Channel params have to be cleared before registering wiphy again */
	for (band = 0; band < NUM_NL80211_BANDS; band++) {
		struct ieee80211_supported_band *sband = hw->wiphy->bands[band];
		if (!sband)
			continue;
		for (i = 0; i < sband->n_channels; i++) {
			sband->channels[i].flags = 0;
			sband->channels[i].max_antenna_gain = 0;
			sband->channels[i].max_power = 30;
		}
	}

	hw->wiphy->max_scan_ssids = 2;
	hw->wiphy->max_scan_ie_len = IEEE80211_MAX_DATA_LEN;

	mutex_init(&priv->wsm_cmd_mux);
	mutex_init(&priv->conf_mutex);
	priv->workqueue = create_singlethread_workqueue("ssw101b_wq");
	if (!priv->workqueue) {
		ieee80211_free_hw(hw);
		return NULL;
	}

	sema_init(&priv->scan.lock, 1);
	INIT_WORK(&priv->scan.work, ssw101b_scan_work);
	INIT_DELAYED_WORK(&priv->scan.probe_work, ssw101b_probe_work);
	INIT_DELAYED_WORK(&priv->scan.timeout, ssw101b_scan_timeout);
	INIT_DELAYED_WORK(&priv->join_timeout, ssw101b_join_timeout);
	INIT_WORK(&priv->unjoin_work, ssw101b_unjoin_work);
	INIT_WORK(&priv->join_complete_work, ssw101b_join_complete_work);
	INIT_WORK(&priv->wep_key_work, ssw101b_wep_key_work);
	INIT_WORK(&priv->tx_policy_upload_work, tx_policy_upload_work);
	spin_lock_init(&priv->event_queue_lock);
	INIT_LIST_HEAD(&priv->event_queue);
	INIT_WORK(&priv->event_handler, ssw101b_event_handler);
	INIT_DELAYED_WORK(&priv->bss_loss_work, ssw101b_bss_loss_work);
	INIT_WORK(&priv->bss_params_work, ssw101b_bss_params_work);
	spin_lock_init(&priv->bss_loss_lock);
	spin_lock_init(&priv->ps_state_lock);
	INIT_WORK(&priv->set_cts_work, ssw101b_set_cts_work);
	INIT_WORK(&priv->set_tim_work, ssw101b_set_tim_work);
	INIT_WORK(&priv->multicast_start_work, ssw101b_multicast_start_work);
	INIT_WORK(&priv->multicast_stop_work, ssw101b_multicast_stop_work);
	INIT_WORK(&priv->link_id_work, ssw101b_link_id_work);
	INIT_DELAYED_WORK(&priv->link_id_gc_work, ssw101b_link_id_gc_work);
	INIT_WORK(&priv->linkid_reset_work, ssw101b_link_id_reset);
	INIT_WORK(&priv->update_filtering_work, ssw101b_update_filtering_work);
	INIT_WORK(&priv->set_beacon_wakeup_period_work,
		  ssw101b_set_beacon_wakeup_period_work);
	timer_setup(&priv->mcast_timeout, ssw101b_mcast_timeout, 0);

	if (ssw101b_queue_stats_init(&priv->tx_queue_stats,
				    SSW101B_LINK_ID_MAX,
				    ssw101b_skb_dtor,
				    priv)) {
		destroy_workqueue(priv->workqueue);
		ieee80211_free_hw(hw);
		return NULL;
	}

	for (i = 0; i < 4; ++i) {
		if (ssw101b_queue_init(&priv->tx_queue[i],
				      &priv->tx_queue_stats, i, 16,
				      ssw101b_ttl[i])) {
			for (; i > 0; i--)
				ssw101b_queue_deinit(&priv->tx_queue[i - 1]);
			ssw101b_queue_stats_deinit(&priv->tx_queue_stats);
			destroy_workqueue(priv->workqueue);
			ieee80211_free_hw(hw);
			return NULL;
		}
	}

	init_waitqueue_head(&priv->channel_switch_done);
	init_waitqueue_head(&priv->wsm_cmd_wq);
	init_waitqueue_head(&priv->wsm_startup_done);
	init_waitqueue_head(&priv->ps_mode_switch_done);
	skb_queue_head_init(&priv->rx_queue);
	wsm_buf_init(&priv->wsm_cmd_buf);
	spin_lock_init(&priv->wsm_cmd.lock);
	priv->wsm_cmd.done = 1;
	tx_policy_init(priv);

	return hw;
}

static void ssw101b_free_common(struct ieee80211_hw *dev)
{
	struct ssw101b_common *priv = dev->priv;
	int i;

	mutex_destroy(&priv->conf_mutex);
	mutex_destroy(&priv->wsm_cmd_mux);

	wsm_buf_deinit(&priv->wsm_cmd_buf);

	destroy_workqueue(priv->workqueue);

	for (i = 0; i < 4; ++i)
		ssw101b_queue_deinit(&priv->tx_queue[i]);

	ssw101b_queue_stats_deinit(&priv->tx_queue_stats);

	ieee80211_free_hw(dev);
}

/* The MAC address is in the efuse of the chip and the firmware reads it */
static void ssw101b_read_mac_address(struct ssw101b_common *priv)
{
	u8 addr[ETH_ALEN] = {};
	int ret;

	ret = wsm_read_mib(priv, WSM_MIB_ID_MAC_ADDRESS_FROM_EFUSE, addr,
			   sizeof(addr));
	if (ret || !is_valid_ether_addr(addr)) {
		eth_random_addr(addr);
		dev_warn(priv->pdev,
			 "no MAC address in the efuse, using random address %pM\n",
			 addr);
	}

	SET_IEEE80211_PERM_ADDR(priv->hw, addr);
}

int ssw101b_core_probe(struct ssw101b_usb *usb, struct device *pdev,
		       struct ssw101b_common **core)
{
	struct wsm_operational_mode mode = {
		.power_mode = wsm_power_mode_quiescent,
		.disable_more_flag_usage = true,
	};
	struct ssw101b_common *priv;
	struct ieee80211_hw *dev;
	int err;

	dev = ssw101b_init_common();
	if (!dev)
		return -ENOMEM;

	priv = dev->priv;
	priv->usb = usb;
	priv->pdev = pdev;
	SET_IEEE80211_DEV(priv->hw, pdev);

	/* Pass struct ssw101b_common back up */
	*core = priv;

	err = ssw101b_register_bh(priv);
	if (err)
		goto err_free;

	err = ssw101b_load_firmware(priv);
	if (err)
		goto err_bh;

	if (wait_event_timeout(priv->wsm_startup_done, priv->firmware_ready,
			       3 * HZ) <= 0) {
		dev_err(pdev, "the firmware did not start\n");
		err = -ETIMEDOUT;
		goto err_stop;
	}

	err = wsm_firmware_check(priv);
	if (err)
		goto err_stop;

	/* Set low-power mode. */
	err = wsm_set_operational_mode(priv, &mode);
	if (err)
		goto err_stop;

	ssw101b_read_mac_address(priv);

	err = ieee80211_register_hw(dev);
	if (err) {
		dev_err(pdev, "cannot register the device: %d\n", err);
		goto err_stop;
	}

	ssw101b_debug_init(priv);

	return 0;

err_stop:
	ssw101b_stop_firmware(priv);
err_bh:
	ssw101b_unregister_bh(priv);
	ssw101b_usb_stop(priv);
err_free:
	ssw101b_free_common(dev);
	*core = NULL;
	return err;
}

void ssw101b_core_release(struct ssw101b_common *priv, bool unplugged)
{
	/* Nobody answers any more: do not wait for the device */
	if (unplugged)
		priv->bh_error = 1;

	ssw101b_debug_release(priv);
	ieee80211_unregister_hw(priv->hw);

	timer_delete_sync(&priv->mcast_timeout);
	ssw101b_unregister_bh(priv);
	if (!unplugged)
		ssw101b_stop_firmware(priv);
	ssw101b_usb_stop(priv);

	ssw101b_free_common(priv->hw);
}
