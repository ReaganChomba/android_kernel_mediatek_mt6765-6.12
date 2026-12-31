// SPDX-License-Identifier: GPL-2.0
/*
 * MediaTek custom ION ioctl & M4U integration over DMA-BUF heaps.
 *
 * Copyright (C) 2019 MediaTek Inc.
 * Author: kelexine <https://github.com/kelexine>
 */

#include <asm/cacheflush.h>
#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/err.h>
#include <linux/module.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include "ion_compat_internal.h"

#if IS_ENABLED(CONFIG_MTK_M4U)
#include <m4u.h>
#endif

static struct ion_heap ion_fb_heap_obj;
static bool ion_fb_heap_registered;

void ion_buffer_release_mm_info(struct ion_buffer *buffer)
{
	struct ion_mm_buffer_info *info;

	if (!buffer || !buffer->priv_virt)
		return;

	info = buffer->priv_virt;

	if (info->destroy_fn) {
		info->destroy_fn(buffer, info->mva);
		info->destroy_fn = NULL;
	}

#if IS_ENABLED(CONFIG_MTK_M4U)
	if (info->mva && buffer->sg_table) {
		m4u_dealloc_mva_sg(info->module_id, buffer->sg_table,
				   buffer->size, info->mva);
		info->mva = 0;
	}
#endif

	kfree(info);
	buffer->priv_virt = NULL;
}

struct ion_handle *ion_drv_get_handle(struct ion_client *client,
				      int user_handle,
				      struct ion_handle *kernel_handle,
				      int from_kernel)
{
	if (!client)
		return ERR_PTR(-EINVAL);

	if (from_kernel) {
		if (IS_ERR_OR_NULL(kernel_handle))
			return ERR_PTR(-EINVAL);
		mutex_lock(&client->lock);
		if (!ion_handle_validate(client, kernel_handle)) {
			mutex_unlock(&client->lock);
			return ERR_PTR(-EINVAL);
		}
		kref_get(&kernel_handle->ref);
		mutex_unlock(&client->lock);
		return kernel_handle;
	}

	return ion_handle_get_by_id(client, user_handle);
}
EXPORT_SYMBOL(ion_drv_get_handle);

int ion_drv_put_kernel_handle(void *kernel_handle)
{
	struct ion_handle *handle = kernel_handle;

	if (IS_ERR_OR_NULL(handle))
		return -EINVAL;
	ion_handle_put(handle);
	return 0;
}
EXPORT_SYMBOL(ion_drv_put_kernel_handle);

static int ion_mm_ensure_mva_locked(struct ion_buffer *buffer,
				    struct ion_mm_buffer_info *info)
{
#if IS_ENABLED(CONFIG_MTK_M4U)
	struct port_mva_info_t port_info;
	int ret;

	if (info->mva)
		return 0;
	if (!buffer->sg_table)
		return -EINVAL;

	memset(&port_info, 0, sizeof(port_info));
	port_info.emoduleid = info->module_id;
	port_info.buf_size = buffer->size;
	port_info.security = info->security;
	port_info.cache_coherent = info->coherent;
	if (info->reserve_iova_start || info->reserve_iova_end) {
		port_info.flags = M4U_FLAGS_START_FROM;
		port_info.iova_start = info->reserve_iova_start;
		port_info.iova_end = info->reserve_iova_end;
	}

	ret = m4u_alloc_mva_sg(&port_info, buffer->sg_table);
	if (ret)
		return ret;

	info->mva = port_info.mva;
	info->mva_cnt++;
	return 0;
#else
	/*
	 * X652: no M4U, so the "MVA" handed to a multimedia engine is the physical address
	 * it will DMA to (LK leaves the IOMMU off; larb ports stay in physical mode).  That
	 * is only valid for a buffer that is one contiguous range below 4 GiB: the engines'
	 * address registers are 32 bits wide, and system-heap buffers are scattered pages
	 * under a 36-bit mask.  Returning the first page of a scattered buffer (or its
	 * truncated address) would let the engine write over unrelated memory, so refuse.
	 */
	struct scatterlist *sg;
	dma_addr_t start, next;
	unsigned int i;

	if (info->mva)
		return 0;
	if (!buffer->sg_table || !buffer->sg_table->nents)
		return -ENODEV;
	start = next = sg_dma_address(buffer->sg_table->sgl);
	for_each_sgtable_dma_sg(buffer->sg_table, sg, i) {
		if (sg_dma_address(sg) != next)
			goto refuse;
		next += sg_dma_len(sg);
	}
	if (next - start < buffer->size || next - 1 > DMA_BIT_MASK(32))
		goto refuse;
	info->mva = lower_32_bits(start);
	return 0;
refuse:
	pr_warn_ratelimited("ion-compat: module %d: %zu-byte buffer is not one range below 4 GiB (%u segments), no physical address\n",
			    info->module_id, buffer->size, buffer->sg_table->nents);
	return -EINVAL;
#endif
}

static int ion_mm_config_buffer_locked(struct ion_buffer *buffer,
				       int module_id,
				       unsigned int security,
				       unsigned int coherent,
				       unsigned int iova_start,
				       unsigned int iova_end,
				       bool ext)
{
	struct ion_mm_buffer_info *info = buffer->priv_virt;

	if (!info)
		return -EINVAL;

	if (info->config_locked) {
		if (info->module_id != module_id ||
		    info->security != security ||
		    info->coherent != coherent) {
			ion_debug("%s: config locked (old mod=%d new mod=%d)\n",
				  __func__, info->module_id, module_id);
			return ION_ERROR_CONFIG_LOCKED;
		}
		return 0;
	}

	info->module_id = module_id;
	info->security = security;
	info->coherent = coherent;
	if (ext) {
		info->reserve_iova_start = iova_start;
		info->reserve_iova_end = iova_end;
	}
	info->config_locked = true;
	return 0;
}

/*
 * Cache maintenance as 4.9 ion_drv.c does it (ion_cache_sync_kernel, ion_dma_op):
 *   CLEAN   = dmac_map_area(DMA_TO_DEVICE)      clean
 *   INVALID = dmac_unmap_area(DMA_FROM_DEVICE)  invalidate
 *   FLUSH   = __dma_flush_area                  clean + invalidate
 * and for ION_SYS_DMA_OP the arm64 __dma_map_area (FROM_DEVICE: invalidate, else clean) /
 * __dma_unmap_area (TO_DEVICE: nothing, else invalidate) rules (arch/arm64/mm/cache.S).
 * On 6.12 arm64 a clean is dma_sync_*_for_device (any direction) = end_cpu_access, and an
 * invalidate is dma_sync_*_for_cpu with a direction other than TO_DEVICE = begin_cpu_access.
 * The clean must come first: begin_cpu_access(BIDIRECTIONAL) alone invalidates, so the old
 * begin-then-end order threw away the CPU's writes on every FLUSH (and on BIDIRECTIONAL
 * MAP_AREA), e.g. the camera CQ/tuning buffers the HAL fills and flushes for the ISP.
 */
static int ion_sync_one(struct dma_buf *dmabuf, bool clean, bool inval)
{
	int ret = 0;

	if (clean)
		ret = dma_buf_end_cpu_access(dmabuf, DMA_TO_DEVICE);
	if (!ret && inval)
		ret = dma_buf_begin_cpu_access(dmabuf, DMA_FROM_DEVICE);
	return ret;
}

static int ion_sync_buffer_dma(struct ion_buffer *buffer, bool clean, bool inval)
{
	if (!buffer->backing_dmabuf) {
		/* X652: CMA buffers sync through their own dma-buf ops */
		if (!buffer->fb_pages)
			return 0;
		return ion_sync_one(buffer->ion_dmabuf, clean, inval);
	}
	return ion_sync_one(buffer->backing_dmabuf, clean, inval);
}

long ion_compat_sys_ioctl(struct ion_client *client,
			  struct ion_sys_data *data, bool from_kernel)
{
	struct ion_handle *handle;
	struct ion_buffer *buffer;
	long ret = 0;

	switch (data->sys_cmd) {
	case ION_SYS_CACHE_SYNC: {
		enum ION_CACHE_SYNC_TYPE type = data->cache_sync_param.sync_type;
		bool clean = type == ION_CACHE_CLEAN_BY_RANGE ||
			     type == ION_CACHE_CLEAN_BY_RANGE_USE_PA ||
			     type == ION_CACHE_FLUSH_BY_RANGE ||
			     type == ION_CACHE_FLUSH_BY_RANGE_USE_PA;
		bool inval = type == ION_CACHE_INVALID_BY_RANGE ||
			     type == ION_CACHE_INVALID_BY_RANGE_USE_PA ||
			     type == ION_CACHE_FLUSH_BY_RANGE ||
			     type == ION_CACHE_FLUSH_BY_RANGE_USE_PA;

		if (data->cache_sync_param.sync_type == ION_CACHE_CLEAN_ALL ||
		    data->cache_sync_param.sync_type == ION_CACHE_INVALID_ALL ||
		    data->cache_sync_param.sync_type == ION_CACHE_FLUSH_ALL)
			return 0;

		handle = ion_drv_get_handle(client,
					    data->cache_sync_param.handle,
					    data->cache_sync_param.kernel_handle,
					    from_kernel);
		if (IS_ERR(handle))
			return PTR_ERR(handle);

		ret = ion_sync_buffer_dma(handle->buffer, clean, inval);
		ion_handle_put(handle);
		return ret;
	}

	case ION_SYS_GET_PHYS: {
		ion_phys_addr_t addr = 0;
		size_t len = 0;

		handle = ion_drv_get_handle(client,
					    data->get_phys_param.handle,
					    data->get_phys_param.kernel_handle,
					    from_kernel);
		if (IS_ERR(handle))
			return PTR_ERR(handle);

		buffer = handle->buffer;
		if ((unsigned int)buffer->heap->type == ION_HEAP_TYPE_FB) {
			addr = buffer->fb_phys;
			len = buffer->size;
		} else if (buffer->priv_virt) {
			struct ion_mm_buffer_info *info = buffer->priv_virt;

			mutex_lock(&buffer->lock);
			ret = ion_mm_ensure_mva_locked(buffer, info);
			if (!ret) {
				addr = info->mva;
				len = buffer->size;
			}
			mutex_unlock(&buffer->lock);
		} else {
			ret = ion_phys(client, handle, &addr, &len);
		}

		if (!ret) {
			data->get_phys_param.phy_addr = addr;
			data->get_phys_param.len = len;
		}
		ion_handle_put(handle);
		return ret;
	}

	case ION_SYS_GET_CLIENT:
		data->get_client_param.client = (unsigned int)(uintptr_t)client;
		return 0;

	case ION_SYS_SET_CLIENT_NAME:
		mutex_lock(&client->lock);
		strscpy(client->dbg_name, data->client_name_param.name,
			sizeof(client->dbg_name));
		mutex_unlock(&client->lock);
		return 0;

	case ION_SYS_DMA_OP: {
		enum ION_DMA_TYPE type = data->dma_param.dma_type;
		enum ION_DMA_DIR ddir = data->dma_param.dma_dir;
		bool clean = (type == ION_DMA_MAP_AREA && ddir != ION_DMA_FROM_DEVICE) ||
			     type == ION_DMA_FLUSH_BY_RANGE;
		bool inval = (type == ION_DMA_MAP_AREA && ddir == ION_DMA_FROM_DEVICE) ||
			     (type == ION_DMA_UNMAP_AREA && ddir != ION_DMA_TO_DEVICE) ||
			     type == ION_DMA_FLUSH_BY_RANGE;

		if (data->dma_param.dma_type == ION_DMA_CACHE_FLUSH_ALL)
			return 0;

		handle = ion_drv_get_handle(client, data->dma_param.handle,
					    data->dma_param.kernel_handle,
					    from_kernel);
		if (IS_ERR(handle))
			return PTR_ERR(handle);

		ret = ion_sync_buffer_dma(handle->buffer, clean, inval);
		ion_handle_put(handle);
		return ret;
	}

	case ION_SYS_SET_HANDLE_BACKTRACE:
		return 0;

	default:
		return -EINVAL;
	}
}

long ion_compat_mm_ioctl(struct ion_client *client,
			 struct ion_mm_data *data, bool from_kernel)
{
	struct ion_handle *handle;
	struct ion_buffer *buffer;
	struct ion_mm_buffer_info *info;
	long ret = 0;

	switch (data->mm_cmd) {
	case ION_MM_CONFIG_BUFFER:
	case ION_MM_CONFIG_BUFFER_EXT: {
		struct ion_mm_config_buffer_param *p =
			&data->config_buffer_param;

		handle = ion_drv_get_handle(client, p->handle,
					    p->kernel_handle, from_kernel);
		if (IS_ERR(handle))
			return PTR_ERR(handle);

		buffer = handle->buffer;
		if ((unsigned int)buffer->heap->type == ION_HEAP_TYPE_FB) {
			ion_handle_put(handle);
			return 0;
		}
		mutex_lock(&buffer->lock);
		ret = ion_mm_config_buffer_locked(
			buffer, p->module_id, p->security, p->coherent,
			p->reserve_iova_start, p->reserve_iova_end,
			data->mm_cmd == ION_MM_CONFIG_BUFFER_EXT);
		mutex_unlock(&buffer->lock);
		ion_handle_put(handle);
		return ret;
	}

	case ION_MM_GET_IOVA:
	case ION_MM_GET_IOVA_EXT: {
		struct ion_mm_get_iova_param *p = &data->get_phys_param;

		handle = ion_drv_get_handle(client, p->handle,
					    p->kernel_handle, from_kernel);
		if (IS_ERR(handle))
			return PTR_ERR(handle);

		buffer = handle->buffer;
		if ((unsigned int)buffer->heap->type == ION_HEAP_TYPE_FB) {
			p->phy_addr = buffer->fb_phys;
			p->len = buffer->size;
			ion_handle_put(handle);
			return 0;
		}

		mutex_lock(&buffer->lock);
		info = buffer->priv_virt;
		if (!info) {
			mutex_unlock(&buffer->lock);
			ion_handle_put(handle);
			return -EINVAL;
		}
		if (!info->config_locked) {
			ret = ion_mm_config_buffer_locked(
				buffer, p->module_id, p->security, p->coherent,
				p->reserve_iova_start, p->reserve_iova_end,
				data->mm_cmd == ION_MM_GET_IOVA_EXT);
		}
		if (!ret)
			ret = ion_mm_ensure_mva_locked(buffer, info);
		if (!ret) {
			p->phy_addr = info->mva;
			p->len = buffer->size;
		}
		mutex_unlock(&buffer->lock);
		ion_handle_put(handle);
		return ret;
	}

	case ION_MM_SET_DEBUG_INFO: {
		struct ion_mm_buf_debug_info *p = &data->buf_debug_info_param;

		handle = ion_drv_get_handle(client, p->handle,
					    p->kernel_handle, from_kernel);
		if (IS_ERR(handle))
			return PTR_ERR(handle);

		buffer = handle->buffer;
		mutex_lock(&buffer->lock);
		info = buffer->priv_virt;
		if (info) {
			strscpy(info->dbg_info.dbg_name, p->dbg_name,
				sizeof(info->dbg_info.dbg_name));
			info->dbg_info.value1 = p->value1;
			info->dbg_info.value2 = p->value2;
			info->dbg_info.value3 = p->value3;
			info->dbg_info.value4 = p->value4;
		} else {
			ret = -EINVAL;
		}
		mutex_unlock(&buffer->lock);
		ion_handle_put(handle);
		return ret;
	}

	case ION_MM_GET_DEBUG_INFO: {
		struct ion_mm_buf_debug_info *p = &data->buf_debug_info_param;

		handle = ion_drv_get_handle(client, p->handle,
					    p->kernel_handle, from_kernel);
		if (IS_ERR(handle))
			return PTR_ERR(handle);

		buffer = handle->buffer;
		mutex_lock(&buffer->lock);
		info = buffer->priv_virt;
		if (info) {
			strscpy(p->dbg_name, info->dbg_info.dbg_name,
				sizeof(p->dbg_name));
			p->value1 = info->dbg_info.value1;
			p->value2 = info->dbg_info.value2;
			p->value3 = info->dbg_info.value3;
			p->value4 = info->dbg_info.value4;
		} else {
			ret = -EINVAL;
		}
		mutex_unlock(&buffer->lock);
		ion_handle_put(handle);
		return ret;
	}

	case ION_MM_SET_SF_BUF_INFO: {
		struct ion_mm_sf_buf_info *p = &data->sf_buf_info_param;

		handle = ion_drv_get_handle(client, p->handle,
					    p->kernel_handle, from_kernel);
		if (IS_ERR(handle))
			return PTR_ERR(handle);

		buffer = handle->buffer;
		mutex_lock(&buffer->lock);
		info = buffer->priv_virt;
		if (info)
			memcpy(info->sf_buf_info.info, p->info,
			       sizeof(info->sf_buf_info.info));
		else
			ret = -EINVAL;
		mutex_unlock(&buffer->lock);
		ion_handle_put(handle);
		return ret;
	}

	case ION_MM_GET_SF_BUF_INFO: {
		struct ion_mm_sf_buf_info *p = &data->sf_buf_info_param;

		handle = ion_drv_get_handle(client, p->handle,
					    p->kernel_handle, from_kernel);
		if (IS_ERR(handle))
			return PTR_ERR(handle);

		buffer = handle->buffer;
		mutex_lock(&buffer->lock);
		info = buffer->priv_virt;
		if (info)
			memcpy(p->info, info->sf_buf_info.info,
			       sizeof(p->info));
		else
			ret = -EINVAL;
		mutex_unlock(&buffer->lock);
		ion_handle_put(handle);
		return ret;
	}

	case ION_MM_ACQ_CACHE_POOL:
	case ION_MM_QRY_CACHE_POOL:
		data->pool_info_param.ret = 0;
		return 0;

	default:
		return -EINVAL;
	}
}

long ion_compat_custom_ioctl(struct ion_client *client, unsigned int cmd,
			     unsigned long arg, bool from_kernel)
{
	switch (cmd) {
	case ION_CMD_SYSTEM: {
		struct ion_sys_data param;
		long ret;

		if (from_kernel) {
			if (!arg)
				return -EINVAL;
			memcpy(&param, (void *)arg, sizeof(param));
		} else {
			if (copy_from_user(&param, (void __user *)arg,
					   sizeof(param)))
				return -EFAULT;
		}

		ret = ion_compat_sys_ioctl(client, &param, from_kernel);
		if (ret)
			return ret;

		if (from_kernel) {
			memcpy((void *)arg, &param, sizeof(param));
		} else if (copy_to_user((void __user *)arg, &param,
					sizeof(param))) {
			return -EFAULT;
		}
		return 0;
	}

	case ION_CMD_MULTIMEDIA: {
		struct ion_mm_data param;
		long ret;

		if (from_kernel) {
			if (!arg)
				return -EINVAL;
			memcpy(&param, (void *)arg, sizeof(param));
		} else {
			if (copy_from_user(&param, (void __user *)arg,
					   sizeof(param)))
				return -EFAULT;
		}

		ret = ion_compat_mm_ioctl(client, &param, from_kernel);
		if (ret && ret != ION_ERROR_CONFIG_LOCKED)
			return ret;

		if (from_kernel) {
			memcpy((void *)arg, &param, sizeof(param));
		} else if (copy_to_user((void __user *)arg, &param,
					sizeof(param))) {
			return -EFAULT;
		}
		return ret;
	}

	case ION_CMD_MULTIMEDIA_SEC:
		return -EOPNOTSUPP;

	default:
		return -EINVAL;
	}
}

long ion_kernel_ioctl(struct ion_client *client, unsigned int cmd,
		      unsigned long arg)
{
	if (IS_ERR_OR_NULL(client))
		return -EINVAL;
	return ion_compat_custom_ioctl(client, cmd, arg, true);
}
EXPORT_SYMBOL(ion_kernel_ioctl);

int ion_drv_create_FB_heap(ion_phys_addr_t fb_base, size_t fb_size)
{
	int ret;

	if (!g_ion_device || !fb_base || !fb_size)
		return -EINVAL;

	if (ion_fb_heap_registered) {
		down_write(&g_ion_device->lock);
		ion_fb_heap_obj.base = fb_base;
		ion_fb_heap_obj.size = fb_size;
		up_write(&g_ion_device->lock);
		return 0;
	}

	ion_fb_heap_obj.type = (enum ion_heap_type)ION_HEAP_TYPE_FB;
	ion_fb_heap_obj.id = ION_HEAP_TYPE_FB;
	ion_fb_heap_obj.name = "ion_fb_heap";
	ion_fb_heap_obj.base = fb_base;
	ion_fb_heap_obj.size = fb_size;

	ret = ion_compat_add_heap(g_ion_device, &ion_fb_heap_obj);
	if (!ret)
		ion_fb_heap_registered = true;
	return ret;
}
EXPORT_SYMBOL(ion_drv_create_FB_heap);

size_t ion_mm_heap_total_memory(void)
{
	if (!g_ion_device)
		return 0;
	return (size_t)atomic64_read(&g_ion_device->mm_total_bytes);
}
EXPORT_SYMBOL(ion_mm_heap_total_memory);

void ion_mm_heap_memory_detail(void)
{
	pr_info("[ION] mm_heap total memory: %zu bytes\n",
		ion_mm_heap_total_memory());
}
EXPORT_SYMBOL(ion_mm_heap_memory_detail);

int ion_mm_heap_register_buf_destroy_cb(struct ion_buffer *buffer,
					ion_mm_buf_destroy_callback_t *fn)
{
	struct ion_mm_buffer_info *info;

	if (!buffer || !buffer->priv_virt)
		return -EINVAL;

	mutex_lock(&buffer->lock);
	info = buffer->priv_virt;
	info->destroy_fn = fn;
	mutex_unlock(&buffer->lock);
	return 0;
}
EXPORT_SYMBOL(ion_mm_heap_register_buf_destroy_cb);

void ion_sec_heap_dump_info(void)
{
}
EXPORT_SYMBOL(ion_sec_heap_dump_info);

/* X652 6.12: MODULE_IMPORT_NS() stringifies its argument (module.h:302) */
MODULE_IMPORT_NS(DMA_BUF);
