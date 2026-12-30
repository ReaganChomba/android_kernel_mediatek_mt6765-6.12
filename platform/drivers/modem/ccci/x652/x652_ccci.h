/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X652 6.12 CCCI glue: the one module init of ccci_md_all.ko and the gate
 * that keeps the modem off.
 */
#ifndef _X652_CCCI_H
#define _X652_CCCI_H

#include <linux/types.h>

/*
 * True only if this load may start MD1 or touch it (start, power-on, force
 * assert): power_on=1 and probe_hw=1 module parameters (both default 0),
 * LK loaded MD1 without error, and LK's MD1 ROM/RAM, share memory and CCB
 * ranges are reserved ccci carve-outs. Logs the decision with the caller's
 * name. With the default parameters it is always false.
 */
bool x652_ccci_power_on_allowed(int md_id, const char *what);

/* MD1 power state as the 4.9 power-on/power-off sequence left it. */
void x652_ccci_note_md1_power(bool on);
bool x652_ccci_md1_powered(void);

/* Platform driver registration, formerly each file's module_init. */
int x652_ccci_modem_register(void);
void x652_ccci_modem_unregister(void);
int x652_ccci_cldma_register(void);
void x652_ccci_cldma_unregister(void);
int x652_ccci_ccif_register(void);
void x652_ccci_ccif_unregister(void);
int x652_ccci_rtc_register(void);
void x652_ccci_rtc_unregister(void);

#endif
