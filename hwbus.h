/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Common hwbus abstraction layer interface for ssw101b wireless driver
 *
 * Copyright (c) 2010, ST-Ericsson
 * Author: Dmitry Tarnyagin <dmitry.tarnyagin@lockless.no>
 */

#ifndef SSW101B_HWBUS_H
#define SSW101B_HWBUS_H

struct hwbus_priv;

void ssw101b_irq_handler(struct ssw101b_common *priv);

/* This MUST be wrapped with hwbus_ops->lock/unlock! */
int __ssw101b_irq_enable(struct ssw101b_common *priv, int enable);

struct hwbus_ops {
	int (*hwbus_memcpy_fromio)(struct hwbus_priv *self, unsigned int addr,
					void *dst, int count);
	int (*hwbus_memcpy_toio)(struct hwbus_priv *self, unsigned int addr,
					const void *src, int count);
	void (*lock)(struct hwbus_priv *self);
	void (*unlock)(struct hwbus_priv *self);
	size_t (*align_size)(struct hwbus_priv *self, size_t size);
	int (*power_mgmt)(struct hwbus_priv *self, bool suspend);
};

#endif /* SSW101B_HWBUS_H */
