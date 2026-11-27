/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Firmware API of the SigmaStar SSW101B mac80211 driver
 *
 * Copyright (c) 2026 Angelo Compagnucci <angelo.compagnucci@gmail.com>
 */

#ifndef SSW101B_FWIO_H
#define SSW101B_FWIO_H

struct ssw101b_common;

#define SSW101B_FIRMWARE	"ssw101b/ssw101b-usb.bin"

int ssw101b_load_firmware(struct ssw101b_common *priv);
void ssw101b_stop_firmware(struct ssw101b_common *priv);

#endif /* SSW101B_FWIO_H */
