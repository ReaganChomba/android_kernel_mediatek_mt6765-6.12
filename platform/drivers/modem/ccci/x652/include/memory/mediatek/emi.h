/* SPDX-License-Identifier: GPL-2.0 */
/*
 * X652 shim for <memory/mediatek/emi.h>: eccci/fsm/ccci_fsm.c includes it but
 * uses nothing from it for MD_GENERATION 6293 (the EMI MPU calls are 6297+).
 * Empty on purpose: the CCCI port never changes the EMI MPU (the preloader
 * programs the MD region; it is left alone).
 */
#ifndef _X652_MEMORY_MEDIATEK_EMI_H
#define _X652_MEMORY_MEDIATEK_EMI_H
#endif
