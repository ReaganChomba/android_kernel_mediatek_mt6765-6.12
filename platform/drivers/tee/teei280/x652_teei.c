// SPDX-License-Identifier: GPL-2.0
/*
 * X652 6.12: the 4.9 Microtrust TEEI 280 driver (drivers/misc/mediatek/teei/280
 * at 4.9 01af30d8e, files in SOURCES.49) as one module.
 *
 * 4.9 linked these objects into vmlinux (obj-y; 280/Makefile:30-36) and ran their
 * initcalls in this order: tee_init (subsys_initcall, tee/tee_core.c:1075), then at
 * device level in link order soter_driver_init (tee/soter/core.c:268),
 * teei_client_init (tz_driver/teei_client_main.c:2194), vfs_init
 * (tz_vfs/vfsFun.c:369), fp_init (teei_fp/fp_func.c:284) and keymaster_init
 * (ut_keymaster/ut_keymaster.c:258). A failing initcall did not stop the later
 * ones; only tee_init is required here because soter needs its class.
 *
 * As in 4.9, nothing talks to the secure OS until teei_daemon issues
 * TEEI_CONFIG_IOCTL_INIT_TEEI on /dev/teei_config (teei_client_main.c:938).
 */
#include <linux/module.h>
#include <linux/printk.h>

int tee_init(void);
void tee_exit(void);
int soter_driver_init(void);
void soter_driver_exit(void);
int teei_client_init(void);
void teei_client_exit(void);
int vfs_init(void);
void vfs_exit(void);
int fp_init(void);
void fp_exit(void);
int keymaster_init(void);
void keymaster_exit(void);

static const struct {
	const char *name;
	int (*init)(void);
	void (*exit)(void);
} x652_teei_parts[] = {
	{ "tee", tee_init, tee_exit },
	{ "soter", soter_driver_init, soter_driver_exit },
	{ "tz_driver", teei_client_init, teei_client_exit },
	{ "tz_vfs", vfs_init, vfs_exit },
	{ "teei_fp", fp_init, fp_exit },
	{ "ut_keymaster", keymaster_init, keymaster_exit },
};

static bool x652_teei_up[ARRAY_SIZE(x652_teei_parts)];

static int __init x652_teei_init(void)
{
	unsigned int i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(x652_teei_parts); i++) {
		ret = x652_teei_parts[i].init();
		pr_info("x652-teei: %s init %d\n", x652_teei_parts[i].name, ret);
		if (ret) {
			if (i == 0)
				return ret;
			continue;
		}
		x652_teei_up[i] = true;
	}
	return 0;
}

static void __exit x652_teei_exit(void)
{
	unsigned int i = ARRAY_SIZE(x652_teei_parts);

	while (i--)
		if (x652_teei_up[i])
			x652_teei_parts[i].exit();
}

module_init(x652_teei_init);
module_exit(x652_teei_exit);

MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("Microtrust (4.9 TEEI 280); X652 6.12 port");
MODULE_DESCRIPTION("X652 Microtrust TEEI 280 (Soter) driver, 4.9 port");
MODULE_IMPORT_NS(DMA_BUF);
