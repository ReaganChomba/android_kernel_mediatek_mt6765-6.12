/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Internal declarations for MediaTek ION compatibility layer over DMA-BUF heaps.
 */

#ifndef _ION_COMPAT_INTERNAL_H
#define _ION_COMPAT_INTERNAL_H

#include "include/ion_priv.h"
#include "include/mtk_ion.h"

struct ion_handle *ion_handle_get_by_id_nolock(struct ion_client *client,
					       int id);
struct ion_handle *ion_handle_get_by_id(struct ion_client *client, int id);
void ion_handle_put_nolock(struct ion_handle *handle);
void ion_handle_put(struct ion_handle *handle);
int ion_handle_get_id(struct ion_handle *handle);
bool ion_handle_validate(struct ion_client *client, struct ion_handle *handle);
void ion_buffer_release_mm_info(struct ion_buffer *buffer);

int ion_compat_query_heaps(struct ion_device *dev,
			   struct ion_heap_query *query);
int ion_compat_sync_fd(struct ion_device *dev, int fd);
int ion_compat_add_heap(struct ion_device *dev, struct ion_heap *heap);

long ion_compat_custom_ioctl(struct ion_client *client, unsigned int cmd,
			     unsigned long arg, bool from_kernel);
long ion_compat_sys_ioctl(struct ion_client *client,
			  struct ion_sys_data *data, bool from_kernel);
long ion_compat_mm_ioctl(struct ion_client *client,
			 struct ion_mm_data *data, bool from_kernel);

extern const struct file_operations ion_compat_fops;

#endif /* _ION_COMPAT_INTERNAL_H */
