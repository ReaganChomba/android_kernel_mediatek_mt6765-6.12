/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X652 6.12 CCCI glue: the one module init of ccci_md_all.ko and the gate
 * that keeps the modem off.
 */
#ifndef _X652_CCCI_H
#define _X652_CCCI_H

#include <linux/types.h>

/*
 * True only if this build may run the MD1 power-on/start sequence. In this
 * stage it is always false: the sequence still depends on not-ported shims
 * (clkbuf, PBM, SPM, vcore), so loading the module can never start the modem.
 * Logs the refusal with the caller's name.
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
