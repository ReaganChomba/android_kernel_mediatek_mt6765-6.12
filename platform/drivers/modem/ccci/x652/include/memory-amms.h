/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X652 shim for <memory-amms.h>. MT6765 has no AMMS driver on 4.9 or 6.12;
 * ccci_modem.c carries __weak fallbacks (allocate returns 0, free returns 0),
 * which are what runs. These are their prototypes.
 */
#ifndef _X652_MEMORY_AMMS_H
#define _X652_MEMORY_AMMS_H

#include <linux/types.h>

phys_addr_t amms_cma_allocate(unsigned long size);
int amms_cma_free(phys_addr_t addr, unsigned long size);

#endif
