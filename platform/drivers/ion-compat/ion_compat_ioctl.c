// SPDX-License-Identifier: GPL-2.0
/*
 * Userspace /dev/ion ioctl & 32-bit compat_ioctl handler.
 *
 * Copyright (C) 2011 Google, Inc.
 * Copyright (C) 2019 MediaTek Inc.
 * Author: kelexine <https://github.com/kelexine>
 */

#include <linux/compat.h>
#include <linux/fs.h>
#include <linux/module.h>
#include <linux/uaccess.h>

#include "ion_compat_internal.h"

static int ion_compat_open(struct inode *inode, struct file *file)
{
	struct ion_client *client;
	char debug_name[64];

	snprintf(debug_name, sizeof(debug_name), "%u", task_pid_nr(current->group_leader));
	client = ion_client_create(g_ion_device, debug_name);
	if (IS_ERR(client))
		return PTR_ERR(client);

	file->private_data = client;
	return 0;
}

static int ion_compat_release(struct inode *inode, struct file *file)
{
	struct ion_client *client = file->private_data;

	if (client) {
		ion_client_destroy(client);
		file->private_data = NULL;
	}
	return 0;
}

static long ion_compat_do_alloc(struct ion_client *client, size_t len,
				size_t align, unsigned int heap_id_mask,
				unsigned int flags, ion_user_handle_t *out_id)
{
	struct ion_handle *handle;

	handle = ion_alloc(client, len, align, heap_id_mask, flags);
	if (IS_ERR(handle))
		return PTR_ERR(handle);

	*out_id = ion_handle_get_id(handle);
	return 0;
}

static long ion_compat_do_free(struct ion_client *client,
			       ion_user_handle_t id)
{
	struct ion_handle *handle;

	mutex_lock(&client->lock);
	handle = ion_handle_get_by_id_nolock(client, id);
	if (IS_ERR(handle)) {
		mutex_unlock(&client->lock);
		return PTR_ERR(handle);
	}
	/* Drop the lookup ref and the client's ownership ref atomically */
	ion_handle_put_nolock(handle);
	ion_handle_put_nolock(handle);
	mutex_unlock(&client->lock);
	return 0;
}

static long ion_compat_do_share(struct ion_client *client,
				ion_user_handle_t id, int *out_fd)
{
	struct ion_handle *handle;
	int fd;

	handle = ion_handle_get_by_id(client, id);
	if (IS_ERR(handle))
		return PTR_ERR(handle);

	fd = ion_share_dma_buf_fd(client, handle);
	ion_handle_put(handle);
	if (fd < 0)
		return fd;

	*out_fd = fd;
	return 0;
}

static long ion_compat_do_import(struct ion_client *client, int fd,
				 ion_user_handle_t *out_id)
{
	struct ion_handle *handle;

	handle = ion_import_dma_buf_fd(client, fd);
	if (IS_ERR(handle))
		return PTR_ERR(handle);

	*out_id = ion_handle_get_id(handle);
	return 0;
}

static long ion_compat_unlocked_ioctl(struct file *filp, unsigned int cmd,
				      unsigned long arg)
{
	struct ion_client *client = filp->private_data;
	void __user *uarg = (void __user *)arg;
	long ret = 0;

	if (!client)
		return -EINVAL;

	switch (cmd) {
	case ION_IOC_ALLOC: {
		struct ion_allocation_data data;

		if (copy_from_user(&data, uarg, sizeof(data)))
			return -EFAULT;

		ret = ion_compat_do_alloc(client, data.len, data.align,
					  data.heap_id_mask, data.flags,
					  &data.handle);
		if (ret)
			return ret;

		if (copy_to_user(uarg, &data, sizeof(data))) {
			ion_compat_do_free(client, data.handle);
			return -EFAULT;
		}
		return 0;
	}

	case ION_IOC_FREE: {
		struct ion_handle_data data;

		if (copy_from_user(&data, uarg, sizeof(data)))
			return -EFAULT;
		return ion_compat_do_free(client, data.handle);
	}

	case ION_IOC_MAP:
	case ION_IOC_SHARE: {
		struct ion_fd_data data;

		if (copy_from_user(&data, uarg, sizeof(data)))
			return -EFAULT;

		ret = ion_compat_do_share(client, data.handle, &data.fd);
		if (ret)
			return ret;

		if (copy_to_user(uarg, &data, sizeof(data)))
			return -EFAULT;
		return 0;
	}

	case ION_IOC_IMPORT: {
		struct ion_fd_data data;

		if (copy_from_user(&data, uarg, sizeof(data)))
			return -EFAULT;

		ret = ion_compat_do_import(client, data.fd, &data.handle);
		if (ret)
			return ret;

		if (copy_to_user(uarg, &data, sizeof(data))) {
			ion_compat_do_free(client, data.handle);
			return -EFAULT;
		}
		return 0;
	}

	case ION_IOC_SYNC: {
		struct ion_fd_data data;

		if (copy_from_user(&data, uarg, sizeof(data)))
			return -EFAULT;
		return ion_compat_sync_fd(client->dev, data.fd);
	}

	case ION_IOC_CUSTOM: {
		struct ion_custom_data data;

		if (copy_from_user(&data, uarg, sizeof(data)))
			return -EFAULT;
		return ion_compat_custom_ioctl(client, data.cmd, data.arg,
					       false);
	}

	case ION_IOC_HEAP_QUERY: {
		struct ion_heap_query query;

		if (copy_from_user(&query, uarg, sizeof(query)))
			return -EFAULT;

		ret = ion_compat_query_heaps(client->dev, &query);
		if (ret)
			return ret;

		if (copy_to_user(uarg, &query, sizeof(query)))
			return -EFAULT;
		return 0;
	}

	default:
		return -ENOTTY;
	}
}

#if IS_ENABLED(CONFIG_COMPAT)

struct compat_ion_allocation_data {
	compat_size_t len;
	compat_size_t align;
	compat_uint_t heap_id_mask;
	compat_uint_t flags;
	compat_int_t handle;
};

struct compat_ion_custom_data {
	compat_uint_t cmd;
	compat_ulong_t arg;
};

struct compat_ion_handle_data {
	compat_int_t handle;
};

struct compat_ion_sys_cache_sync_param {
	union {
		compat_int_t handle;
		compat_uptr_t kernel_handle;
	};
	compat_uptr_t va;
	compat_size_t size;
	compat_uint_t sync_type;
	compat_u64 iova;
};

struct compat_ion_sys_get_phys_param {
	union {
		compat_int_t handle;
		compat_uptr_t kernel_handle;
	};
	compat_uint_t phy_addr;
	compat_size_t len;
};

struct compat_ion_dma_param {
	union {
		compat_int_t handle;
		compat_uptr_t kernel_handle;
	};
	compat_uptr_t va;
	compat_size_t size;
	compat_uint_t dma_type;
	compat_uint_t dma_dir;
};

struct compat_ion_sys_client_name {
	char name[ION_MM_DBG_NAME_LEN];
};

struct compat_ion_sys_get_client_param {
	compat_uint_t client;
};

struct compat_ion_sys_data {
	compat_uint_t sys_cmd;
	union {
		struct compat_ion_sys_cache_sync_param cache_sync_param;
		struct compat_ion_sys_get_phys_param get_phys_param;
		struct compat_ion_sys_get_client_param get_client_param;
		struct compat_ion_sys_client_name client_name_param;
		struct compat_ion_dma_param dma_param;
	};
};

struct compat_ion_mm_config_buf_param {
	union {
		compat_int_t handle;
		compat_uptr_t kernel_handle;
	};
	compat_uint_t module_id;
	compat_uint_t security;
	compat_uint_t coherent;
	compat_uint_t reserve_iova_start;
	compat_uint_t reserve_iova_end;
};

struct compat_ion_mm_buf_debug_info {
	union {
		compat_int_t handle;
		compat_uptr_t kernel_handle;
	};
	char dbg_name[ION_MM_DBG_NAME_LEN];
	compat_uint_t value1;
	compat_uint_t value2;
	compat_uint_t value3;
	compat_uint_t value4;
};

struct compat_ion_mm_pool_info {
	compat_size_t len;
	compat_size_t align;
	compat_uint_t heap_id_mask;
	compat_uint_t flags;
	compat_int_t ret;
};

struct compat_ion_mm_sf_buf_info {
	union {
		compat_int_t handle;
		compat_uptr_t kernel_handle;
	};
	unsigned int info[ION_MM_SF_BUF_INFO_LEN];
};

struct compat_ion_mm_get_iova_param {
	union {
		compat_int_t handle;
		compat_uptr_t kernel_handle;
	};
	compat_uint_t module_id;
	compat_uint_t security;
	compat_uint_t coherent;
	compat_uint_t reserve_iova_start;
	compat_uint_t reserve_iova_end;
	compat_u64 phy_addr;
	compat_size_t len;
};

struct compat_ion_mm_data {
	compat_uint_t mm_cmd;
	union {
		struct compat_ion_mm_config_buf_param config_buffer_param;
		struct compat_ion_mm_buf_debug_info buf_debug_info_param;
		struct compat_ion_mm_sf_buf_info sf_buf_info_param;
		struct compat_ion_mm_pool_info pool_info_param;
		struct compat_ion_mm_get_iova_param get_phys_param;
	};
};

#define COMPAT_ION_IOC_ALLOC	_IOWR(ION_IOC_MAGIC, 0, \
				      struct compat_ion_allocation_data)
#define COMPAT_ION_IOC_FREE	_IOWR(ION_IOC_MAGIC, 1, \
				      struct compat_ion_handle_data)
#define COMPAT_ION_IOC_CUSTOM	_IOWR(ION_IOC_MAGIC, 6, \
				      struct compat_ion_custom_data)

static long ion_compat_sys_ioctl32(struct ion_client *client,
				   void __user *uarg)
{
	struct compat_ion_sys_data data32;
	struct ion_sys_data data;
	long ret;

	if (copy_from_user(&data32, uarg, sizeof(data32)))
		return -EFAULT;

	memset(&data, 0, sizeof(data));
	data.sys_cmd = data32.sys_cmd;

	switch (data32.sys_cmd) {
	case ION_SYS_CACHE_SYNC:
		data.cache_sync_param.handle = data32.cache_sync_param.handle;
		data.cache_sync_param.va = compat_ptr(data32.cache_sync_param.va);
		data.cache_sync_param.size = data32.cache_sync_param.size;
		data.cache_sync_param.sync_type = data32.cache_sync_param.sync_type;
		data.cache_sync_param.iova = data32.cache_sync_param.iova;
		return ion_compat_sys_ioctl(client, &data, false);

	case ION_SYS_GET_PHYS:
		data.get_phys_param.handle = data32.get_phys_param.handle;
		ret = ion_compat_sys_ioctl(client, &data, false);
		if (ret)
			return ret;
		data32.get_phys_param.phy_addr =
			lower_32_bits(data.get_phys_param.phy_addr);
		data32.get_phys_param.len = data.get_phys_param.len;
		if (copy_to_user(uarg, &data32, sizeof(data32)))
			return -EFAULT;
		return 0;

	case ION_SYS_GET_CLIENT:
		ret = ion_compat_sys_ioctl(client, &data, false);
		if (ret)
			return ret;
		data32.get_client_param.client = data.get_client_param.client;
		if (copy_to_user(uarg, &data32, sizeof(data32)))
			return -EFAULT;
		return 0;

	case ION_SYS_SET_CLIENT_NAME:
		strscpy(data.client_name_param.name,
			data32.client_name_param.name,
			sizeof(data.client_name_param.name));
		return ion_compat_sys_ioctl(client, &data, false);

	case ION_SYS_DMA_OP:
		data.dma_param.handle = data32.dma_param.handle;
		data.dma_param.va = compat_ptr(data32.dma_param.va);
		data.dma_param.size = data32.dma_param.size;
		data.dma_param.dma_type = data32.dma_param.dma_type;
		data.dma_param.dma_dir = data32.dma_param.dma_dir;
		return ion_compat_sys_ioctl(client, &data, false);

	case ION_SYS_SET_HANDLE_BACKTRACE:
		return 0;

	default:
		return -EINVAL;
	}
}

static long ion_compat_mm_ioctl32(struct ion_client *client,
				  void __user *uarg)
{
	struct compat_ion_mm_data data32;
	struct ion_mm_data data;
	long ret;

	if (copy_from_user(&data32, uarg, sizeof(data32)))
		return -EFAULT;

	memset(&data, 0, sizeof(data));
	data.mm_cmd = data32.mm_cmd;

	switch (data32.mm_cmd) {
	case ION_MM_CONFIG_BUFFER:
	case ION_MM_CONFIG_BUFFER_EXT:
		data.config_buffer_param.handle =
			data32.config_buffer_param.handle;
		data.config_buffer_param.module_id =
			data32.config_buffer_param.module_id;
		data.config_buffer_param.security =
			data32.config_buffer_param.security;
		data.config_buffer_param.coherent =
			data32.config_buffer_param.coherent;
		data.config_buffer_param.reserve_iova_start =
			data32.config_buffer_param.reserve_iova_start;
		data.config_buffer_param.reserve_iova_end =
			data32.config_buffer_param.reserve_iova_end;
		return ion_compat_mm_ioctl(client, &data, false);

	case ION_MM_GET_IOVA:
	case ION_MM_GET_IOVA_EXT:
		data.get_phys_param.handle = data32.get_phys_param.handle;
		data.get_phys_param.module_id = data32.get_phys_param.module_id;
		data.get_phys_param.security = data32.get_phys_param.security;
		data.get_phys_param.coherent = data32.get_phys_param.coherent;
		data.get_phys_param.reserve_iova_start =
			data32.get_phys_param.reserve_iova_start;
		data.get_phys_param.reserve_iova_end =
			data32.get_phys_param.reserve_iova_end;
		ret = ion_compat_mm_ioctl(client, &data, false);
		if (ret)
			return ret;
		data32.get_phys_param.phy_addr = data.get_phys_param.phy_addr;
		data32.get_phys_param.len = data.get_phys_param.len;
		if (copy_to_user(uarg, &data32, sizeof(data32)))
			return -EFAULT;
		return 0;

	case ION_MM_SET_DEBUG_INFO:
		data.buf_debug_info_param.handle =
			data32.buf_debug_info_param.handle;
		strscpy(data.buf_debug_info_param.dbg_name,
			data32.buf_debug_info_param.dbg_name,
			sizeof(data.buf_debug_info_param.dbg_name));
		data.buf_debug_info_param.value1 =
			data32.buf_debug_info_param.value1;
		data.buf_debug_info_param.value2 =
			data32.buf_debug_info_param.value2;
		data.buf_debug_info_param.value3 =
			data32.buf_debug_info_param.value3;
		data.buf_debug_info_param.value4 =
			data32.buf_debug_info_param.value4;
		return ion_compat_mm_ioctl(client, &data, false);

	case ION_MM_GET_DEBUG_INFO:
		data.buf_debug_info_param.handle =
			data32.buf_debug_info_param.handle;
		ret = ion_compat_mm_ioctl(client, &data, false);
		if (ret)
			return ret;
		strscpy(data32.buf_debug_info_param.dbg_name,
			data.buf_debug_info_param.dbg_name,
			sizeof(data32.buf_debug_info_param.dbg_name));
		data32.buf_debug_info_param.value1 =
			data.buf_debug_info_param.value1;
		data32.buf_debug_info_param.value2 =
			data.buf_debug_info_param.value2;
		data32.buf_debug_info_param.value3 =
			data.buf_debug_info_param.value3;
		data32.buf_debug_info_param.value4 =
			data.buf_debug_info_param.value4;
		if (copy_to_user(uarg, &data32, sizeof(data32)))
			return -EFAULT;
		return 0;

	case ION_MM_SET_SF_BUF_INFO:
		data.sf_buf_info_param.handle = data32.sf_buf_info_param.handle;
		memcpy(data.sf_buf_info_param.info,
		       data32.sf_buf_info_param.info,
		       sizeof(data.sf_buf_info_param.info));
		return ion_compat_mm_ioctl(client, &data, false);

	case ION_MM_GET_SF_BUF_INFO:
		data.sf_buf_info_param.handle = data32.sf_buf_info_param.handle;
		ret = ion_compat_mm_ioctl(client, &data, false);
		if (ret)
			return ret;
		memcpy(data32.sf_buf_info_param.info,
		       data.sf_buf_info_param.info,
		       sizeof(data32.sf_buf_info_param.info));
		if (copy_to_user(uarg, &data32, sizeof(data32)))
			return -EFAULT;
		return 0;

	case ION_MM_ACQ_CACHE_POOL:
	case ION_MM_QRY_CACHE_POOL:
		data32.pool_info_param.ret = 0;
		if (copy_to_user(uarg, &data32, sizeof(data32)))
			return -EFAULT;
		return 0;

	default:
		return -EINVAL;
	}
}

static long ion_compat_compat_ioctl(struct file *filp, unsigned int cmd,
				    unsigned long arg)
{
	struct ion_client *client = filp->private_data;
	void __user *uarg = compat_ptr(arg);
	long ret;

	if (!client)
		return -EINVAL;

	switch (cmd) {
	case COMPAT_ION_IOC_ALLOC: {
		struct compat_ion_allocation_data data32;
		ion_user_handle_t handle_id = 0;

		if (copy_from_user(&data32, uarg, sizeof(data32)))
			return -EFAULT;

		ret = ion_compat_do_alloc(client, data32.len, data32.align,
					  data32.heap_id_mask, data32.flags,
					  &handle_id);
		if (ret)
			return ret;

		data32.handle = handle_id;
		if (copy_to_user(uarg, &data32, sizeof(data32))) {
			ion_compat_do_free(client, handle_id);
			return -EFAULT;
		}
		return 0;
	}

	case COMPAT_ION_IOC_FREE: {
		struct compat_ion_handle_data data32;

		if (copy_from_user(&data32, uarg, sizeof(data32)))
			return -EFAULT;
		return ion_compat_do_free(client, data32.handle);
	}

	case COMPAT_ION_IOC_CUSTOM: {
		struct compat_ion_custom_data data32;

		if (copy_from_user(&data32, uarg, sizeof(data32)))
			return -EFAULT;

		switch (data32.cmd) {
		case ION_CMD_SYSTEM:
			return ion_compat_sys_ioctl32(client,
						      compat_ptr(data32.arg));
		case ION_CMD_MULTIMEDIA:
			return ion_compat_mm_ioctl32(client,
						     compat_ptr(data32.arg));
		case ION_CMD_MULTIMEDIA_SEC:
			return -EOPNOTSUPP;
		default:
			return -EINVAL;
		}
	}

	case ION_IOC_MAP:
	case ION_IOC_SHARE:
	case ION_IOC_IMPORT:
	case ION_IOC_SYNC:
	case ION_IOC_HEAP_QUERY:
		return ion_compat_unlocked_ioctl(filp, cmd,
						 (unsigned long)uarg);

	default:
		return -ENOIOCTLCMD;
	}
}
#endif

const struct file_operations ion_compat_fops = {
	.owner = THIS_MODULE,
	.open = ion_compat_open,
	.release = ion_compat_release,
	.unlocked_ioctl = ion_compat_unlocked_ioctl,
#if IS_ENABLED(CONFIG_COMPAT)
	.compat_ioctl = ion_compat_compat_ioctl,
#endif
};
