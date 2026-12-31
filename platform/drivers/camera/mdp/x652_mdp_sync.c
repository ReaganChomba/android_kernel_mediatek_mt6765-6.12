// SPDX-License-Identifier: GPL-2.0
/*
 * X652 /dev/mdp_sync: the 4.9 MDP sync timeline for the stock libdpframework.so.
 *
 * DpSync::createTimeline opens /dev/mdp_sync, then /dev/sw_sync, then
 * /sys/kernel/debug/sync/sw_sync, and uses CREATE_FENCE 0xc0285700 (40 bytes) and INC
 * 0x40045701. 6.12 user builds have no sw_sync device (the GKI sw_sync is a debugfs file
 * behind CONFIG_SW_SYNC), so the 4.9 device is ported.
 *
 * Port of the X652 4.9 drivers/misc/mediatek/cmdq/mdp_sync/mdp_fence.c (see SOURCES):
 * the same ABI, the same timeline (one per open file, named after the opening task), the
 * same 500-fence limit and the same ioctl handling. The 4.9 code is the 4.9 sw_sync with
 * struct fence; here it uses struct dma_fence and the 6.12 helpers, as the 6.12
 * drivers/dma-buf/sw_sync.c does.
 */
#include <linux/atomic.h>
#include <linux/dma-fence.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/kref.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/rbtree.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/sync_file.h>
#include <linux/uaccess.h>

struct mdp_sync_create_fence_data {
	__u32	value;
	char	name[32];
	__s32	fence;	/* fd of new fence */
};

#define MDP_SYNC_IOC_MAGIC		'W'
#define MDP_SYNC_IOC_CREATE_FENCE	_IOWR(MDP_SYNC_IOC_MAGIC, 0, \
					      struct mdp_sync_create_fence_data)
#define MDP_SYNC_IOC_INC		_IOW(MDP_SYNC_IOC_MAGIC, 1, __u32)

static atomic_t fd_counter;
#define fd_max 500

struct sync_timeline {
	struct kref		kref;
	char			name[32];
	u64			context;
	int			value;
	struct rb_root		pt_tree;
	struct list_head	pt_list;
	spinlock_t		lock;
};

struct sync_pt {
	struct dma_fence base;
	struct list_head link;
	struct rb_node node;
};

static const struct dma_fence_ops timeline_fence_ops;

static inline struct sync_timeline *fence_parent(struct dma_fence *fence)
{
	return container_of(fence->lock, struct sync_timeline, lock);
}

static inline struct sync_pt *fence_to_sync_pt(struct dma_fence *fence)
{
	if (fence->ops != &timeline_fence_ops)
		return NULL;
	return container_of(fence, struct sync_pt, base);
}

static struct sync_timeline *mdp_timeline_create(const char *name)
{
	struct sync_timeline *obj;

	obj = kzalloc(sizeof(*obj), GFP_KERNEL);
	if (!obj)
		return NULL;
	kref_init(&obj->kref);
	obj->context = dma_fence_context_alloc(1);
	strscpy(obj->name, name, sizeof(obj->name));
	obj->pt_tree = RB_ROOT;
	INIT_LIST_HEAD(&obj->pt_list);
	spin_lock_init(&obj->lock);
	return obj;
}

static void sync_timeline_free(struct kref *kref)
{
	kfree(container_of(kref, struct sync_timeline, kref));
}

static void sync_timeline_get(struct sync_timeline *obj)
{
	kref_get(&obj->kref);
}

static void sync_timeline_put(struct sync_timeline *obj)
{
	kref_put(&obj->kref, sync_timeline_free);
}

static const char *timeline_fence_get_driver_name(struct dma_fence *fence)
{
	return "mdp_sync";
}

static const char *timeline_fence_get_timeline_name(struct dma_fence *fence)
{
	return fence_parent(fence)->name;
}

static void timeline_fence_release(struct dma_fence *fence)
{
	struct sync_pt *pt = fence_to_sync_pt(fence);
	struct sync_timeline *parent = fence_parent(fence);
	unsigned long flags;

	spin_lock_irqsave(fence->lock, flags);
	if (!list_empty(&pt->link)) {
		list_del(&pt->link);
		rb_erase(&pt->node, &parent->pt_tree);
	}
	spin_unlock_irqrestore(fence->lock, flags);
	sync_timeline_put(parent);
	dma_fence_free(fence);
	atomic_dec(&fd_counter);
}

static bool timeline_fence_signaled(struct dma_fence *fence)
{
	struct sync_timeline *parent = fence_parent(fence);

	return !__dma_fence_is_later(fence->seqno, parent->value, fence->ops);
}

static void timeline_fence_value_str(struct dma_fence *fence, char *str, int size)
{
	snprintf(str, size, "%llu", fence->seqno);
}

static void timeline_fence_timeline_value_str(struct dma_fence *fence, char *str,
					      int size)
{
	snprintf(str, size, "%d", fence_parent(fence)->value);
}

static const struct dma_fence_ops timeline_fence_ops = {
	.get_driver_name = timeline_fence_get_driver_name,
	.get_timeline_name = timeline_fence_get_timeline_name,
	.signaled = timeline_fence_signaled,
	.release = timeline_fence_release,
	.fence_value_str = timeline_fence_value_str,
	.timeline_value_str = timeline_fence_timeline_value_str,
};

static void sync_timeline_signal(struct sync_timeline *obj, unsigned int inc)
{
	struct sync_pt *pt, *next;

	spin_lock_irq(&obj->lock);
	obj->value += inc;
	list_for_each_entry_safe(pt, next, &obj->pt_list, link) {
		if (!timeline_fence_signaled(&pt->base))
			break;
		list_del_init(&pt->link);
		rb_erase(&pt->node, &obj->pt_tree);
		/*
		 * A signal callback may release the last reference to this fence, causing it
		 * to be freed. That operation has to be last to avoid a use after free inside
		 * this loop, and must be after we remove the fence from the timeline in order
		 * to prevent deadlocking on timeline->lock inside timeline_fence_release().
		 */
		dma_fence_signal_locked(&pt->base);
	}
	spin_unlock_irq(&obj->lock);
}

static struct sync_pt *sync_pt_create(struct sync_timeline *obj, unsigned int value)
{
	struct sync_pt *pt;

	pt = kzalloc(sizeof(*pt), GFP_KERNEL);
	if (!pt)
		return NULL;
	sync_timeline_get(obj);
	dma_fence_init(&pt->base, &timeline_fence_ops, &obj->lock, obj->context, value);
	atomic_inc(&fd_counter);
	INIT_LIST_HEAD(&pt->link);

	spin_lock_irq(&obj->lock);
	if (!dma_fence_is_signaled_locked(&pt->base)) {
		struct rb_node **p = &obj->pt_tree.rb_node;
		struct rb_node *parent = NULL;

		while (*p) {
			struct sync_pt *other;
			int cmp;

			parent = *p;
			other = rb_entry(parent, typeof(*pt), node);
			cmp = value - other->base.seqno;
			if (cmp > 0) {
				p = &parent->rb_right;
			} else if (cmp < 0) {
				p = &parent->rb_left;
			} else {
				if (dma_fence_get_rcu(&other->base)) {
					spin_unlock_irq(&obj->lock);
					dma_fence_put(&pt->base);
					return other;
				}
				p = &parent->rb_left;
			}
		}
		rb_link_node(&pt->node, parent, p);
		rb_insert_color(&pt->node, &obj->pt_tree);

		parent = rb_next(&pt->node);
		list_add_tail(&pt->link,
			      parent ? &rb_entry(parent, typeof(*pt), node)->link : &obj->pt_list);
	}
	spin_unlock_irq(&obj->lock);
	return pt;
}

/* opening mdp_sync creates a new sync obj */
static int mdp_sync_open(struct inode *inode, struct file *file)
{
	struct sync_timeline *obj;
	char task_comm[TASK_COMM_LEN];

	get_task_comm(task_comm, current);
	obj = mdp_timeline_create(task_comm);
	if (!obj)
		return -ENOMEM;
	file->private_data = obj;
	return 0;
}

static int mdp_sync_release(struct inode *inode, struct file *file)
{
	struct sync_timeline *obj = file->private_data;
	struct sync_pt *pt, *next;

	/* As 6.12 sw_sync: signal what is still pending so no waiter hangs forever. */
	spin_lock_irq(&obj->lock);
	list_for_each_entry_safe(pt, next, &obj->pt_list, link) {
		dma_fence_set_error(&pt->base, -ENOENT);
		dma_fence_signal_locked(&pt->base);
	}
	spin_unlock_irq(&obj->lock);
	sync_timeline_put(obj);
	return 0;
}

static long mdp_sync_ioctl_create_fence(struct sync_timeline *obj, unsigned long arg)
{
	struct mdp_sync_create_fence_data data;
	struct sync_file *sync_file;
	struct sync_pt *pt;
	int fd, err;

	if (atomic_read(&fd_counter) > fd_max)
		return -EFAULT;
	fd = get_unused_fd_flags(O_CLOEXEC);
	if (fd < 0)
		return fd;
	if (copy_from_user(&data, (void __user *)arg, sizeof(data))) {
		err = -EFAULT;
		goto err;
	}
	pt = sync_pt_create(obj, data.value);
	if (!pt) {
		err = -ENOMEM;
		goto err;
	}
	sync_file = sync_file_create(&pt->base);
	dma_fence_put(&pt->base);
	if (!sync_file) {
		err = -ENOMEM;
		goto err;
	}
	data.fence = fd;
	if (copy_to_user((void __user *)arg, &data, sizeof(data))) {
		fput(sync_file->file);
		err = -EFAULT;
		goto err;
	}
	fd_install(fd, sync_file->file);
	return 0;
err:
	put_unused_fd(fd);
	return err;
}

static long mdp_sync_ioctl_inc(struct sync_timeline *obj, unsigned long arg)
{
	u32 value;

	if (copy_from_user(&value, (void __user *)arg, sizeof(value)))
		return -EFAULT;
	while (value > INT_MAX) {
		sync_timeline_signal(obj, INT_MAX);
		value -= INT_MAX;
	}
	sync_timeline_signal(obj, value);
	return 0;
}

static long mdp_sync_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct sync_timeline *obj = file->private_data;

	BUILD_BUG_ON(MDP_SYNC_IOC_CREATE_FENCE != 0xc0285700);
	BUILD_BUG_ON(MDP_SYNC_IOC_INC != 0x40045701);
	switch (cmd) {
	case MDP_SYNC_IOC_CREATE_FENCE:
		return mdp_sync_ioctl_create_fence(obj, arg);
	case MDP_SYNC_IOC_INC:
		return mdp_sync_ioctl_inc(obj, arg);
	default:
		return -ENOTTY;
	}
}

static const struct file_operations mdp_sync_fops = {
	.owner		= THIS_MODULE,
	.open		= mdp_sync_open,
	.release	= mdp_sync_release,
	.unlocked_ioctl	= mdp_sync_ioctl,
	.compat_ioctl	= mdp_sync_ioctl,
};

static struct miscdevice mdp_sync_dev = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "mdp_sync",
	.fops	= &mdp_sync_fops,
};

module_misc_device(mdp_sync_dev);

MODULE_DESCRIPTION("X652 /dev/mdp_sync timeline (4.9 mdp_fence port)");
MODULE_LICENSE("GPL");
