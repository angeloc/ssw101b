/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Mac80211 STA interface for ST-Ericsson CW1200 mac80211 drivers
 *
 * Copyright (c) 2010, ST-Ericsson
 * Author: Dmitry Tarnyagin <dmitry.tarnyagin@lockless.no>
 */

#ifndef STA_H_INCLUDED
#define STA_H_INCLUDED

/* ******************************************************************** */
/* mac80211 API								*/

int ssw101b_start(struct ieee80211_hw *dev);
void ssw101b_stop(struct ieee80211_hw *dev, bool suspend);
int ssw101b_add_interface(struct ieee80211_hw *dev,
			 struct ieee80211_vif *vif);
void ssw101b_remove_interface(struct ieee80211_hw *dev,
			     struct ieee80211_vif *vif);
int ssw101b_change_interface(struct ieee80211_hw *dev,
			    struct ieee80211_vif *vif,
			    enum nl80211_iftype new_type,
			    bool p2p);
int ssw101b_config(struct ieee80211_hw *dev, int radio_idx, u32 changed);
void ssw101b_configure_filter(struct ieee80211_hw *dev,
			     unsigned int changed_flags,
			     unsigned int *total_flags,
			     u64 multicast);
int ssw101b_conf_tx(struct ieee80211_hw *dev, struct ieee80211_vif *vif,
		   unsigned int link_id, u16 queue,
		   const struct ieee80211_tx_queue_params *params);
int ssw101b_get_stats(struct ieee80211_hw *dev,
		     struct ieee80211_low_level_stats *stats);
int ssw101b_set_key(struct ieee80211_hw *dev, enum set_key_cmd cmd,
		   struct ieee80211_vif *vif, struct ieee80211_sta *sta,
		   struct ieee80211_key_conf *key);

int ssw101b_set_rts_threshold(struct ieee80211_hw *hw, int radio_idx,
			     u32 value);

void ssw101b_flush(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
		  u32 queues, bool drop);

u64 ssw101b_prepare_multicast(struct ieee80211_hw *hw,
			     struct netdev_hw_addr_list *mc_list);

int ssw101b_set_pm(struct ssw101b_common *priv, const struct wsm_set_pm *arg);

/* ******************************************************************** */
/* WSM callbacks							*/

void ssw101b_join_complete_cb(struct ssw101b_common *priv,
				struct wsm_join_complete *arg);

/* ******************************************************************** */
/* WSM events								*/

void ssw101b_free_event_queue(struct ssw101b_common *priv);
void ssw101b_event_handler(struct work_struct *work);
void ssw101b_bss_loss_work(struct work_struct *work);
void ssw101b_bss_params_work(struct work_struct *work);
void ssw101b_keep_alive_work(struct work_struct *work);
void ssw101b_tx_failure_work(struct work_struct *work);

void __ssw101b_cqm_bssloss_sm(struct ssw101b_common *priv, int init, int good,
			     int bad);
static inline void ssw101b_cqm_bssloss_sm(struct ssw101b_common *priv,
					 int init, int good, int bad)
{
	spin_lock(&priv->bss_loss_lock);
	__ssw101b_cqm_bssloss_sm(priv, init, good, bad);
	spin_unlock(&priv->bss_loss_lock);
}

/* ******************************************************************** */
/* Internal API								*/

int ssw101b_setup_mac(struct ssw101b_common *priv);
void ssw101b_join_timeout(struct work_struct *work);
void ssw101b_unjoin_work(struct work_struct *work);
void ssw101b_join_complete_work(struct work_struct *work);
void ssw101b_wep_key_work(struct work_struct *work);
void ssw101b_update_listening(struct ssw101b_common *priv, bool enabled);
void ssw101b_update_filtering(struct ssw101b_common *priv);
void ssw101b_update_filtering_work(struct work_struct *work);
void ssw101b_set_beacon_wakeup_period_work(struct work_struct *work);
int ssw101b_enable_listening(struct ssw101b_common *priv);
int ssw101b_disable_listening(struct ssw101b_common *priv);
int ssw101b_set_uapsd_param(struct ssw101b_common *priv,
				const struct wsm_edca_params *arg);
void ssw101b_ba_work(struct work_struct *work);
void ssw101b_ba_timer(unsigned long arg);

/* AP stuffs */
int ssw101b_set_tim(struct ieee80211_hw *dev, struct ieee80211_sta *sta,
		   bool set);
int ssw101b_sta_add(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
		   struct ieee80211_sta *sta);
int ssw101b_sta_remove(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
		      struct ieee80211_sta *sta);
void ssw101b_sta_notify(struct ieee80211_hw *dev, struct ieee80211_vif *vif,
		       enum sta_notify_cmd notify_cmd,
		       struct ieee80211_sta *sta);
void ssw101b_bss_info_changed(struct ieee80211_hw *dev,
			     struct ieee80211_vif *vif,
			     struct ieee80211_bss_conf *info,
			     u64 changed);
int ssw101b_ampdu_action(struct ieee80211_hw *hw,
			struct ieee80211_vif *vif,
			struct ieee80211_ampdu_params *params);

void ssw101b_suspend_resume(struct ssw101b_common *priv,
			  struct wsm_suspend_resume *arg);
void ssw101b_set_tim_work(struct work_struct *work);
void ssw101b_set_cts_work(struct work_struct *work);
void ssw101b_multicast_start_work(struct work_struct *work);
void ssw101b_multicast_stop_work(struct work_struct *work);
void ssw101b_mcast_timeout(struct timer_list *t);

#endif
