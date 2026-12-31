/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X652 6.12 port: replacement for the 4.9 set_fs(KERNEL_DS) window.
 *
 * 4.9 tee_client_api.c calls the /dev/tee0 ioctl handlers of tee_core.c with
 * kernel pointers inside set_fs(KERNEL_DS) ... set_fs(old_fs) (4.9
 * tee/tee_client_api.c:37-52, 66-73). set_fs() no longer exists, so the
 * caller marks its own task for the same window (teei_kds_enter/exit, per
 * task like 4.9's addr_limit) and the user-copy calls of tee_core.c use
 * plain memory copies only while the current task is marked. User space
 * callers are never marked and keep copy_{from,to}_user/get_user/put_user.
 */
#ifndef X652_TEEI_KDS_H
#define X652_TEEI_KDS_H

#include <linux/string.h>
#include <linux/types.h>
#include <linux/uaccess.h>

void teei_kds_enter(void);
void teei_kds_exit(void);
bool teei_kds_active(void);

static inline unsigned long teei_copy_from_user(void *to, const void __user *from,
						unsigned long n)
{
	if (teei_kds_active()) {
		memcpy(to, (__force const void *)from, n);
		return 0;
	}
	return copy_from_user(to, from, n);
}

static inline unsigned long teei_copy_to_user(void __user *to, const void *from,
					      unsigned long n)
{
	if (teei_kds_active()) {
		memcpy((__force void *)to, from, n);
		return 0;
	}
	return copy_to_user(to, from, n);
}

#define teei_get_user(x, ptr)						\
({									\
	int __teei_r = 0;						\
	if (teei_kds_active())						\
		(x) = *(__force typeof(*(ptr)) *)(ptr);			\
	else								\
		__teei_r = get_user(x, ptr);				\
	__teei_r;							\
})

#define teei_put_user(x, ptr)						\
({									\
	int __teei_r = 0;						\
	if (teei_kds_active())						\
		*(__force typeof(*(ptr)) *)(ptr) = (x);			\
	else								\
		__teei_r = put_user(x, ptr);				\
	__teei_r;							\
})

#endif
