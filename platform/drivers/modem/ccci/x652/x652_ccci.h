/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X652 6.12 CCCI glue: the one module init of ccci_md_all.ko and the gate
 * that keeps the modem off.
 */
#ifndef _X652_CCCI_H
#define _X652_CCCI_H

#include <linux/types.h>

/*
 * True only if this build may start MD1 or touch it (start, power-on, force
 * assert). In this stage it is always false: the power-on sequence and its
 * helpers are ported from 4.9 but untested on the device, so loading the
 * module, even with probe_hw=1, can never start the modem. Logs the refusal
 * with the caller's name.
 */
bool x652_ccci_power_on_allowed(int md_id, const char *what);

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
