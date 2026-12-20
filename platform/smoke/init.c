// SPDX-License-Identifier: GPL-2.0
/*
 * X652 6.12 smoke-test /init. Not Android init and not deployable on its own.
 *
 * Loads the staged module closure in modules.load order, the watchdog
 * driver first: LK leaves the RGU watchdog running (~32 s) and only mtk_wdt
 * keeps it fed. Logs every result, deferred probes and the block devices to
 * the kernel log (pstore console 0x47d1f000, read back by stock 4.9 as
 * console-ramoops-2).
 *
 * If /init.chain exists (a recovery init added to a local test ramdisk), it is
 * moved to /init and executed as PID 1. Otherwise the smoke init restarts.
 * It never writes to a block device.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#define SETTLE_SECONDS 8
#define CHAIN_INIT "/init.chain"

/* Loaded before everything else in modules.load. */
static const char *const first[] = { "mtk_wdt.ko" };

static int kmsg = -1;

__attribute__((format(printf, 1, 2)))
static void say(const char *fmt, ...)
{
	char line[512];
	int n = snprintf(line, sizeof(line), "<3>x652-smoke: ");
	va_list ap;

	va_start(ap, fmt);
	n += vsnprintf(line + n, sizeof(line) - n, fmt, ap);
	va_end(ap);
	if (n >= (int)sizeof(line))
		n = sizeof(line) - 1;
	if (kmsg >= 0)
		(void)!write(kmsg, line, n);
}

static void dump(const char *path)
{
	char buf[4096];
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t len;
	char *start, *end;

	if (fd < 0) {
		say("%s: %s\n", path, strerror(errno));
		return;
	}
	len = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (len <= 0) {
		say("%s: empty\n", path);
		return;
	}
	buf[len] = '\0';
	for (start = buf; *start; start = end + 1) {
		end = strchr(start, '\n');
		if (!end) {
			say("%s: %s\n", path, start);
			break;
		}
		*end = '\0';
		say("%s: %s\n", path, start);
	}
}

static int load_one(const char *name)
{
	char path[256];
	int mod;
	long ret;

	snprintf(path, sizeof(path), "/lib/modules/%s", name);
	mod = open(path, O_RDONLY | O_CLOEXEC);
	if (mod < 0) {
		say("open %s: %s\n", name, strerror(errno));
		return -1;
	}
	ret = syscall(SYS_finit_module, mod, "", 0);
	close(mod);
	if (ret && errno != EEXIST) {
		say("load %s: %s\n", name, strerror(errno));
		return -1;
	}
	say("load %s: ok\n", name);
	return 0;
}

static int is_first(const char *name)
{
	size_t i;

	for (i = 0; i < sizeof(first) / sizeof(first[0]); i++)
		if (!strcmp(name, first[i]))
			return 1;
	return 0;
}

static void load_modules(void)
{
	char list[8192];
	int fd = open("/lib/modules/modules.load", O_RDONLY | O_CLOEXEC);
	ssize_t len;
	char *name, *save = NULL;
	int loaded = 0, failed = 0;
	size_t i;

	for (i = 0; i < sizeof(first) / sizeof(first[0]); i++) {
		if (load_one(first[i]))
			failed++;
		else
			loaded++;
	}
	if (fd < 0) {
		say("modules.load: %s\n", strerror(errno));
		return;
	}
	len = read(fd, list, sizeof(list) - 1);
	close(fd);
	if (len <= 0)
		return;
	list[len] = '\0';
	for (name = strtok_r(list, "\n", &save); name; name = strtok_r(NULL, "\n", &save)) {
		if (is_first(name))
			continue;
		if (load_one(name))
			failed++;
		else
			loaded++;
	}
	say("modules loaded %d, failed %d\n", loaded, failed);
}

static void chain(void)
{
	char *const argv[] = { "/init", NULL };
	struct stat st;

	if (stat(CHAIN_INIT, &st) || !S_ISREG(st.st_mode))
		return;
	say("handing over to %s as /init\n", CHAIN_INIT);
	umount2("/sys/kernel/debug", MNT_DETACH);
	umount2("/sys", MNT_DETACH);
	umount2("/proc", MNT_DETACH);
	if (rename("/init", "/init.smoke") || rename(CHAIN_INIT, "/init")) {
		say("rename for chain failed: %s\n", strerror(errno));
		return;
	}
	close(kmsg);
	kmsg = -1;
	umount2("/dev", MNT_DETACH);
	execv("/init", argv);
	/* exec failed: /dev is gone, so this cannot be logged; fall back to restart. */
}

int main(void)
{
	mkdir("/dev", 0755);
	mkdir("/proc", 0555);
	mkdir("/sys", 0555);
	mount("tmpfs", "/dev", "tmpfs", MS_NOSUID, "mode=0755");
	mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
	mount("sysfs", "/sys", "sysfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
	mknod("/dev/kmsg", S_IFCHR | 0600, makedev(1, 11));
	kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);

	say("start\n");
	dump("/proc/cmdline");
	load_modules();
	say("waiting %d s for deferred probes\n", SETTLE_SECONDS);
	sleep(SETTLE_SECONDS);
	mount("debugfs", "/sys/kernel/debug", "debugfs", 0, NULL);
	dump("/sys/kernel/debug/devices_deferred");
	dump("/proc/partitions");
	dump("/proc/modules");
	chain();
	say("restarting\n");
	sync();
	reboot(RB_AUTOBOOT);
	for (;;)
		pause();
}
