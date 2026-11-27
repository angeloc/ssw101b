/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * O(1) TX queue with built-in allocator for ST-Ericsson CW1200 drivers
 *
 * Copyright (c) 2010, ST-Ericsson
 * Author: Dmitry Tarnyagin <dmitry.tarnyagin@lockless.no>
 */

#ifndef SSW101B_QUEUE_H_INCLUDED
#define SSW101B_QUEUE_H_INCLUDED

/* private */ struct ssw101b_queue_item;

/* extern */ struct sk_buff;
/* extern */ struct wsm_tx;
/* extern */ struct ssw101b_common;
/* extern */ struct ieee80211_tx_queue_stats;
/* extern */ struct ssw101b_txpriv;

/* forward */ struct ssw101b_queue_stats;

typedef void (*ssw101b_queue_skb_dtor_t)(struct ssw101b_common *priv,
					struct sk_buff *skb,
					const struct ssw101b_txpriv *txpriv);

struct ssw101b_queue {
	struct ssw101b_queue_stats *stats;
	size_t			capacity;
	size_t			num_queued;
	size_t			num_pending;
	size_t			num_sent;
	struct ssw101b_queue_item *pool;
	struct list_head	queue;
	struct list_head	free_pool;
	struct list_head	pending;
	int			tx_locked_cnt;
	int			*link_map_cache;
	bool			overfull;
	spinlock_t		lock; /* Protect queue entry */
	u8			queue_id;
	u8			generation;
	struct timer_list	gc;
	unsigned long		ttl;
};

struct ssw101b_queue_stats {
	spinlock_t		lock; /* Protect stats entry */
	int			*link_map_cache;
	int			num_queued;
	size_t			map_capacity;
	wait_queue_head_t	wait_link_id_empty;
	ssw101b_queue_skb_dtor_t	skb_dtor;
	struct ssw101b_common	*priv;
};

struct ssw101b_txpriv {
	u8 link_id;
	u8 raw_link_id;
	u8 tid;
	u8 offset;
	bool queued;
};

int ssw101b_queue_stats_init(struct ssw101b_queue_stats *stats,
			     size_t map_capacity,
			    ssw101b_queue_skb_dtor_t skb_dtor,
			    struct ssw101b_common *priv);
int ssw101b_queue_init(struct ssw101b_queue *queue,
		       struct ssw101b_queue_stats *stats,
		      u8 queue_id,
		      size_t capacity,
		      unsigned long ttl);
int ssw101b_queue_clear(struct ssw101b_queue *queue);
void ssw101b_queue_stats_deinit(struct ssw101b_queue_stats *stats);
void ssw101b_queue_deinit(struct ssw101b_queue *queue);

size_t ssw101b_queue_get_num_queued(struct ssw101b_queue *queue,
				    u32 link_id_map);
int ssw101b_queue_put(struct ssw101b_queue *queue,
		      struct sk_buff *skb,
		     struct ssw101b_txpriv *txpriv);
int ssw101b_queue_get(struct ssw101b_queue *queue,
		      u32 link_id_map,
		     struct wsm_tx **tx,
		     struct ieee80211_tx_info **tx_info,
		     const struct ssw101b_txpriv **txpriv);
int ssw101b_queue_requeue(struct ssw101b_queue *queue, u32 packet_id);
int ssw101b_queue_remove(struct ssw101b_queue *queue,
			 u32 packet_id);
int ssw101b_queue_get_skb(struct ssw101b_queue *queue, u32 packet_id,
			  struct sk_buff **skb,
			 const struct ssw101b_txpriv **txpriv);
void ssw101b_queue_lock(struct ssw101b_queue *queue);
void ssw101b_queue_unlock(struct ssw101b_queue *queue);
bool ssw101b_queue_get_xmit_timestamp(struct ssw101b_queue *queue,
				      unsigned long *timestamp,
				     u32 pending_frame_id);

bool ssw101b_queue_stats_is_empty(struct ssw101b_queue_stats *stats,
				  u32 link_id_map);

static inline u8 ssw101b_queue_get_queue_id(u32 packet_id)
{
	return (packet_id >> 16) & 0xFF;
}

static inline u8 ssw101b_queue_get_generation(u32 packet_id)
{
	return (packet_id >>  8) & 0xFF;
}

#endif /* SSW101B_QUEUE_H_INCLUDED */
