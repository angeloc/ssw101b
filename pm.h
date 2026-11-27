/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Mac80211 power management interface for ST-Ericsson CW1200 mac80211 drivers
 *
 * Copyright (c) 2011, ST-Ericsson
 * Author: Dmitry Tarnyagin <dmitry.tarnyagin@lockless.no>
 */

#ifndef PM_H_INCLUDED
#define PM_H_INCLUDED

/* ******************************************************************** */
/* mac80211 API								*/

/* extern */  struct ssw101b_common;
/* private */ struct ssw101b_suspend_state;

struct ssw101b_pm_state {
	struct ssw101b_suspend_state *suspend_state;
	struct timer_list stay_awake;
	struct platform_device *pm_dev;
	spinlock_t lock; /* Protect access */
};

#ifdef CONFIG_PM
int ssw101b_pm_init(struct ssw101b_pm_state *pm,
		    struct ssw101b_common *priv);
void ssw101b_pm_deinit(struct ssw101b_pm_state *pm);
int ssw101b_wow_suspend(struct ieee80211_hw *hw,
		       struct cfg80211_wowlan *wowlan);
int ssw101b_can_suspend(struct ssw101b_common *priv);
int ssw101b_wow_resume(struct ieee80211_hw *hw);
void ssw101b_pm_stay_awake(struct ssw101b_pm_state *pm,
			  unsigned long tmo);
#else
static inline void ssw101b_pm_stay_awake(struct ssw101b_pm_state *pm,
					unsigned long tmo)
{
}
static inline int ssw101b_can_suspend(struct ssw101b_common *priv)
{
	return 0;
}
#endif
#endif
