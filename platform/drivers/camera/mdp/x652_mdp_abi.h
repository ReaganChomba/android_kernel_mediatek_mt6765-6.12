/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X652 /dev/mtk_cmdq ABI of the stock Android 9 64-bit libdpframework.so.
 *
 * Restated from the X652 4.9 tree (see SOURCES), field for field:
 *   cmdq/kernel-headers/cmdq_v3_driver.h:19-108   usage struct, ioctls 1-12
 *   cmdq/kernel-headers/cmdq_v3_def.h:135-157      SubsysStruct, cmdqDTSDataStruct
 *   cmdq/v3/cmdq_x652_mdp.h                         meta ops, op_meta, mdp_submit/_wait/
 *                                                   _readback/_read_readback, ioctls 20-24
 *   cmdq/v3/cmdq_event_common.h:601                 CMDQ_SYNC_TOKEN_MAX = 0x3FF
 *   cmdq/v3/cmdq_subsys_common.h                    CMDQ_SUBSYS_MAX_COUNT (44)
 *   cmdq/v3/mt6765/cmdq_engine.h                    CMDQ_MAX_ENGINE_COUNT (55)
 * The 4.9 secure-data struct (cmdqSecDataStruct, 256 bytes, first member bool isSecure) is
 * kept opaque: the X652 kernel never executes secure jobs (4.9 cmdq_x652_mdp.c returns
 * -EOPNOTSUPP for them, as this driver does).
 *
 * The sizes were compiled from the 4.9 headers with gcc (LP64) and match the constants in
 * the stock library: ASYNC_EXEC 0x41487814 (328), ASYNC_WAIT 0x80307815 (48), ALLOC/FREE
 * 0x40087816/7 (8), READ 0x40187818 (24), QUERY_DTS 0x5790780b (6032), QUERY_USAGE
 * 0x40dc7804 (220). The BUILD_BUG_ONs in x652_mdp.c hold them.
 */
#ifndef X652_MDP_ABI_H
#define X652_MDP_ABI_H

#include <linux/ioctl.h>
#include <linux/types.h>
#include "cmdq_event_common.h"
#include "cmdq_subsys_common.h"

#define CMDQ_MAX_ENGINE_COUNT		55	/* mt6765/cmdq_engine.h CMDQ_MAX_ENGINE_COUNT */
#define CMDQ_MAX_MDP_PA_BASE_COUNT	1	/* cmdq_v3_def.h: CMDQ_MDP_PA_BASE_MM_MUTEX only */
#define CMDQ_SUBSYS_GRPNAME_MAX		30

typedef u64 cmdqU32Ptr_t;

struct cmdqUsageInfoStruct {
	u32 count[CMDQ_MAX_ENGINE_COUNT];
};

struct SubsysStruct {
	u32 msb;
	s32 subsysID;
	u32 mask;
	char grpName[CMDQ_SUBSYS_GRPNAME_MAX];
};

struct cmdqDTSDataStruct {
	s32 eventTable[CMDQ_SYNC_TOKEN_MAX];
	struct SubsysStruct subsys[CMDQ_SUBSYS_MAX_COUNT];
	u32 MDPBaseAddress[CMDQ_MAX_MDP_PA_BASE_COUNT];
};

enum CMDQ_META_OP {
	CMDQ_MOP_WRITE = 0,
	CMDQ_MOP_READ,
	CMDQ_MOP_POLL,
	CMDQ_MOP_WAIT,
	CMDQ_MOP_WAIT_NO_CLEAR,
	CMDQ_MOP_CLEAR,
	CMDQ_MOP_SET,
	CMDQ_MOP_ACQUIRE,
	CMDQ_MOP_WRITE_FD,
	CMDQ_MOP_WRITE_FROM_REG,
	CMDQ_MOP_WRITE_SEC,
	CMDQ_MOP_NOP,
};

struct op_meta {
	u8 op;
	u16 engine;
	union {
		u16 offset;
		u16 event;
	};
	union {
		u32 value;
		u32 readback_id;
		u32 fd;
		u32 sec_handle;
		struct {
			u16 from_offset;
			u16 from_engine;
		};
	};
	union {
		u32 mask;
		u32 fd_offset;
		u32 sec_index;
	};
};

struct hw_meta {
	u16 offset;
	u16 engine;
};

struct x652_sec_data {
	u8 is_secure;		/* bool isSecure */
	u8 opaque[255];
} __aligned(8);

struct mdp_submit {
	cmdqU32Ptr_t metas;
	u32 meta_count;
	u32 priority;
	u64 engine_flag;
	u32 prop_size;
	u64 prop_addr;
	u64 readback_ext;
	u32 read_count_v1;
	cmdqU32Ptr_t hw_metas_read_v1;
	u64 job_id;
	struct x652_sec_data secData;
};

struct mdp_read_v1 {
	u32 count;
	cmdqU32Ptr_t ret_values;
};

struct mdp_read_readback {
	u32 count;
	cmdqU32Ptr_t ids;
	cmdqU32Ptr_t ret_values;
};

struct mdp_wait {
	u64 job_id;
	struct mdp_read_v1 read_v1_result;
	struct mdp_read_readback read_result;
};

struct mdp_readback {
	u32 count;
	u32 start_id;
};

#define CMDQ_IOCTL_MAGIC_NUMBER 'x'

#define CMDQ_IOCTL_LOCK_MUTEX		_IOW(CMDQ_IOCTL_MAGIC_NUMBER, 1, int)
#define CMDQ_IOCTL_UNLOCK_MUTEX		_IOR(CMDQ_IOCTL_MAGIC_NUMBER, 2, int)
#define CMDQ_IOCTL_QUERY_USAGE		_IOW(CMDQ_IOCTL_MAGIC_NUMBER, 4, \
					     struct cmdqUsageInfoStruct)
#define CMDQ_IOCTL_QUERY_DTS		_IOW(CMDQ_IOCTL_MAGIC_NUMBER, 11, \
					     struct cmdqDTSDataStruct)
#define CMDQ_IOCTL_NOTIFY_ENGINE	_IOW(CMDQ_IOCTL_MAGIC_NUMBER, 12, u64)
#define CMDQ_IOCTL_ASYNC_EXEC		_IOW(CMDQ_IOCTL_MAGIC_NUMBER, 20, struct mdp_submit)
#define CMDQ_IOCTL_ASYNC_WAIT		_IOR(CMDQ_IOCTL_MAGIC_NUMBER, 21, struct mdp_wait)
#define CMDQ_IOCTL_ALLOC_READBACK_SLOTS	_IOW(CMDQ_IOCTL_MAGIC_NUMBER, 22, \
					     struct mdp_readback)
#define CMDQ_IOCTL_FREE_READBACK_SLOTS	_IOW(CMDQ_IOCTL_MAGIC_NUMBER, 23, \
					     struct mdp_readback)
#define CMDQ_IOCTL_READ_READBACK_SLOTS	_IOW(CMDQ_IOCTL_MAGIC_NUMBER, 24, \
					     struct mdp_read_readback)

#endif
