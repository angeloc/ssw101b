/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Device handling thread interface for mac80211 ST-Ericsson CW1200 drivers
 *
 * Copyright (c) 2010, ST-Ericsson
 * Author: Dmitry Tarnyagin <dmitry.tarnyagin@lockless.no>
 */

#ifndef SSW101B_BH_H
#define SSW101B_BH_H

/* extern */ struct ssw101b_common;

int ssw101b_register_bh(struct ssw101b_common *priv);
void ssw101b_unregister_bh(struct ssw101b_common *priv);
void ssw101b_bh_rx_wakeup(struct ssw101b_common *priv);
void ssw101b_bh_wakeup(struct ssw101b_common *priv);
int wsm_release_tx_buffer(struct ssw101b_common *priv, int count);

#endif /* SSW101B_BH_H */
