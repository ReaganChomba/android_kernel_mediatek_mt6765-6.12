# SPDX-License-Identifier: GPL-2.0

ccflags-y += -I$(src)/include
ccflags-$(CONFIG_MTK_M4U) += -I$(srctree)/drivers/misc/mediatek/m4u/$(MTK_PLATFORM)
ccflags-$(CONFIG_MTK_M4U) += -I$(srctree)/drivers/misc/mediatek/m4u/2.0

obj-$(CONFIG_MTK_ION) += ion-compat.o
ion-compat-y := ion_compat_core.o ion_compat_ioctl.o ion_compat_mtk.o

obj-$(CONFIG_MTK_ION_COMPAT_KUNIT_TEST) += ion_compat_kunit.o
