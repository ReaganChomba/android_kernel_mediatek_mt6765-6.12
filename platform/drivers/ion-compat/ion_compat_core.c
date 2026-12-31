// SPDX-License-Identifier: GPL-2.0
/*
 * MediaTek ION compatibility core over Linux 7.3 DMA-BUF heaps.
 *
 * Copyright (C) 2011 Google, Inc.
 * Copyright (C) 2019 MediaTek Inc.
 * Author: kelexine <https://github.com/kelexine>
 */

#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <linux/dma-mapping.h>
#include <linux/err.h>
#include <linux/file.h>
#include <linux/highmem.h>
#include <linux/io.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/overflow.h>
#include <linux/platform_device.h>
#include <linux/scatterlist.h>
#include <linux/sched/task.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>

#include "ion_compat_internal.h"

/* X652: device for FB buffers (32-bit DMA mask: OVL0 scans them out) */
static struct platform_device *ion_fb_pdev;
static struct device *ion_fb_dma_dev;

struct ion_device *g_ion_device;
EXPORT_SYMBOL(g_ion_device);

struct ion_compat_attachment {
	struct dma_buf_attachment *backing;
	struct sg_table *fb_sgt;
	bool mapped;
};

static bool ion_is_mm_heap(enum ion_heap_type type)
{
	return (unsigned int)type == ION_HEAP_TYPE_MULTIMEDIA ||
	       (unsigned int)type == ION_HEAP_TYPE_MULTIMEDIA_FOR_CAMERA;
}

/* ---------- FB carveout DMA-BUF ops ---------- */

static struct sg_table *ion_fb_map_dma_buf(struct dma_buf_attachment *attach,
					   enum dma_data_direction dir)
{
	struct ion_buffer *buf = attach->dmabuf->priv;
	struct sg_table *sgt;
	int ret;

	sgt = kzalloc(sizeof(*sgt), GFP_KERNEL);
	if (!sgt)
		return ERR_PTR(-ENOMEM);

	ret = sg_alloc_table(sgt, 1, GFP_KERNEL);
	if (ret) {
		kfree(sgt);
		return ERR_PTR(ret);
	}

	if (buf->fb_pages)
		sg_set_page(sgt->sgl, buf->fb_pages, buf->size, 0);
	sg_dma_address(sgt->sgl) = buf->fb_phys;
	sg_dma_len(sgt->sgl) = buf->size;
	sgt->sgl->length = buf->size;
	return sgt;
}

static void ion_fb_unmap_dma_buf(struct dma_buf_attachment *attach,
				 struct sg_table *sgt,
				 enum dma_data_direction dir)
{
	sg_free_table(sgt);
	kfree(sgt);
}

static int ion_fb_mmap(struct dma_buf *dmabuf, struct vm_area_struct *vma)
{
	struct ion_buffer *buf = dmabuf->priv;
	unsigned long size = vma->vm_end - vma->vm_start;
	unsigned long offset = vma->vm_pgoff << PAGE_SHIFT;

	if (offset >= buf->size || size > buf->size - offset)
		return -EINVAL;

	if (!(buf->flags & ION_FLAG_CACHED))
		vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);

	return remap_pfn_range(vma, vma->vm_start,
			       (buf->fb_phys + offset) >> PAGE_SHIFT,
			       size, vma->vm_page_prot);
}

static int ion_fb_vmap(struct dma_buf *dmabuf, struct iosys_map *map)
{
	struct ion_buffer *buf = dmabuf->priv;
	void __iomem *vaddr;

	if (buf->fb_pages) {
		/* RAM from CMA: ioremap refuses RAM, so map the pages */
		unsigned int i, n = buf->size >> PAGE_SHIFT;
		struct page **pages = kvmalloc_array(n, sizeof(*pages), GFP_KERNEL);
		void *va;

		if (!pages)
			return -ENOMEM;
		for (i = 0; i < n; i++)
			pages[i] = buf->fb_pages + i;
		va = vmap(pages, n, VM_MAP, (buf->flags & ION_FLAG_CACHED) ? PAGE_KERNEL :
			  pgprot_writecombine(PAGE_KERNEL));
		kvfree(pages);
		if (!va)
			return -ENOMEM;
		iosys_map_set_vaddr(map, va);
		return 0;
	}
	vaddr = ioremap_wc(buf->fb_phys, buf->size);
	if (!vaddr)
		return -ENOMEM;

	iosys_map_set_vaddr_iomem(map, vaddr);
	return 0;
}

static void ion_fb_vunmap(struct dma_buf *dmabuf, struct iosys_map *map)
{
	if (!iosys_map_is_null(map) && !map->is_iomem) {
		vunmap(map->vaddr);
		iosys_map_clear(map);
	} else if (!iosys_map_is_null(map)) {
		iounmap(map->vaddr_iomem);
		iosys_map_clear(map);
	}
}

/* ---------- Wrapper DMA-BUF ops over DMA-BUF heap ---------- */

static int ion_dmabuf_attach(struct dma_buf *dmabuf,
			     struct dma_buf_attachment *attach)
{
	struct ion_buffer *buf = dmabuf->priv;
	struct ion_compat_attachment *a;

	a = kzalloc(sizeof(*a), GFP_KERNEL);
	if (!a)
		return -ENOMEM;

	if (buf->backing_dmabuf) {
		a->backing = dma_buf_attach(buf->backing_dmabuf, attach->dev);
		if (IS_ERR(a->backing)) {
			int ret = PTR_ERR(a->backing);

			kfree(a);
			return ret;
		}
	}

	attach->priv = a;
	return 0;
}

static void ion_dmabuf_detach(struct dma_buf *dmabuf,
			      struct dma_buf_attachment *attach)
{
	struct ion_buffer *buf = dmabuf->priv;
	struct ion_compat_attachment *a = attach->priv;

	if (!a)
		return;
	if (a->backing && buf->backing_dmabuf)
		dma_buf_detach(buf->backing_dmabuf, a->backing);
	kfree(a);
	attach->priv = NULL;
}

static struct sg_table *ion_dmabuf_map(struct dma_buf_attachment *attach,
				       enum dma_data_direction dir)
{
	struct ion_buffer *buf = attach->dmabuf->priv;
	struct ion_compat_attachment *a = attach->priv;

	if (!buf->backing_dmabuf)
		return ion_fb_map_dma_buf(attach, dir);

	return dma_buf_map_attachment_unlocked(a->backing, dir);
}

static void ion_dmabuf_unmap(struct dma_buf_attachment *attach,
			     struct sg_table *sgt,
			     enum dma_data_direction dir)
{
	struct ion_buffer *buf = attach->dmabuf->priv;
	struct ion_compat_attachment *a = attach->priv;

	if (!buf->backing_dmabuf) {
		ion_fb_unmap_dma_buf(attach, sgt, dir);
		return;
	}

	dma_buf_unmap_attachment_unlocked(a->backing, sgt, dir);
}

static int ion_dmabuf_begin_cpu_access(struct dma_buf *dmabuf,
				       enum dma_data_direction dir)
{
	struct ion_buffer *buf = dmabuf->priv;

	if (!buf->backing_dmabuf) {
		if (buf->fb_pages && (buf->flags & ION_FLAG_CACHED))
			dma_sync_single_for_cpu(ion_fb_dma_dev, buf->fb_dma, buf->size, dir);
		return 0;
	}
	return dma_buf_begin_cpu_access(buf->backing_dmabuf, dir);
}

static int ion_dmabuf_end_cpu_access(struct dma_buf *dmabuf,
				     enum dma_data_direction dir)
{
	struct ion_buffer *buf = dmabuf->priv;

	if (!buf->backing_dmabuf) {
		if (buf->fb_pages && (buf->flags & ION_FLAG_CACHED))
			dma_sync_single_for_device(ion_fb_dma_dev, buf->fb_dma, buf->size, dir);
		return 0;
	}
	return dma_buf_end_cpu_access(buf->backing_dmabuf, dir);
}

static int ion_dmabuf_mmap(struct dma_buf *dmabuf, struct vm_area_struct *vma)
{
	struct ion_buffer *buf = dmabuf->priv;

	if (!buf->backing_dmabuf)
		return ion_fb_mmap(dmabuf, vma);
	return dma_buf_mmap(buf->backing_dmabuf, vma, vma->vm_pgoff);
}

static int ion_dmabuf_vmap(struct dma_buf *dmabuf, struct iosys_map *map)
{
	struct ion_buffer *buf = dmabuf->priv;

	if (!buf->backing_dmabuf)
		return ion_fb_vmap(dmabuf, map);
	return dma_buf_vmap_unlocked(buf->backing_dmabuf, map);
}

static void ion_dmabuf_vunmap(struct dma_buf *dmabuf, struct iosys_map *map)
{
	struct ion_buffer *buf = dmabuf->priv;

	if (!buf->backing_dmabuf) {
		ion_fb_vunmap(dmabuf, map);
		return;
	}
	dma_buf_vunmap_unlocked(buf->backing_dmabuf, map);
}

static void ion_dmabuf_release(struct dma_buf *dmabuf)
{
	struct ion_buffer *buf = dmabuf->priv;

	if (!buf)
		return;

	ion_buffer_release_mm_info(buf);

	if (buf->kmap_cnt > 0 && !iosys_map_is_null(&buf->map)) {
		if (buf->backing_dmabuf)
			dma_buf_vunmap_unlocked(buf->backing_dmabuf, &buf->map);
		else
			ion_fb_vunmap(dmabuf, &buf->map);
		buf->kmap_cnt = 0;
		buf->vaddr = NULL;
	}

	if (buf->backing_attach) {
		if (buf->sg_table)
			dma_buf_unmap_attachment_unlocked(buf->backing_attach,
							  buf->sg_table,
							  DMA_BIDIRECTIONAL);
		dma_buf_detach(buf->backing_dmabuf, buf->backing_attach);
		buf->backing_attach = NULL;
		buf->sg_table = NULL;
	} else if (buf->sg_table) {
		sg_free_table(buf->sg_table);
		kfree(buf->sg_table);
		buf->sg_table = NULL;
	}

	if (buf->backing_dmabuf) {
		dma_buf_put(buf->backing_dmabuf);
		buf->backing_dmabuf = NULL;
	}

	if (buf->fb_pages)
		dma_free_pages(ion_fb_dma_dev, buf->size, buf->fb_pages, buf->fb_dma,
			       DMA_BIDIRECTIONAL);

	if (buf->dev && buf->heap && ion_is_mm_heap(buf->heap->type))
		atomic64_sub(buf->size, &buf->dev->mm_total_bytes);

	kfree(buf);
}

static const struct dma_buf_ops ion_compat_dmabuf_ops = {
	.attach = ion_dmabuf_attach,
	.detach = ion_dmabuf_detach,
	.map_dma_buf = ion_dmabuf_map,
	.unmap_dma_buf = ion_dmabuf_unmap,
	.begin_cpu_access = ion_dmabuf_begin_cpu_access,
	.end_cpu_access = ion_dmabuf_end_cpu_access,
	.mmap = ion_dmabuf_mmap,
	.vmap = ion_dmabuf_vmap,
	.vunmap = ion_dmabuf_vunmap,
	.release = ion_dmabuf_release,
};

/* ---------- Heap & buffer allocation ---------- */

int ion_compat_add_heap(struct ion_device *dev, struct ion_heap *heap)
{
	struct ion_heap *pos;

	if (!dev || !heap || heap->id >= ION_NUM_HEAP_IDS)
		return -EINVAL;

	down_write(&dev->lock);
	list_for_each_entry(pos, &dev->heaps, node) {
		if (pos->id == heap->id) {
			up_write(&dev->lock);
			return -EEXIST;
		}
	}
	heap->dev = dev;
	list_add_tail(&heap->node, &dev->heaps);
	up_write(&dev->lock);
	return 0;
}

static struct ion_heap *ion_find_heap_locked(struct ion_device *dev,
					     unsigned int heap_id_mask)
{
	struct ion_heap *heap, *best = NULL, *sec = NULL;

	/* Prefer highest matching non-secure heap; fall back to secure only if sole match */
	list_for_each_entry(heap, &dev->heaps, node) {
		if (!(BIT(heap->id) & heap_id_mask))
			continue;
		if ((unsigned int)heap->type == ION_HEAP_TYPE_MULTIMEDIA_SEC) {
			sec = heap;
			continue;
		}
		if (!best || heap->id > best->id)
			best = heap;
	}
	return best ? best : sec;
}

static struct dma_buf *ion_alloc_from_dma_heap(size_t len, unsigned int flags)
{
	const char *primary = (flags & ION_FLAG_CACHED) ?
			      "system" : "system-uncached";
	const char *fallback = "system";
	struct dma_heap *heap;
	struct dma_buf *dmabuf;

	heap = dma_heap_find(primary);
	if (!heap && strcmp(primary, fallback) != 0)
		heap = dma_heap_find(fallback);
	if (!heap)
		return ERR_PTR(-ENODEV);

	dmabuf = dma_heap_buffer_alloc(heap, len, O_RDWR | O_CLOEXEC, 0);
	dma_heap_put(heap);
	return dmabuf;
}

static int ion_buffer_attach_sg(struct ion_buffer *buf)
{
	struct dma_buf_attachment *attach;
	struct sg_table *sgt;

	if (!buf->backing_dmabuf || !buf->dev->dma_dev)
		return 0;

	attach = dma_buf_attach(buf->backing_dmabuf, buf->dev->dma_dev);
	if (IS_ERR(attach))
		return PTR_ERR(attach);

	sgt = dma_buf_map_attachment_unlocked(attach, DMA_BIDIRECTIONAL);
	if (IS_ERR(sgt)) {
		dma_buf_detach(buf->backing_dmabuf, attach);
		return PTR_ERR(sgt);
	}

	buf->backing_attach = attach;
	buf->sg_table = sgt;
	return 0;
}

/*
 * X652: one physically contiguous CMA allocation below 4 GiB.  The display reads
 * physical addresses (LK leaves its IOMMU off), so only such buffers can be scanned
 * out: gralloc's FB buffers and its large multimedia buffers (SurfaceFlinger's client
 * target comes from the multimedia heap, device run 42).  Cache lines from the
 * zeroing are cleaned here; a cached buffer is synced in begin/end_cpu_access.
 */
static int ion_cma_alloc(struct ion_buffer *buf, size_t len)
{
	int ret;

	if (!ion_fb_dma_dev)
		return -ENODEV;
	buf->fb_pages = dma_alloc_pages(ion_fb_dma_dev, len, &buf->fb_dma,
					DMA_BIDIRECTIONAL, GFP_KERNEL | __GFP_NOWARN);
	if (!buf->fb_pages)
		return -ENOMEM;
	buf->fb_phys = page_to_phys(buf->fb_pages);
	ret = -ENOMEM;
	if (buf->fb_phys != buf->fb_dma || buf->fb_phys + len - 1 > DMA_BIT_MASK(32))
		goto err_pages;
	dma_sync_single_for_device(ion_fb_dma_dev, buf->fb_dma, len, DMA_BIDIRECTIONAL);
	buf->sg_table = kzalloc(sizeof(*buf->sg_table), GFP_KERNEL);
	if (!buf->sg_table)
		goto err_pages;
	ret = sg_alloc_table(buf->sg_table, 1, GFP_KERNEL);
	if (ret)
		goto err_sgt;
	sg_set_page(buf->sg_table->sgl, buf->fb_pages, len, 0);
	sg_dma_address(buf->sg_table->sgl) = buf->fb_phys;
	sg_dma_len(buf->sg_table->sgl) = len;
	return 0;

err_sgt:
	kfree(buf->sg_table);
	buf->sg_table = NULL;
err_pages:
	dma_free_pages(ion_fb_dma_dev, len, buf->fb_pages, buf->fb_dma, DMA_BIDIRECTIONAL);
	buf->fb_pages = NULL;
	buf->fb_phys = 0;
	return ret;
}

/*
 * X652: every multimedia buffer (heap 10 mm, heap 12 mm_for_camera) is tried in CMA first.
 * The M4U is off, so an engine can only use a buffer with one physical range, and the MVA
 * query answers only for those. The stock camera stack allocates many small mm buffers that
 * engines read or write: libdpframework/libmtkcam_imem/libcam.ccudrv use ion_alloc_mm (heap
 * mask 0x400), libmtkcam_imgbuf ion_alloc_camera (0x1000), e.g. 3A statistics, tuning and CQ
 * buffers and small preview frames (640x480 NV21 is 460 KiB). The earlier 1 MiB limit sent
 * those to the scattered system heap. The system heap stays the fallback.
 */
static struct ion_buffer *ion_buffer_create(struct ion_device *dev,
					    struct ion_heap *heap,
					    size_t len, unsigned int flags)
{
	DEFINE_DMA_BUF_EXPORT_INFO(exp_info);
	struct ion_buffer *buf;
	struct dma_buf *dmabuf;
	int ret;

	buf = kzalloc(sizeof(*buf), GFP_KERNEL);
	if (!buf)
		return ERR_PTR(-ENOMEM);

	mutex_init(&buf->lock);
	buf->dev = dev;
	buf->heap = heap;
	buf->flags = flags;
	buf->size = len;

	if ((unsigned int)heap->type == ION_HEAP_TYPE_FB && !heap->base) {
		/*
		 * X652: no FB carveout is registered (nothing calls ion_drv_create_FB_heap),
		 * so each FB buffer is its own contiguous CMA allocation (ion_cma_alloc).
		 */
		ret = ion_cma_alloc(buf, len);
		if (ret)
			goto err_free;
	} else if ((unsigned int)heap->type == ION_HEAP_TYPE_FB) {
		if (len > heap->size) {
			ret = -ENOMEM;
			goto err_free;
		}
		buf->fb_phys = heap->base;
		buf->sg_table = kzalloc(sizeof(*buf->sg_table), GFP_KERNEL);
		if (!buf->sg_table) {
			ret = -ENOMEM;
			goto err_free;
		}
		ret = sg_alloc_table(buf->sg_table, 1, GFP_KERNEL);
		if (ret) {
			kfree(buf->sg_table);
			buf->sg_table = NULL;
			goto err_free;
		}
		sg_dma_address(buf->sg_table->sgl) = buf->fb_phys;
		sg_dma_len(buf->sg_table->sgl) = buf->size;
		buf->sg_table->sgl->length = buf->size;
	} else if ((unsigned int)heap->type == ION_HEAP_TYPE_MULTIMEDIA_SEC) {
		ret = -EOPNOTSUPP;
		goto err_free;
	} else if (ion_is_mm_heap(heap->type) && !ion_cma_alloc(buf, len)) {
		/* contiguous; otherwise the system heap below, as before */
	} else {
		buf->backing_dmabuf = ion_alloc_from_dma_heap(len, flags);
		if (IS_ERR(buf->backing_dmabuf)) {
			ret = PTR_ERR(buf->backing_dmabuf);
			buf->backing_dmabuf = NULL;
			goto err_free;
		}
		ret = ion_buffer_attach_sg(buf);
		if (ret)
			goto err_put_backing;
	}

	if (ion_is_mm_heap(heap->type)) {
		buf->priv_virt = kzalloc(sizeof(struct ion_mm_buffer_info),
					 GFP_KERNEL);
		if (!buf->priv_virt) {
			ret = -ENOMEM;
			goto err_detach;
		}
		atomic64_add(buf->size, &dev->mm_total_bytes);
	}

	exp_info.ops = &ion_compat_dmabuf_ops;
	exp_info.size = buf->size;
	exp_info.flags = O_RDWR | O_CLOEXEC;
	exp_info.priv = buf;

	dmabuf = dma_buf_export(&exp_info);
	if (IS_ERR(dmabuf)) {
		ret = PTR_ERR(dmabuf);
		goto err_mm;
	}

	buf->ion_dmabuf = dmabuf;
	return buf;

err_mm:
	if (ion_is_mm_heap(heap->type)) {
		atomic64_sub(buf->size, &dev->mm_total_bytes);
		kfree(buf->priv_virt);
		buf->priv_virt = NULL;
	}
err_detach:
	if (buf->backing_attach) {
		dma_buf_unmap_attachment_unlocked(buf->backing_attach,
						  buf->sg_table,
						  DMA_BIDIRECTIONAL);
		dma_buf_detach(buf->backing_dmabuf, buf->backing_attach);
	} else if (buf->sg_table) {
		sg_free_table(buf->sg_table);
		kfree(buf->sg_table);
	}
err_put_backing:
	if (buf->backing_dmabuf)
		dma_buf_put(buf->backing_dmabuf);
	/* falls through: CMA pages (FB or large multimedia buffer) */
	if (buf->fb_pages)
		dma_free_pages(ion_fb_dma_dev, len, buf->fb_pages, buf->fb_dma,
			       DMA_BIDIRECTIONAL);
err_free:
	kfree(buf);
	return ERR_PTR(ret);
}

/* ---------- Handle & Client management ---------- */

static struct ion_handle *ion_handle_lookup_nolock(struct ion_client *client,
						   struct ion_buffer *buffer)
{
	struct rb_node *n = client->handles.rb_node;

	while (n) {
		struct ion_handle *entry = rb_entry(n, struct ion_handle, node);

		if (buffer < entry->buffer)
			n = n->rb_left;
		else if (buffer > entry->buffer)
			n = n->rb_right;
		else
			return entry;
	}
	return NULL;
}

static int ion_handle_add_nolock(struct ion_client *client,
				 struct ion_handle *handle)
{
	struct rb_node **p = &client->handles.rb_node;
	struct rb_node *parent = NULL;
	struct ion_handle *entry;
	int id;

	id = idr_alloc(&client->idr, handle, 1, 0, GFP_KERNEL);
	if (id < 0)
		return id;

	handle->id = id;

	while (*p) {
		parent = *p;
		entry = rb_entry(parent, struct ion_handle, node);
		if (handle->buffer < entry->buffer)
			p = &(*p)->rb_left;
		else
			p = &(*p)->rb_right;
	}
	rb_link_node(&handle->node, parent, p);
	rb_insert_color(&handle->node, &client->handles);
	return 0;
}

bool ion_handle_validate(struct ion_client *client, struct ion_handle *handle)
{
	if (!client || IS_ERR_OR_NULL(handle))
		return false;
	return idr_find(&client->idr, handle->id) == handle;
}

struct ion_handle *ion_handle_get_by_id_nolock(struct ion_client *client,
					       int id)
{
	struct ion_handle *handle;

	if (!client || id <= 0)
		return ERR_PTR(-EINVAL);

	handle = idr_find(&client->idr, id);
	if (!handle)
		return ERR_PTR(-EINVAL);

	kref_get(&handle->ref);
	return handle;
}

struct ion_handle *ion_handle_get_by_id(struct ion_client *client, int id)
{
	struct ion_handle *handle;

	if (!client)
		return ERR_PTR(-EINVAL);

	mutex_lock(&client->lock);
	handle = ion_handle_get_by_id_nolock(client, id);
	mutex_unlock(&client->lock);
	return handle;
}

int ion_handle_get_id(struct ion_handle *handle)
{
	return IS_ERR_OR_NULL(handle) ? -EINVAL : handle->id;
}

static void ion_handle_destroy_kref(struct kref *kref)
{
	struct ion_handle *handle = container_of(kref, struct ion_handle, ref);
	struct ion_client *client = handle->client;
	struct ion_buffer *buffer = handle->buffer;

	if (handle->id > 0)
		idr_remove(&client->idr, handle->id);
	if (!RB_EMPTY_NODE(&handle->node))
		rb_erase(&handle->node, &client->handles);

	kfree(handle);
	if (buffer && buffer->ion_dmabuf)
		dma_buf_put(buffer->ion_dmabuf);
}

void ion_handle_put_nolock(struct ion_handle *handle)
{
	kref_put(&handle->ref, ion_handle_destroy_kref);
}

void ion_handle_put(struct ion_handle *handle)
{
	struct ion_client *client;

	if (IS_ERR_OR_NULL(handle))
		return;
	client = handle->client;
	mutex_lock(&client->lock);
	ion_handle_put_nolock(handle);
	mutex_unlock(&client->lock);
}

struct ion_client *ion_client_create(struct ion_device *dev, const char *name)
{
	struct ion_client *client;
	struct rb_node **p;
	struct rb_node *parent = NULL;

	if (!dev)
		dev = g_ion_device;
	if (!dev)
		return ERR_PTR(-ENODEV);

	client = kzalloc(sizeof(*client), GFP_KERNEL);
	if (!client)
		return ERR_PTR(-ENOMEM);

	client->dev = dev;
	client->handles = RB_ROOT;
	idr_init(&client->idr);
	mutex_init(&client->lock);
	client->name = kstrdup_const(name ? name : "unnamed", GFP_KERNEL);
	if (!client->name) {
		kfree(client);
		return ERR_PTR(-ENOMEM);
	}
	strscpy(client->dbg_name, client->name, sizeof(client->dbg_name));
	client->pid = current->tgid;
	client->task = current->group_leader;
	get_task_struct(client->task);

	mutex_lock(&dev->client_lock);
	p = &dev->clients.rb_node;
	while (*p) {
		struct ion_client *entry = rb_entry(*p, struct ion_client, node);

		parent = *p;
		if (client < entry)
			p = &(*p)->rb_left;
		else
			p = &(*p)->rb_right;
	}
	rb_link_node(&client->node, parent, p);
	rb_insert_color(&client->node, &dev->clients);
	mutex_unlock(&dev->client_lock);

	return client;
}
EXPORT_SYMBOL(ion_client_create);

void ion_client_destroy(struct ion_client *client)
{
	struct ion_device *dev;
	struct rb_node *n;

	if (IS_ERR_OR_NULL(client))
		return;

	dev = client->dev;

	mutex_lock(&client->lock);
	while ((n = rb_first(&client->handles))) {
		struct ion_handle *handle = rb_entry(n, struct ion_handle, node);
		struct ion_buffer *buffer = handle->buffer;

		idr_remove(&client->idr, handle->id);
		rb_erase(&handle->node, &client->handles);
		kfree(handle);
		if (buffer && buffer->ion_dmabuf)
			dma_buf_put(buffer->ion_dmabuf);
	}
	idr_destroy(&client->idr);
	mutex_unlock(&client->lock);

	mutex_lock(&dev->client_lock);
	rb_erase(&client->node, &dev->clients);
	mutex_unlock(&dev->client_lock);

	if (client->task)
		put_task_struct(client->task);
	kfree_const(client->name);
	kfree(client);
}
EXPORT_SYMBOL(ion_client_destroy);

struct ion_handle *__ion_alloc(struct ion_client *client, size_t len,
			       size_t align, unsigned int heap_id_mask,
			       unsigned int flags, bool grab_handle)
{
	struct ion_device *dev;
	struct ion_heap *heap;
	struct ion_buffer *buffer;
	struct ion_handle *handle;
	size_t aligned_len;
	int ret;

	if (IS_ERR_OR_NULL(client) || !len || !heap_id_mask)
		return ERR_PTR(-EINVAL);

	if (check_add_overflow(len, (size_t)(PAGE_SIZE - 1), &aligned_len))
		return ERR_PTR(-EINVAL);
	aligned_len = PAGE_ALIGN(len);
	if (!aligned_len)
		return ERR_PTR(-EINVAL);

	dev = client->dev;
	down_read(&dev->lock);
	heap = ion_find_heap_locked(dev, heap_id_mask);
	if (!heap) {
		up_read(&dev->lock);
		return ERR_PTR(-ENODEV);
	}
	buffer = ion_buffer_create(dev, heap, aligned_len, flags);
	up_read(&dev->lock);
	if (IS_ERR(buffer))
		return ERR_CAST(buffer);

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle) {
		dma_buf_put(buffer->ion_dmabuf);
		return ERR_PTR(-ENOMEM);
	}

	kref_init(&handle->ref);
	handle->client = client;
	handle->buffer = buffer;
	RB_CLEAR_NODE(&handle->node);

	mutex_lock(&client->lock);
	ret = ion_handle_add_nolock(client, handle);
	if (ret) {
		mutex_unlock(&client->lock);
		kfree(handle);
		dma_buf_put(buffer->ion_dmabuf);
		return ERR_PTR(ret);
	}
	if (grab_handle)
		kref_get(&handle->ref);
	mutex_unlock(&client->lock);

	return handle;
}
EXPORT_SYMBOL(__ion_alloc);

struct ion_handle *ion_alloc(struct ion_client *client, size_t len,
			     size_t align, unsigned int heap_id_mask,
			     unsigned int flags)
{
	return __ion_alloc(client, len, align, heap_id_mask, flags, false);
}
EXPORT_SYMBOL(ion_alloc);

void ion_free(struct ion_client *client, struct ion_handle *handle)
{
	if (IS_ERR_OR_NULL(client) || IS_ERR_OR_NULL(handle))
		return;

	mutex_lock(&client->lock);
	if (!ion_handle_validate(client, handle)) {
		mutex_unlock(&client->lock);
		WARN(1, "%s: invalid handle passed to free\n", __func__);
		return;
	}
	ion_handle_put_nolock(handle);
	mutex_unlock(&client->lock);
}
EXPORT_SYMBOL(ion_free);

void *ion_map_kernel(struct ion_client *client, struct ion_handle *handle)
{
	struct ion_buffer *buffer;
	int ret;

	if (IS_ERR_OR_NULL(client) || IS_ERR_OR_NULL(handle))
		return ERR_PTR(-EINVAL);

	mutex_lock(&client->lock);
	if (!ion_handle_validate(client, handle)) {
		mutex_unlock(&client->lock);
		return ERR_PTR(-EINVAL);
	}
	buffer = handle->buffer;
	get_dma_buf(buffer->ion_dmabuf);
	mutex_unlock(&client->lock);

	mutex_lock(&buffer->lock);
	if (buffer->kmap_cnt > 0) {
		buffer->kmap_cnt++;
		mutex_unlock(&buffer->lock);
		dma_buf_put(buffer->ion_dmabuf);
		return buffer->vaddr;
	}

	if (buffer->backing_dmabuf)
		ret = dma_buf_vmap_unlocked(buffer->backing_dmabuf,
					    &buffer->map);
	else
		ret = ion_fb_vmap(buffer->ion_dmabuf, &buffer->map);

	if (ret) {
		mutex_unlock(&buffer->lock);
		dma_buf_put(buffer->ion_dmabuf);
		return ERR_PTR(ret);
	}

	buffer->vaddr = buffer->map.is_iomem ?
			(void __force *)buffer->map.vaddr_iomem :
			buffer->map.vaddr;
	buffer->kmap_cnt = 1;
	mutex_unlock(&buffer->lock);
	dma_buf_put(buffer->ion_dmabuf);
	return buffer->vaddr;
}
EXPORT_SYMBOL(ion_map_kernel);

void ion_unmap_kernel(struct ion_client *client, struct ion_handle *handle)
{
	struct ion_buffer *buffer;

	if (IS_ERR_OR_NULL(client) || IS_ERR_OR_NULL(handle))
		return;

	mutex_lock(&client->lock);
	if (!ion_handle_validate(client, handle)) {
		mutex_unlock(&client->lock);
		return;
	}
	buffer = handle->buffer;
	get_dma_buf(buffer->ion_dmabuf);
	mutex_unlock(&client->lock);

	mutex_lock(&buffer->lock);
	if (buffer->kmap_cnt > 0 && --buffer->kmap_cnt == 0) {
		if (buffer->backing_dmabuf)
			dma_buf_vunmap_unlocked(buffer->backing_dmabuf,
						&buffer->map);
		else
			ion_fb_vunmap(buffer->ion_dmabuf, &buffer->map);
		buffer->vaddr = NULL;
	}
	mutex_unlock(&buffer->lock);
	dma_buf_put(buffer->ion_dmabuf);
}
EXPORT_SYMBOL(ion_unmap_kernel);

struct dma_buf *ion_share_dma_buf(struct ion_client *client,
				  struct ion_handle *handle)
{
	struct dma_buf *dmabuf;

	if (IS_ERR_OR_NULL(client) || IS_ERR_OR_NULL(handle))
		return ERR_PTR(-EINVAL);

	mutex_lock(&client->lock);
	if (!ion_handle_validate(client, handle)) {
		mutex_unlock(&client->lock);
		return ERR_PTR(-EINVAL);
	}
	dmabuf = handle->buffer->ion_dmabuf;
	get_dma_buf(dmabuf);
	mutex_unlock(&client->lock);
	return dmabuf;
}
EXPORT_SYMBOL(ion_share_dma_buf);

int ion_share_dma_buf_fd(struct ion_client *client, struct ion_handle *handle)
{
	struct dma_buf *dmabuf;
	int fd;

	dmabuf = ion_share_dma_buf(client, handle);
	if (IS_ERR(dmabuf))
		return PTR_ERR(dmabuf);

	fd = dma_buf_fd(dmabuf, O_CLOEXEC);
	if (fd < 0)
		dma_buf_put(dmabuf);
	return fd;
}
EXPORT_SYMBOL(ion_share_dma_buf_fd);

static struct ion_buffer *ion_wrap_external_dmabuf(struct ion_device *dev,
						   struct dma_buf *ext_dmabuf)
{
	DEFINE_DMA_BUF_EXPORT_INFO(exp_info);
	struct ion_buffer *buf;
	struct ion_heap *mm_heap;
	struct dma_buf *wrapper;
	int ret;

	down_read(&dev->lock);
	mm_heap = ion_find_heap_locked(dev, ION_HEAP_MULTIMEDIA_MASK |
					    BIT(ION_HEAP_TYPE_SYSTEM));
	up_read(&dev->lock);
	if (!mm_heap)
		return ERR_PTR(-ENODEV);

	buf = kzalloc(sizeof(*buf), GFP_KERNEL);
	if (!buf)
		return ERR_PTR(-ENOMEM);

	mutex_init(&buf->lock);
	buf->dev = dev;
	buf->heap = mm_heap;
	buf->size = ext_dmabuf->size;
	buf->imported_external = true;
	get_dma_buf(ext_dmabuf);
	buf->backing_dmabuf = ext_dmabuf;

	ret = ion_buffer_attach_sg(buf);
	if (ret) {
		dma_buf_put(ext_dmabuf);
		kfree(buf);
		return ERR_PTR(ret);
	}

	if (ion_is_mm_heap(mm_heap->type)) {
		buf->priv_virt = kzalloc(sizeof(struct ion_mm_buffer_info),
					 GFP_KERNEL);
		if (!buf->priv_virt) {
			dma_buf_unmap_attachment_unlocked(buf->backing_attach,
							  buf->sg_table,
							  DMA_BIDIRECTIONAL);
			dma_buf_detach(ext_dmabuf, buf->backing_attach);
			dma_buf_put(ext_dmabuf);
			kfree(buf);
			return ERR_PTR(-ENOMEM);
		}
		atomic64_add(buf->size, &dev->mm_total_bytes);
	}

	exp_info.ops = &ion_compat_dmabuf_ops;
	exp_info.size = buf->size;
	exp_info.flags = O_RDWR | O_CLOEXEC;
	exp_info.priv = buf;
	wrapper = dma_buf_export(&exp_info);
	if (IS_ERR(wrapper)) {
		if (ion_is_mm_heap(mm_heap->type)) {
			atomic64_sub(buf->size, &dev->mm_total_bytes);
			kfree(buf->priv_virt);
		}
		if (buf->backing_attach) {
			dma_buf_unmap_attachment_unlocked(buf->backing_attach,
							  buf->sg_table,
							  DMA_BIDIRECTIONAL);
			dma_buf_detach(ext_dmabuf, buf->backing_attach);
		}
		dma_buf_put(ext_dmabuf);
		kfree(buf);
		return ERR_CAST(wrapper);
	}
	buf->ion_dmabuf = wrapper;
	return buf;
}

struct ion_handle *ion_import_dma_buf(struct ion_client *client,
				      struct dma_buf *dmabuf)
{
	struct ion_buffer *buffer;
	struct ion_handle *handle;
	bool own_new_wrapper = false;
	int ret;

	if (IS_ERR_OR_NULL(client) || IS_ERR_OR_NULL(dmabuf))
		return ERR_PTR(-EINVAL);

	if (dmabuf->ops == &ion_compat_dmabuf_ops) {
		buffer = dmabuf->priv;
		get_dma_buf(buffer->ion_dmabuf);
	} else {
		buffer = ion_wrap_external_dmabuf(client->dev, dmabuf);
		if (IS_ERR(buffer))
			return ERR_CAST(buffer);
		own_new_wrapper = true;
	}

	mutex_lock(&client->lock);
	handle = ion_handle_lookup_nolock(client, buffer);
	if (handle) {
		kref_get(&handle->ref);
		mutex_unlock(&client->lock);
		/* Existing handle already holds a ref on ion_dmabuf */
		dma_buf_put(buffer->ion_dmabuf);
		return handle;
	}

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle) {
		mutex_unlock(&client->lock);
		dma_buf_put(buffer->ion_dmabuf);
		return ERR_PTR(-ENOMEM);
	}

	kref_init(&handle->ref);
	handle->client = client;
	handle->buffer = buffer;
	RB_CLEAR_NODE(&handle->node);

	ret = ion_handle_add_nolock(client, handle);
	if (ret) {
		mutex_unlock(&client->lock);
		kfree(handle);
		dma_buf_put(buffer->ion_dmabuf);
		return ERR_PTR(ret);
	}
	mutex_unlock(&client->lock);
	(void)own_new_wrapper;
	return handle;
}
EXPORT_SYMBOL(ion_import_dma_buf);

struct ion_handle *ion_import_dma_buf_fd(struct ion_client *client, int fd)
{
	struct dma_buf *dmabuf;
	struct ion_handle *handle;

	if (fd < 0)
		return ERR_PTR(-EBADF);

	dmabuf = dma_buf_get(fd);
	if (IS_ERR(dmabuf))
		return ERR_CAST(dmabuf);

	handle = ion_import_dma_buf(client, dmabuf);
	dma_buf_put(dmabuf);
	return handle;
}
EXPORT_SYMBOL(ion_import_dma_buf_fd);

int ion_phys(struct ion_client *client, struct ion_handle *handle,
	     ion_phys_addr_t *addr, size_t *len)
{
	struct ion_buffer *buffer;
	int ret = 0;

	if (IS_ERR_OR_NULL(client) || IS_ERR_OR_NULL(handle) || !addr || !len)
		return -EINVAL;

	mutex_lock(&client->lock);
	if (!ion_handle_validate(client, handle)) {
		mutex_unlock(&client->lock);
		return -EINVAL;
	}
	buffer = handle->buffer;
	get_dma_buf(buffer->ion_dmabuf);
	mutex_unlock(&client->lock);

	mutex_lock(&buffer->lock);
	if ((unsigned int)buffer->heap->type == ION_HEAP_TYPE_FB) {
		*addr = buffer->fb_phys;
		*len = buffer->size;
	} else if (ion_is_mm_heap(buffer->heap->type)) {
		struct ion_mm_buffer_info *info = buffer->priv_virt;

		if (info && info->mva) {
			*addr = info->mva;
			*len = buffer->size;
		} else {
			ret = -EINVAL;
		}
	} else if (buffer->sg_table && buffer->sg_table->nents == 1) {
		*addr = sg_dma_address(buffer->sg_table->sgl);
		*len = buffer->size;
	} else {
		ret = -EINVAL;
	}
	mutex_unlock(&buffer->lock);
	dma_buf_put(buffer->ion_dmabuf);
	return ret;
}
EXPORT_SYMBOL(ion_phys);

struct sg_table *ion_sg_table(struct ion_client *client,
			      struct ion_handle *handle)
{
	struct sg_table *table;

	if (IS_ERR_OR_NULL(client) || IS_ERR_OR_NULL(handle))
		return ERR_PTR(-EINVAL);

	mutex_lock(&client->lock);
	if (!ion_handle_validate(client, handle)) {
		mutex_unlock(&client->lock);
		return ERR_PTR(-EINVAL);
	}
	table = handle->buffer->sg_table;
	mutex_unlock(&client->lock);
	return table ? table : ERR_PTR(-EINVAL);
}
EXPORT_SYMBOL(ion_sg_table);

int ion_compat_query_heaps(struct ion_device *dev,
			   struct ion_heap_query *query)
{
	struct ion_heap_data __user *ubuf;
	struct ion_heap_data data;
	struct ion_heap *heap;
	u32 cnt = 0, max_cnt;

	if (!dev || !query)
		return -EINVAL;

	if (!query->heaps) {
		down_read(&dev->lock);
		list_for_each_entry(heap, &dev->heaps, node)
			cnt++;
		up_read(&dev->lock);
		query->cnt = cnt;
		return 0;
	}

	max_cnt = min_t(u32, query->cnt, ION_NUM_HEAP_IDS);
	ubuf = u64_to_user_ptr(query->heaps);

	down_read(&dev->lock);
	list_for_each_entry(heap, &dev->heaps, node) {
		if (cnt >= max_cnt)
			break;
		memset(&data, 0, sizeof(data));
		strscpy(data.name, heap->name, sizeof(data.name));
		data.type = heap->type;
		data.heap_id = heap->id;
		if (copy_to_user(ubuf + cnt, &data, sizeof(data))) {
			up_read(&dev->lock);
			return -EFAULT;
		}
		cnt++;
	}
	up_read(&dev->lock);
	query->cnt = cnt;
	return 0;
}

int ion_compat_sync_fd(struct ion_device *dev, int fd)
{
	struct dma_buf *dmabuf;
	int ret;

	if (fd < 0)
		return -EBADF;

	dmabuf = dma_buf_get(fd);
	if (IS_ERR(dmabuf))
		return PTR_ERR(dmabuf);

	ret = dma_buf_begin_cpu_access(dmabuf, DMA_BIDIRECTIONAL);
	if (!ret)
		ret = dma_buf_end_cpu_access(dmabuf, DMA_BIDIRECTIONAL);
	dma_buf_put(dmabuf);
	return ret;
}

/* ---------- Device initialization ---------- */

static struct platform_device *ion_compat_pdev;

static struct ion_heap ion_default_heaps[] = {
	{
		.type = ION_HEAP_TYPE_SYSTEM,
		.id = ION_HEAP_TYPE_SYSTEM,
		.name = "ion_system_heap",
	},
	{
		.type = (enum ion_heap_type)ION_HEAP_TYPE_MULTIMEDIA,
		.id = ION_HEAP_TYPE_MULTIMEDIA,
		.name = "ion_mm_heap",
	},
	{
		.type = (enum ion_heap_type)ION_HEAP_TYPE_MULTIMEDIA_FOR_CAMERA,
		.id = ION_HEAP_TYPE_MULTIMEDIA_FOR_CAMERA,
		.name = "ion_mm_heap_for_camera",
	},
	{
		/* X652: base 0 = per-buffer CMA allocations (see ion_buffer_create) */
		.type = (enum ion_heap_type)ION_HEAP_TYPE_FB,
		.id = ION_HEAP_TYPE_FB,
		.name = "ion_fb_heap",
	},
	{
		.type = (enum ion_heap_type)ION_HEAP_TYPE_MULTIMEDIA_SEC,
		.id = ION_HEAP_TYPE_MULTIMEDIA_SEC,
		.name = "ion_sec_heap",
	},
};

static int __init ion_compat_init(void)
{
	struct ion_device *idev;
	int i, ret;

	idev = kzalloc(sizeof(*idev), GFP_KERNEL);
	if (!idev)
		return -ENOMEM;

	init_rwsem(&idev->lock);
	INIT_LIST_HEAD(&idev->heaps);
	mutex_init(&idev->client_lock);
	idev->clients = RB_ROOT;
	atomic64_set(&idev->mm_total_bytes, 0);

	ion_compat_pdev = platform_device_register_simple("mtk-ion-compat", -1,
							  NULL, 0);
	if (IS_ERR(ion_compat_pdev)) {
		ret = PTR_ERR(ion_compat_pdev);
		ion_compat_pdev = NULL;
		goto err_free;
	}
	dma_coerce_mask_and_coherent(&ion_compat_pdev->dev, DMA_BIT_MASK(36));
	idev->dma_dev = &ion_compat_pdev->dev;

	/* X652: FB buffers are scanned out by OVL0, which reads 32-bit physical addresses */
	ion_fb_pdev = platform_device_register_simple("mtk-ion-compat-fb", -1, NULL, 0);
	if (IS_ERR(ion_fb_pdev)) {
		ret = PTR_ERR(ion_fb_pdev);
		ion_fb_pdev = NULL;
		goto err_pdev;
	}
	dma_coerce_mask_and_coherent(&ion_fb_pdev->dev, DMA_BIT_MASK(32));
	ion_fb_dma_dev = &ion_fb_pdev->dev;

	idev->dev.minor = MISC_DYNAMIC_MINOR;
	idev->dev.name = "ion";
	idev->dev.fops = &ion_compat_fops;
	idev->dev.parent = idev->dma_dev;

	ret = misc_register(&idev->dev);
	if (ret) {
		pr_err("[ION] failed to register /dev/ion: %d\n", ret);
		goto err_pdev;
	}

	for (i = 0; i < ARRAY_SIZE(ion_default_heaps); i++) {
		ret = ion_compat_add_heap(idev, &ion_default_heaps[i]);
		if (ret)
			pr_warn("[ION] failed to add heap %s: %d\n",
				ion_default_heaps[i].name, ret);
	}

	g_ion_device = idev;
	pr_info("[ION] ion-compat initialized over DMA-BUF heaps (/dev/ion)\n");
	return 0;

err_pdev:
	if (ion_fb_pdev)
		platform_device_unregister(ion_fb_pdev);
	ion_fb_pdev = NULL;
	ion_fb_dma_dev = NULL;
	platform_device_unregister(ion_compat_pdev);
	ion_compat_pdev = NULL;
err_free:
	kfree(idev);
	return ret;
}
subsys_initcall_sync(ion_compat_init);

MODULE_DESCRIPTION("MediaTek ION Compatibility Layer over DMA-BUF Heaps");
MODULE_AUTHOR("kelexine <https://github.com/kelexine>");
MODULE_LICENSE("GPL");
/* X652 6.12: MODULE_IMPORT_NS() stringifies its argument (module.h:302) */
MODULE_IMPORT_NS(DMA_BUF);
/* X652 6.12: dma_heap_find/dma_heap_buffer_alloc/dma_heap_put are plain
 * EXPORT_SYMBOL_GPL in the pinned ACK (drivers/dma-buf/dma-heap.c:89,127),
 * no DMA_BUF_HEAP namespace to import. */
