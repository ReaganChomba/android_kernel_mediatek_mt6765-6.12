// SPDX-License-Identifier: GPL-2.0
/*
 * X652 6.12 smoke-test /init. Not Android init and not deployable on its own.
 *
 * Loads the staged module closure in modules.load order, waits for deferred
 * probes, logs every result and the block devices to the kernel log, and then
 * restarts. The 6.12 kernel log is in the pstore console (0x47d1f000), which
 * the stock 4.9 kernel reads back as /sys/fs/pstore/console-ramoops-2.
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

#define SETTLE_SECONDS 20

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

static void load_modules(void)
{
	char list[8192], path[256];
	int fd = open("/lib/modules/modules.load", O_RDONLY | O_CLOEXEC);
	ssize_t len;
	char *name, *save = NULL;
	int loaded = 0, failed = 0;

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
		int mod;
		long ret;

		snprintf(path, sizeof(path), "/lib/modules/%s", name);
		mod = open(path, O_RDONLY | O_CLOEXEC);
		if (mod < 0) {
			say("open %s: %s\n", name, strerror(errno));
			failed++;
			continue;
		}
		ret = syscall(SYS_finit_module, mod, "", 0);
		close(mod);
		if (ret && errno != EEXIST) {
			say("load %s: %s\n", name, strerror(errno));
			failed++;
		} else {
			say("load %s: ok\n", name);
			loaded++;
		}
	}
	say("modules loaded %d, failed %d\n", loaded, failed);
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
	say("restarting into the stock boot partition\n");
	sync();
	reboot(RB_AUTOBOOT);
	for (;;)
		pause();
}
