/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2019 MediaTek Inc.
 *
 * Internal/shared ION structures exposed to MTK multimedia drivers.
 */

#ifndef _ION_PRIV_H
#define _ION_PRIV_H

#include <linux/device.h>
#include <linux/dma-buf.h>
#include <linux/idr.h>
#include <linux/iosys-map.h>
#include <linux/kref.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/rbtree.h>
#include <linux/rwsem.h>
#include <linux/scatterlist.h>
#include <linux/types.h>
#include "ion.h"
#include "ion_drv.h"

struct ion_heap {
	struct list_head node;
	struct ion_device *dev;
	enum ion_heap_type type;
	unsigned int id;
	const char *name;
	phys_addr_t base;
	size_t size;
};

struct ion_mm_buffer_info {
	int module_id;
	unsigned int security;
	unsigned int coherent;
	unsigned int reserve_iova_start;
	unsigned int reserve_iova_end;
	unsigned int mva;
	unsigned int mva_cnt;
	bool config_locked;
	struct ion_mm_buf_debug_info dbg_info;
	struct ion_mm_sf_buf_info sf_buf_info;
	ion_mm_buf_destroy_callback_t *destroy_fn;
};

struct ion_buffer {
	struct kref ref;
	struct ion_device *dev;
	struct ion_heap *heap;
	unsigned long flags;
	size_t size;
	void *priv_virt;
	struct mutex lock;
	int kmap_cnt;
	void *vaddr;
	struct iosys_map map;
	struct sg_table *sg_table;
	struct dma_buf *backing_dmabuf;
	struct dma_buf_attachment *backing_attach;
	struct dma_buf *ion_dmabuf;
	phys_addr_t fb_phys;
	struct page *fb_pages;	/* X652: FB buffer allocated from CMA (NULL: carveout) */
	dma_addr_t fb_dma;
	bool imported_external;
};

struct ion_handle {
	struct kref ref;
	struct ion_client *client;
	struct ion_buffer *buffer;
	struct rb_node node;
	int id;
};

struct ion_client {
	struct rb_node node;
	struct ion_device *dev;
	struct rb_root handles;
	struct idr idr;
	struct mutex lock;
	const char *name;
	char dbg_name[ION_MM_DBG_NAME_LEN];
	struct task_struct *task;
	pid_t pid;
};

struct ion_device {
	struct miscdevice dev;
	struct rw_semaphore lock;
	struct list_head heaps;
	struct mutex client_lock;
	struct rb_root clients;
	atomic64_t mm_total_bytes;
	struct device *dma_dev;
};

#endif /* _ION_PRIV_H */
