/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X652 MDP/GCE: the 4.9 CMDQ v3 name tables (x652_mdp_tables.c).
 * Struct layouts: 4.9 cmdq_helper_ext.h:627-631 and cmdq_core.h:771-774.
 */
#ifndef X652_MDP_TABLES_H
#define X652_MDP_TABLES_H

#include <linux/types.h>

struct cmdq_event_table {
	u16 event;	/* cmdq event enum value */
	const char *event_name;
	const char *dts_name;
};

struct cmdq_subsys_dts_name {
	const char *name;
	const char *group;
};

extern const struct cmdq_event_table x652_cmdq_events[];
extern const u32 x652_cmdq_events_count;
extern const struct cmdq_subsys_dts_name x652_cmdq_subsys[];
extern const u32 x652_cmdq_subsys_count;

#endif
