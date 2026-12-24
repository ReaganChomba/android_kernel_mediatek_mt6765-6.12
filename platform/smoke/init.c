// SPDX-License-Identifier: GPL-2.0
/*
 * X652 6.12 smoke-test /init. Not Android init and not deployable on its own.
 *
 * Loads the staged module closure in modules.load order, the watchdog
 * driver first: LK leaves the RGU watchdog running, with about 5 s left when the
 * kernel starts (device run 9), and only mtk_wdt keeps it fed. Logs every
 * result, deferred probes and the block devices to the kernel log. Bulk data
 * goes in at debug level, so a console shows only the first errors and a short
 * repeating report: online CPUs, the busiest interrupts, temperatures, battery
 * voltage and an eMMC read check. The screen shows colour bars, and a finger
 * draws on the area below them. Key presses are logged.
 *
 * The kernel log is offered on a USB serial port. CPUs left offline by maxcpus=
 * are started once the clock driver is loaded: MT6765 needs its PLL and SCP
 * clock setup first, and on GKI that is a module.
 * This needs kvm-arm.mode=none: pKVM refuses CPUs that were not online when it
 * started (PSCI CPU_ON returns -2, device run 7).
 *
 * A local test ramdisk can add two things. With SHELL there is a root shell on
 * a second USB serial port, and the report runs up to SHELL_SECONDS (touch
 * /restart.now to end it). With CHAIN_INIT, that init becomes PID 1: at once,
 * or, with a shell, when /chain.now appears. Otherwise the phone restarts.
 *
 * It mounts no block device and never writes to one, and marks all of them
 * read-only, which also holds for the shell and the chained init.
 */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <linux/input.h>
#include <sys/mman.h>

#define SETTLE_SECONDS 8
#define CHAIN_INIT "/init.chain"
#define REPORT_SECONDS 300
#define REPORT_PERIOD 15
#define SHELL_SECONDS 14400	/* 4 h: long enough to charge to full in the test kernel */
#define SHELL "/sbin/sh"
#define CPUS_AT_SECONDS 20
#define MAX_IRQS 512
#define MAX_CPUS 8
#define GADGET "/sys/kernel/config/usb_gadget/x652"

/* Loaded before everything else in modules.load. */
static const char *const first[] = { "mtk_wdt.ko", "irq-mtk-sysirq.ko" };

static int kmsg = -1;

static void vlog(int level, const char *fmt, va_list ap)
{
	char line[512];
	int n = snprintf(line, sizeof(line), "<%d>x652-smoke: ", level);

	n += vsnprintf(line + n, sizeof(line) - n, fmt, ap);
	if (n >= (int)sizeof(line))
		n = sizeof(line) - 1;
	if (kmsg >= 0)
		(void)!write(kmsg, line, n);
}

/* Shown on a console. */
__attribute__((format(printf, 1, 2)))
static void say(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vlog(3, fmt, ap);
	va_end(ap);
}

/* Kept in the kernel log only. */
__attribute__((format(printf, 1, 2)))
static void note(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vlog(7, fmt, ap);
	va_end(ap);
}

static int put(const char *path, const char *value)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	ssize_t len = strlen(value), done;

	if (fd < 0)
		return -errno;
	done = write(fd, value, len);
	done = done == len ? 0 : done < 0 ? -errno : -EIO;
	close(fd);
	return done;
}

/* First line of a small file, without the newline; "" if unreadable. */
static const char *get(const char *path, char *buf, size_t size)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t len = fd < 0 ? -1 : read(fd, buf, size - 1);

	if (fd >= 0)
		close(fd);
	buf[len > 0 ? len : 0] = '\0';
	buf[strcspn(buf, "\n")] = '\0';
	return buf;
}

/* Whole file, to EOF, into the kernel log. filter: only lines containing it. */
static void dump(const char *path, const char *filter)
{
	FILE *f = fopen(path, "re");
	char *line = NULL;
	size_t size = 0;
	int lines = 0;

	if (!f) {
		say("%s: %s\n", path, strerror(errno));
		return;
	}
	while (getline(&line, &size, f) > 0) {
		line[strcspn(line, "\n")] = '\0';
		if (!filter || strstr(line, filter)) {
			note("%s: %s\n", path, line);
			lines++;
		}
	}
	if (!lines)
		note("%s: empty\n", path);
	free(line);
	fclose(f);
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
	note("load %s: ok\n", name);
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

static pid_t children[6];

/* End the helpers and free the USB controller for the next init. */
static void release(void)
{
	size_t i;

	for (i = 0; i < sizeof(children) / sizeof(children[0]); i++)
		if (children[i] > 0)
			kill(-children[i], SIGKILL);
	put(GADGET "/UDC", "\n");
	sleep(1);
}

static void chain(void)
{
	char *const argv[] = { "/init", NULL };
	struct stat st;

	if (stat(CHAIN_INIT, &st) || !S_ISREG(st.st_mode))
		return;
	say("handing over to %s as /init\n", CHAIN_INIT);
	release();
	umount2("/sys/kernel/config", MNT_DETACH);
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

struct irqs {
	int n;
	struct {
		char name[72];
		unsigned long cpu0, total;
	} line[MAX_IRQS];
};

static void read_irqs(struct irqs *s)
{
	FILE *f = fopen("/proc/interrupts", "re");
	char *line = NULL;
	size_t size = 0;
	int cpus = 0;

	s->n = 0;
	if (!f)
		return;
	if (getline(&line, &size, f) > 0) {
		char *p = line;

		while ((p = strstr(p, "CPU"))) {
			cpus++;
			p += 3;
		}
	}
	while (s->n < MAX_IRQS && getline(&line, &size, f) > 0) {
		char *p = strchr(line, ':'), *id = line, *end;
		size_t used;
		int i;

		if (!p)
			continue;
		*p++ = '\0';
		while (*id == ' ')
			id++;
		s->line[s->n].cpu0 = s->line[s->n].total = 0;
		for (i = 0; i < cpus; i++) {
			unsigned long v = strtoul(p, &end, 10);

			if (end == p)
				break;
			if (!i)
				s->line[s->n].cpu0 = v;
			s->line[s->n].total += v;
			p = end;
		}
		used = snprintf(s->line[s->n].name, sizeof(s->line[0].name), "%s", id);
		for (; *p && *p != '\n' && used < sizeof(s->line[0].name) - 1; p++) {
			if (isspace((unsigned char)*p) && (isspace((unsigned char)p[1]) || !p[1] || p[1] == '\n'))
				continue;
			s->line[s->n].name[used++] = isspace((unsigned char)*p) ? ' ' : *p;
		}
		s->line[s->n].name[used < sizeof(s->line[0].name) ? used : sizeof(s->line[0].name) - 1] = '\0';
		s->n++;
	}
	free(line);
	fclose(f);
}

/* The busiest interrupts over one second. A storm shows here by name. */
static void report_irqs(int top)
{
	static struct irqs a, b;
	unsigned long d0[MAX_IRQS], d[MAX_IRQS];
	int i, j, k;

	read_irqs(&a);
	sleep(1);
	read_irqs(&b);
	for (i = 0; i < b.n; i++) {
		d0[i] = b.line[i].cpu0;
		d[i] = b.line[i].total;
		for (j = 0; j < a.n; j++)
			if (!strcmp(a.line[j].name, b.line[i].name)) {
				d0[i] -= a.line[j].cpu0;
				d[i] -= a.line[j].total;
				break;
			}
	}
	for (k = 0; k < top; k++) {
		int best = -1;

		for (i = 0; i < b.n; i++)
			if (d[i] && (best < 0 || d[i] > d[best]))
				best = i;
		if (best < 0)
			break;
		say("  irq/s %7lu cpu0 %7lu  %s\n", d[best], d0[best], b.line[best].name);
		d[best] = 0;
	}
}

static int block_node(const char *name, char *path, size_t size)
{
	char sys[128], dev[32];
	unsigned int major, minor;

	snprintf(sys, sizeof(sys), "/sys/class/block/%s/dev", name);
	if (sscanf(get(sys, dev, sizeof(dev)), "%u:%u", &major, &minor) != 2)
		return -1;
	snprintf(path, size, "/dev/smoke-%.200s", name);
	if (mknod(path, S_IFBLK | 0400, makedev(major, minor)) && errno != EEXIST)
		return -1;
	return 0;
}

/* Refuse writes to every eMMC block device, whoever opens it. */
static void set_read_only(void)
{
	struct dirent *e;
	DIR *dir = opendir("/sys/class/block");
	int done = 0, failed = 0;

	while (dir && (e = readdir(dir))) {
		char path[300];
		int fd, on = 1;

		if (strncmp(e->d_name, "mmcblk", 6))
			continue;
		fd = block_node(e->d_name, path, sizeof(path)) ? -1 : open(path, O_RDONLY | O_CLOEXEC);
		if (fd < 0 || ioctl(fd, BLKROSET, &on))
			failed++;
		else
			done++;
		if (fd >= 0)
			close(fd);
	}
	if (dir)
		closedir(dir);
	say("block devices read-only %d, failed %d\n", done, failed);
	if (failed)
		unlink(CHAIN_INIT);	/* no other init on writable storage */
}

/* Read the start of "boot": a correct magic proves real data, not only commands. */
static void check_emmc(void)
{
	static char buf[1 << 20];
	struct timespec t0, t1;
	char sys[300], value[64], path[64], part[32] = "";
	struct dirent *e;
	DIR *dir = opendir("/sys/class/block");
	int parts = 0, fd, i;
	long ms;

	while (dir && (e = readdir(dir))) {
		FILE *f;

		if (strncmp(e->d_name, "mmcblk0p", 8))
			continue;
		parts++;
		snprintf(sys, sizeof(sys), "/sys/class/block/%s/uevent", e->d_name);
		f = fopen(sys, "re");
		while (f && fgets(value, sizeof(value), f))
			if (!strcmp(value, "PARTNAME=boot\n"))
				snprintf(part, sizeof(part), "%.31s", e->d_name);
		if (f)
			fclose(f);
	}
	if (dir)
		closedir(dir);
	say("  eMMC: %s sectors, %d partitions, boot=%s\n",
	    get("/sys/class/block/mmcblk0/size", value, sizeof(value)), parts, part);
	if (!part[0] || block_node(part, path, sizeof(path)))
		return;
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		say("  eMMC: open boot: %s\n", strerror(errno));
		return;
	}
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (i = 0; i < 16; i++) {
		ssize_t len = read(fd, buf, sizeof(buf));

		if (len != (ssize_t)sizeof(buf)) {
			say("  eMMC: read failed at %d MiB: %s\n", i, len < 0 ? strerror(errno) : "short");
			close(fd);
			return;
		}
		if (!i)
			say("  eMMC: boot magic %s\n", memcmp(buf, "ANDROID!", 8) ? "WRONG" : "ok");
	}
	clock_gettime(CLOCK_MONOTONIC, &t1);
	close(fd);
	ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
	say("  eMMC: read 16 MiB ok in %ld ms\n", ms);
}

/* Run fn in a child, so that a blocked device cannot stop the report. */
static pid_t start(void (*fn)(void))
{
	pid_t pid = fork();

	if (!pid) {
		setsid();	/* own group, so that release() also ends its children */
		fn();
		_exit(0);
	}
	return pid;
}

/* Start the CPUs that maxcpus= left offline, one at a time. */
static void start_cpus(void)
{
	char path[64], value[16];
	int cpu, err;

	for (cpu = 1; cpu < MAX_CPUS; cpu++) {
		snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/online", cpu);
		if (strcmp(get(path, value, sizeof(value)), "0"))
			continue;
		say("  cpu%d: starting\n", cpu);
		sleep(1);	/* let the log leave the phone first */
		err = put(path, "1");
		say("  cpu%d: %s\n", cpu, err ? strerror(-err) : "online");
	}
}

/* A root shell on the second USB serial port, restarted when it exits. */
static void usb_shell(void)
{
	char value[64];
	unsigned int major, minor;
	int fd, tries;

	for (tries = 0; tries < 30; tries++, sleep(1))
		if (sscanf(get("/sys/class/tty/ttyGS1/dev", value, sizeof(value)), "%u:%u", &major, &minor) == 2)
			break;
	if (tries == 30)
		return;
	mknod("/dev/ttyGS1", S_IFCHR | 0600, makedev(major, minor));
	setenv("PATH", "/sbin:/system/bin", 1);
	setenv("LD_LIBRARY_PATH", "/sbin", 1);
	setenv("HOME", "/", 1);
	setenv("TERM", "dumb", 1);
	for (;;) {
		pid_t pid = fork();

		if (!pid) {
			setsid();
			fd = open("/dev/ttyGS1", O_RDWR);
			if (fd < 0)
				_exit(1);
			ioctl(fd, TIOCSCTTY, 0);
			dup2(fd, 0);
			dup2(fd, 1);
			dup2(fd, 2);
			execl(SHELL, "sh", "-i", (char *)NULL);
			say("  shell: %s\n", strerror(errno));
			_exit(1);
		}
		waitpid(pid, NULL, 0);
		sleep(2);
	}
}

/* Copy the kernel log, from its start, to the USB serial port. */
static void usb_log(void)
{
	char value[64], udc[64] = "", path[256], rec[8192];
	unsigned int major, minor;
	struct termios tio;
	struct dirent *e;
	DIR *dir;
	int err = 0, tty, log;

	mount("configfs", "/sys/kernel/config", "configfs", 0, NULL);
	mkdir("/sys/kernel/config/usb_gadget", 0755);
	if (mkdir(GADGET, 0755) && errno != EEXIST) {
		say("  usb: gadget: %s\n", strerror(errno));
		return;
	}
	err |= put(GADGET "/idVendor", "0x1d6b");
	err |= put(GADGET "/idProduct", "0x0104");
	err |= put(GADGET "/bDeviceClass", "0xef");
	err |= put(GADGET "/bDeviceSubClass", "0x02");
	err |= put(GADGET "/bDeviceProtocol", "0x01");
	mkdir(GADGET "/strings/0x409", 0755);
	err |= put(GADGET "/strings/0x409/product", "X652 6.12 smoke log");
	err |= put(GADGET "/strings/0x409/manufacturer", "x652");
	mkdir(GADGET "/configs/c.1", 0755);
	mkdir(GADGET "/functions/acm.usb0", 0755);
	if (symlink(GADGET "/functions/acm.usb0", GADGET "/configs/c.1/acm.usb0") && errno != EEXIST)
		err = -errno;
	if (!access(SHELL, X_OK)) {
		mkdir(GADGET "/functions/acm.usb1", 0755);
		if (symlink(GADGET "/functions/acm.usb1", GADGET "/configs/c.1/acm.usb1") && errno != EEXIST)
			err = -errno;
	}
	dir = opendir("/sys/class/udc");
	while (dir && (e = readdir(dir)))
		if (e->d_name[0] != '.')
			snprintf(udc, sizeof(udc), "%.63s", e->d_name);
	if (dir)
		closedir(dir);
	if (err || !udc[0]) {
		say("  usb: setup error %d, udc \"%s\"\n", err, udc);
		return;
	}
	err = put(GADGET "/UDC", udc);
	/* Device role: the 6.12 musb starts with no role. 3 = device, never host. */
	snprintf(path, sizeof(path), "/sys/class/udc/%s/device/cmode", udc);
	say("  usb: bind %s %d, device role %d\n", udc, err, put(path, "3"));
	if (sscanf(get("/sys/class/tty/ttyGS0/dev", value, sizeof(value)), "%u:%u", &major, &minor) != 2)
		return;
	mknod("/dev/ttyGS0", S_IFCHR | 0600, makedev(major, minor));
	mknod("/dev/kmsg.r", S_IFCHR | 0400, makedev(1, 11));
	tty = open("/dev/ttyGS0", O_RDWR | O_NOCTTY | O_CLOEXEC);
	log = open("/dev/kmsg.r", O_RDONLY | O_CLOEXEC);
	if (tty < 0 || log < 0 || tcgetattr(tty, &tio)) {
		say("  usb: serial: %s\n", strerror(errno));
		return;
	}
	cfmakeraw(&tio);
	tcsetattr(tty, TCSANOW, &tio);
	/* The host sends one byte when it is ready, so that nothing is lost. */
	while (read(tty, value, 1) != 1)
		sleep(1);
	for (;;) {
		ssize_t len = read(log, rec, sizeof(rec)), at = 0;

		if (len < 0 && (errno == EPIPE || errno == EINTR))
			continue;	/* overwritten records: go on with the next one */
		if (len <= 0)
			return;
		while (at < len) {
			ssize_t done = write(tty, rec + at, len - at);

			if (done <= 0)
				sleep(1);
			else
				at += done;
		}
	}
}

/*
 * A local test image may put registers it read before the kernel started into
 * the version banner, after " x652 ". Repeat them where a photo can catch them.
 */
static void report_handoff(void)
{
	int fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC), i;
	char rec[2048], *p, *end;
	ssize_t len;

	for (i = 0; fd >= 0 && i < 64; i++) {
		len = read(fd, rec, sizeof(rec) - 1);
		if (len < 0 && errno == EPIPE)
			continue;
		if (len <= 0)
			break;
		rec[len] = '\0';
		p = strstr(rec, "Linux version ");
		if (!p)
			continue;
		p = strstr(p, " x652 ");
		end = p ? strstr(p, " #1 ") : NULL;
		if (end) {
			while (end > p && end[-1] == ' ')
				end--;
			say("  handoff:%.*s\n", (int)(end - p - 5), p + 5);
		}
		break;
	}
	if (fd >= 0)
		close(fd);
}

/* Temperatures by zone, then the PMIC's battery and supply inputs in mV. */
static void report_power(void)
{
	char path[600], type[32], value[32], line[400] = "";
	struct dirent *e, *f;
	size_t used = 0;
	DIR *dir, *iio;
	int i;

	for (i = 0; i < 32; i++) {
		snprintf(path, sizeof(path), "/sys/class/thermal/thermal_zone%d/type", i);
		if (!*get(path, type, sizeof(type)))
			break;
		type[strcspn(type, "-")] = '\0';
		snprintf(path, sizeof(path), "/sys/class/thermal/thermal_zone%d/temp", i);
		get(path, value, sizeof(value));
		if (*value)
			used += snprintf(line + used, sizeof(line) - used, " %s %.1f", type, atoi(value) / 1000.0);
		else
			used += snprintf(line + used, sizeof(line) - used, " %s ?", type);
		if (used >= sizeof(line))
			break;
	}
	say("  temp C:%s\n", i ? line : " no zones");

	used = 0;
	line[0] = '\0';
	dir = opendir("/sys/bus/iio/devices");
	while (dir && (e = readdir(dir))) {
		snprintf(path, sizeof(path), "/sys/bus/iio/devices/%.200s/name", e->d_name);
		if (!strstr(get(path, type, sizeof(type)), "mt635x-auxadc"))
			continue;
		snprintf(path, sizeof(path), "/sys/bus/iio/devices/%.200s", e->d_name);
		iio = opendir(path);
		while (iio && (f = readdir(iio)) && used < sizeof(line)) {
			/* in_voltage<n>_<NAME>_input */
			if (!strstr(f->d_name, "_BATADC_input") && !strstr(f->d_name, "_VCDT_input") &&
			    !strstr(f->d_name, "_BAT_TEMP_input") && !strstr(f->d_name, "_ISENSE_input"))
				continue;
			snprintf(path, sizeof(path), "/sys/bus/iio/devices/%.200s/%.200s", e->d_name, f->d_name);
			used += snprintf(line + used, sizeof(line) - used, " %.40s=%s", f->d_name,
					 get(path, value, sizeof(value)));
		}
		if (iio)
			closedir(iio);
	}
	if (dir)
		closedir(dir);
	say("  battery mV:%s\n", *line ? line : " no PMIC ADC");
	say("  charging: %s, health %s, current %s uA\n",
	    get("/sys/class/power_supply/battery/status", type, sizeof(type)),
	    get("/sys/class/power_supply/battery/health", value, sizeof(value)),
	    get("/sys/class/power_supply/battery/current_now", line, sizeof(line)));
}

/* Character device node for a sysfs "dev" file; -1 if the device is absent. */
static int open_class(const char *sys, const char *path, int flags)
{
	unsigned int major, minor;
	char value[32];

	if (sscanf(get(sys, value, sizeof(value)), "%u:%u", &major, &minor) != 2)
		return -1;
	if (mknod(path, S_IFCHR | 0600, makedev(major, minor)) && errno != EEXIST)
		return -1;
	return open(path, flags | O_CLOEXEC);
}

struct screen {
	int fd;
	unsigned int width, height, pitch, fb, crtc, connector;
	struct drm_mode_modeinfo mode;
	unsigned char *map;
};

static void fill(struct screen *s, int x0, int y0, int x1, int y1, unsigned int colour)
{
	struct drm_clip_rect clip;
	struct drm_mode_fb_dirty_cmd dirty = { .fb_id = s->fb, .num_clips = 1 };
	int x, y;

	x0 = x0 < 0 ? 0 : x0;
	y0 = y0 < 0 ? 0 : y0;
	x1 = x1 > (int)s->width ? (int)s->width : x1;
	y1 = y1 > (int)s->height ? (int)s->height : y1;
	if (x0 >= x1 || y0 >= y1)
		return;
	for (y = y0; y < y1; y++)
		for (x = x0; x < x1; x++)
			((unsigned int *)(void *)(s->map + (size_t)y * s->pitch))[x] = colour;
	clip.x1 = x0;
	clip.y1 = y0;
	clip.x2 = x1;
	clip.y2 = y1;
	dirty.clips_ptr = (unsigned long)&clip;
	ioctl(s->fd, DRM_IOCTL_MODE_DIRTYFB, &dirty);
}

/* First connected output, its first mode, one buffer. */
static const char *open_screen(struct screen *s)
{
	unsigned int crtcs[4], connectors[4];
	struct drm_mode_modeinfo modes[4];
	struct drm_mode_card_res res = { };
	struct drm_mode_get_connector conn = { };
	struct drm_mode_create_dumb dumb = { };
	struct drm_mode_fb_cmd2 fb = { };
	struct drm_mode_map_dumb map = { };
	struct drm_mode_crtc crtc = { };
	unsigned int n;

	/* The X652 driver's card is not card0 when it replaces simpledrm. */
	for (n = 0, s->fd = -1; s->fd < 0 && n < 8; n++) {
		char sys[64], node[32];

		snprintf(sys, sizeof(sys), "/sys/class/drm/card%u/dev", n);
		snprintf(node, sizeof(node), "/dev/smoke-card%u", n);
		s->fd = open_class(sys, node, O_RDWR);
	}
	if (s->fd < 0)
		return "no DRM device";
	say("  screen: card%u\n", n - 1);
	errno = 0;	/* a check below can fail without an error code */
	res.crtc_id_ptr = (unsigned long)crtcs;
	res.connector_id_ptr = (unsigned long)connectors;
	res.count_crtcs = res.count_connectors = 4;
	if (ioctl(s->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) || !res.count_crtcs || !res.count_connectors)
		return "resources";
	/* The kernel only looks for modes when asked with a count of 0 (device run 10). */
	conn.connector_id = connectors[0];
	if (ioctl(s->fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn))
		return "connector";
	n = conn.count_modes;
	if (!n || n > 4)
		return "no usable mode list";
	conn = (struct drm_mode_get_connector){ .connector_id = connectors[0], .count_modes = n,
						.modes_ptr = (unsigned long)modes };
	if (ioctl(s->fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn))
		return "modes";
	dumb.width = s->width = modes[0].hdisplay;
	dumb.height = s->height = modes[0].vdisplay;
	dumb.bpp = 32;
	if (ioctl(s->fd, DRM_IOCTL_MODE_CREATE_DUMB, &dumb))
		return "buffer";
	s->pitch = dumb.pitch;
	fb.width = s->width;
	fb.height = s->height;
	fb.pixel_format = 'X' | 'R' << 8 | '2' << 16 | '4' << 24;	/* XRGB8888 */
	fb.handles[0] = map.handle = dumb.handle;
	fb.pitches[0] = dumb.pitch;
	if (ioctl(s->fd, DRM_IOCTL_MODE_ADDFB2, &fb) || ioctl(s->fd, DRM_IOCTL_MODE_MAP_DUMB, &map))
		return "framebuffer";
	s->fb = fb.fb_id;
	s->map = mmap(NULL, dumb.size, PROT_READ | PROT_WRITE, MAP_SHARED, s->fd, map.offset);
	if (s->map == MAP_FAILED)
		return "map";
	s->crtc = crtc.crtc_id = crtcs[0];
	s->connector = connectors[0];
	s->mode = modes[0];
	crtc.fb_id = s->fb;
	crtc.set_connectors_ptr = (unsigned long)connectors;
	crtc.count_connectors = 1;
	crtc.mode_valid = 1;
	crtc.mode = modes[0];
	if (ioctl(s->fd, DRM_IOCTL_MODE_SETCRTC, &crtc))
		return "mode";
	return NULL;
}

static int open_input(const char *name, const char *node, int flags)
{
	char path[300], value[32];
	struct dirent *e;
	DIR *dir = opendir("/sys/class/input");
	int fd = -1;

	while (dir && fd < 0 && (e = readdir(dir))) {
		if (strncmp(e->d_name, "event", 5))
			continue;
		snprintf(path, sizeof(path), "/sys/class/input/%.200s/device/name", e->d_name);
		if (strcmp(get(path, value, sizeof(value)), name))
			continue;
		snprintf(path, sizeof(path), "/sys/class/input/%.200s/dev", e->d_name);
		fd = open_class(path, node, flags);
	}
	if (dir)
		closedir(dir);
	return fd;
}

static int show(struct screen *s, unsigned int fb)
{
	struct drm_mode_crtc crtc = { .crtc_id = s->crtc, .fb_id = fb, .count_connectors = 1,
				      .set_connectors_ptr = (unsigned long)&s->connector, .mode_valid = 1,
				      .mode = s->mode };

	return ioctl(s->fd, DRM_IOCTL_MODE_SETCRTC, &crtc);
}

static void set_backlight(const char *dir, int level)
{
	char path[300], value[16];

	snprintf(path, sizeof(path), "%s/brightness", dir);
	snprintf(value, sizeof(value), "%d", level);
	put(path, value);
	snprintf(path, sizeof(path), "%s/actual_brightness", dir);
	say("  backlight: set %d, reads %s\n", level, get(path, value, sizeof(value)));
}

/*
 * With the X652 display driver: an RGB565 frame (the colour bars in reverse order) for
 * six seconds, then an XBGR8888 frame (the bars in normal order, bytes R,G,B: what TWRP
 * draws with TARGET_RECOVERY_PIXEL_FORMAT RGBX_8888) for four seconds, then back; the backlight dimmed for three seconds, then back.
 */
#define BACKLIGHT "/sys/class/backlight/x652-backlight"
static void xbgr_check(struct screen *s, const unsigned int *bars)
{
	struct drm_mode_create_dumb dumb = { .width = s->width, .height = s->height, .bpp = 32 };
	struct drm_mode_fb_cmd2 fb = { .width = s->width, .height = s->height,
				       .pixel_format = 'X' | 'B' << 8 | '2' << 16 | '4' << 24 };
	struct drm_mode_map_dumb map = { };
	unsigned int *p;
	int x, y;

	if (ioctl(s->fd, DRM_IOCTL_MODE_CREATE_DUMB, &dumb)) {
		say("  screen: XBGR8888 buffer: %s\n", strerror(errno));
		return;
	}
	fb.handles[0] = map.handle = dumb.handle;
	fb.pitches[0] = dumb.pitch;
	if (ioctl(s->fd, DRM_IOCTL_MODE_ADDFB2, &fb) || ioctl(s->fd, DRM_IOCTL_MODE_MAP_DUMB, &map)) {
		say("  screen: XBGR8888 framebuffer: %s\n", strerror(errno));
		return;
	}
	p = mmap(NULL, dumb.size, PROT_READ | PROT_WRITE, MAP_SHARED, s->fd, map.offset);
	if (p == MAP_FAILED) {
		say("  screen: XBGR8888 map: %s\n", strerror(errno));
		return;
	}
	for (y = 0; y < (int)s->height; y++)
		for (x = 0; x < (int)s->width; x++) {
			unsigned int c = y < (int)s->height / 5 ? bars[x * 8 / s->width] : 0x404040;

			p[(size_t)y * dumb.pitch / 4 + x] = (c & 0xff) << 16 | (c & 0xff00) | (c >> 16 & 0xff);
		}
	if (show(s, fb.fb_id)) {
		say("  screen: XBGR8888 not accepted: %s\n", strerror(errno));
		return;
	}
	say("  screen: XBGR8888 shown, colour bars in normal order (should match the first frame)\n");
	sleep(4);
}

static void display_checks(struct screen *s, const unsigned int *bars)
{
	struct drm_mode_create_dumb dumb = { .width = s->width, .height = s->height, .bpp = 16 };
	struct drm_mode_fb_cmd2 fb = { .width = s->width, .height = s->height,
				       .pixel_format = 'R' | 'G' << 8 | '1' << 16 | '6' << 24 };
	struct drm_mode_map_dumb map = { };
	char name[32] = "", value[16], max[16];
	struct drm_version version = { .name = name, .name_len = sizeof(name) - 1 };
	unsigned short *p;
	int x, y, level;

	if (ioctl(s->fd, DRM_IOCTL_VERSION, &version) || strcmp(name, "x652-display")) {
		say("  screen: driver %s\n", name);
		return;
	}
	if (ioctl(s->fd, DRM_IOCTL_MODE_CREATE_DUMB, &dumb)) {
		say("  screen: RGB565 buffer: %s\n", strerror(errno));
		return;
	}
	fb.handles[0] = map.handle = dumb.handle;
	fb.pitches[0] = dumb.pitch;
	if (ioctl(s->fd, DRM_IOCTL_MODE_ADDFB2, &fb) || ioctl(s->fd, DRM_IOCTL_MODE_MAP_DUMB, &map)) {
		say("  screen: RGB565 framebuffer: %s\n", strerror(errno));
		return;
	}
	p = mmap(NULL, dumb.size, PROT_READ | PROT_WRITE, MAP_SHARED, s->fd, map.offset);
	if (p == MAP_FAILED) {
		say("  screen: RGB565 map: %s\n", strerror(errno));
		return;
	}
	for (y = 0; y < (int)s->height; y++)
		for (x = 0; x < (int)s->width; x++) {
			unsigned int c = y < (int)s->height / 5 ? bars[7 - x * 8 / s->width] : 0x404040;

			p[(size_t)y * dumb.pitch / 2 + x] = (c >> 8 & 0xf800) | (c >> 5 & 0x07e0) | (c >> 3 & 0x1f);
		}
	if (show(s, fb.fb_id)) {
		say("  screen: RGB565 not accepted: %s\n", strerror(errno));
		return;
	}
	say("  screen: RGB565 shown, colour bars in reverse order\n");
	sleep(6);
	xbgr_check(s, bars);
	say(show(s, s->fb) ? "  screen: XRGB8888 back failed\n" : "  screen: XRGB8888 back\n");

	level = atoi(get(BACKLIGHT "/brightness", value, sizeof(value)));
	say("  backlight: %d of %s\n", level, get(BACKLIGHT "/max_brightness", max, sizeof(max)));
	set_backlight(BACKLIGHT, 80);
	sleep(3);
	set_backlight(BACKLIGHT, level > 0 ? level : 600);
}

static long ms_since(const struct timespec *t0)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (now.tv_sec - t0->tv_sec) * 1000 + (now.tv_nsec - t0->tv_nsec) / 1000000;
}

/* Vsync: 120 vblank waits (2 s at 60 Hz), then 60 page flips, each waiting for its event. */
static void vsync_checks(struct screen *s)
{
	struct drm_mode_crtc_page_flip flip = { .crtc_id = s->crtc, .fb_id = s->fb,
						.flags = DRM_MODE_PAGE_FLIP_EVENT };
	struct pollfd pfd = { .fd = s->fd, .events = POLLIN };
	union drm_wait_vblank vbl;
	struct timespec t0;
	char event[256];
	int i, flips = 0;

	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (i = 0; i < 120; i++) {
		memset(&vbl, 0, sizeof(vbl));
		vbl.request.type = _DRM_VBLANK_RELATIVE;
		vbl.request.sequence = 1;
		if (ioctl(s->fd, DRM_IOCTL_WAIT_VBLANK, &vbl)) {
			say("  vsync: wait %d: %s\n", i, strerror(errno));
			break;
		}
	}
	say("  vsync: %d vblanks in %ld ms, counter %u\n", i, ms_since(&t0), vbl.reply.sequence);

	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (i = 0; i < 60; i++) {
		if (ioctl(s->fd, DRM_IOCTL_MODE_PAGE_FLIP, &flip)) {
			say("  vsync: flip %d: %s\n", i, strerror(errno));
			break;
		}
		if (poll(&pfd, 1, 200) != 1 || read(s->fd, event, sizeof(event)) <= 0) {
			say("  vsync: no event for flip %d\n", i);
			break;
		}
		flips++;
	}
	say("  vsync: %d page flips with events in %ld ms\n", flips, ms_since(&t0));

	/* As TWRP 3.7 does: flips without an event, back to back (-EBUSY in device run 16). */
	flip.flags = 0;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (flips = 0; flips < 30; flips++)
		if (ioctl(s->fd, DRM_IOCTL_MODE_PAGE_FLIP, &flip)) {
			say("  vsync: flip without event %d: %s\n", flips, strerror(errno));
			break;
		}
	say("  vsync: %d page flips without events in %ld ms\n", flips, ms_since(&t0));
}

/* Output off for 3 s (backlight off, panel asleep with the X652 driver), then on again. */
static void sleep_check(struct screen *s)
{
	struct drm_mode_crtc off = { .crtc_id = s->crtc };
	struct timespec t0;

	clock_gettime(CLOCK_MONOTONIC, &t0);
	if (ioctl(s->fd, DRM_IOCTL_MODE_SETCRTC, &off)) {
		say("  panel: off failed: %s\n", strerror(errno));
		return;
	}
	say("  panel: off in %ld ms, on again in 3 s\n", ms_since(&t0));
	sleep(3);
	clock_gettime(CLOCK_MONOTONIC, &t0);
	if (show(s, s->fb))
		say("  panel: on failed: %s\n", strerror(errno));
	else
		say("  panel: on in %ld ms\n", ms_since(&t0));
}

/* White edge, eight colour bars, a grey ramp; then every touch leaves a square. */
static void panel(void)
{
	static const unsigned int bars[] = {
		0xffffff, 0xffff00, 0x00ffff, 0x00ff00, 0xff00ff, 0xff0000, 0x0000ff, 0x000000,
	};
	static const unsigned int colours[] = { 0x00ff00, 0xff4040, 0x40a0ff, 0xffff00, 0xff40ff };
	struct { int x, y, down; } slot[5] = { };
	struct screen s = { .fd = -1 };
	const char *error = open_screen(&s);
	int fd, i, now = 0, touches = 0;
	struct input_event ev;

	if (error) {
		say("  screen: %s: %s\n", error, strerror(errno));
	} else {
		int w = s.width, h = s.height;

		fill(&s, 0, 0, w, h, 0xffffff);
		fill(&s, 4, 4, w - 4, h - 4, 0x202020);
		for (i = 0; i < 8; i++)
			fill(&s, 4 + (w - 8) * i / 8, 4, 4 + (w - 8) * (i + 1) / 8, h / 5, bars[i]);
		for (i = 0; i < 16; i++)
			fill(&s, 4 + (w - 8) * i / 16, h / 5, 4 + (w - 8) * (i + 1) / 16, h / 5 + 80, i * 0x111111);
		say("  screen: %dx%d drawn\n", w, h);
		display_checks(&s, bars);
		vsync_checks(&s);
		sleep_check(&s);
	}
	for (i = 0; (fd = open_input("mtk-tpd", "/dev/smoke-touch", O_RDONLY)) < 0 && i < 30; i++)
		sleep(1);
	if (fd < 0)
		say("  touch: no device\n");
	else
		say("  touch: ready\n");
	while (fd >= 0 && read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
		if (ev.type == EV_ABS && ev.code == ABS_MT_SLOT) {
			now = ev.value;
		} else if (now < 0 || now >= 5) {
			continue;
		} else if (ev.type == EV_ABS && ev.code == ABS_MT_POSITION_X) {
			slot[now].x = ev.value;
		} else if (ev.type == EV_ABS && ev.code == ABS_MT_POSITION_Y) {
			slot[now].y = ev.value;
		} else if (ev.type == EV_ABS && ev.code == ABS_MT_TRACKING_ID) {
			slot[now].down = ev.value < 0 ? 0 : 1;	/* 1: new, not logged yet */
		} else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
			for (i = 0; i < 5; i++) {
				if (!slot[i].down)
					continue;
				if (slot[i].down == 1 && ++touches <= 100)
					say("  touch %d: finger %d at %d,%d\n", touches, i, slot[i].x, slot[i].y);
				slot[i].down = 2;
				if (!error)
					fill(&s, slot[i].x - 12, slot[i].y - 12, slot[i].x + 12, slot[i].y + 12, colours[i]);
			}
		}
	}
	for (;;)
		pause();	/* closing the DRM device would blank the screen */
}

/* The volume keys are on the SoC keypad, the power key on the PMIC. */
static void keys(void)
{
	static const char *const names[] = { "mtk-kpd", "mtk-pmic-keys" };
	static const char *const nodes[] = { "/dev/smoke-kpd", "/dev/smoke-pwr" };
	struct pollfd fds[2] = { { .fd = -1, .events = POLLIN }, { .fd = -1, .events = POLLIN } };
	struct input_event ev;
	int i, wait, seen = 0;

	for (wait = 0; wait < 30 && (fds[0].fd < 0 || fds[1].fd < 0); wait++) {
		for (i = 0; i < 2; i++)
			if (fds[i].fd < 0)
				fds[i].fd = open_input(names[i], nodes[i], O_RDONLY | O_NONBLOCK);
		if (fds[0].fd < 0 || fds[1].fd < 0)
			sleep(1);
	}
	for (i = 0; i < 2; i++)
		say("  keys: %s %s\n", names[i], fds[i].fd < 0 ? "missing" : "ready");
	while (seen < 200 && poll(fds, 2, -1) > 0)
		for (i = 0; i < 2; i++) {
			if (fds[i].revents & ~POLLIN)
				return;
			while (fds[i].revents && read(fds[i].fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
				if (ev.type != EV_KEY)
					continue;
				seen++;
				say("  key: %s %s\n", ev.code == KEY_VOLUMEUP ? "volume up" :
				    ev.code == KEY_VOLUMEDOWN ? "volume down" :
				    ev.code == KEY_POWER ? "power" : "unknown", ev.value ? "pressed" : "released");
			}
		}
}

static void report(void)
{
	char online[32], udc[32] = "", path[96];
	struct timespec t0, now;
	int wait, n = 0, shell = !access(SHELL, X_OK), limit = shell ? SHELL_SECONDS : REPORT_SECONDS;
	pid_t *const emmc = &children[0], *const usb = &children[1], *const cpus = &children[2], *const sh = &children[3];

	clock_gettime(CLOCK_MONOTONIC, &t0);
	*usb = start(usb_log);
	children[4] = start(panel);
	children[5] = start(keys);
	if (shell)
		*sh = start(usb_shell);
	do {
		say("=== report %d: cpus online %s ===\n", ++n,
		    get("/sys/devices/system/cpu/online", online, sizeof(online)));
		report_handoff();
		report_irqs(6);
		report_power();
		if (*emmc > 0 && !waitpid(*emmc, NULL, WNOHANG))
			say("  eMMC: check still blocked\n");
		else
			*emmc = start(check_emmc);
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (!*cpus && now.tv_sec - t0.tv_sec >= CPUS_AT_SECONDS)
			*cpus = start(start_cpus);
		snprintf(path, sizeof(path), "/sys/class/udc/musb-hdrc/state");
		say("  usb: state %s\n", get(path, udc, sizeof(udc)));
		for (wait = now.tv_sec - t0.tv_sec < REPORT_SECONDS ? REPORT_PERIOD : 60; wait > 0; wait--) {
			if (!access("/chain.now", F_OK) || !access("/restart.now", F_OK))
				return;
			sleep(1);
		}
		if (n == 1)
			dump("/proc/interrupts", NULL);	/* once: the log buffer is small */
		clock_gettime(CLOCK_MONOTONIC, &now);
	} while (now.tv_sec - t0.tv_sec < limit);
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
	/* bionic programs abort without urandom until the kernel's generator is seeded */
	mknod("/dev/null", S_IFCHR | 0666, makedev(1, 3));
	mknod("/dev/zero", S_IFCHR | 0666, makedev(1, 5));
	mknod("/dev/random", S_IFCHR | 0666, makedev(1, 8));
	mknod("/dev/urandom", S_IFCHR | 0666, makedev(1, 9));
	mknod("/dev/tty", S_IFCHR | 0666, makedev(5, 0));
	kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
	/* By default the kernel drops most /dev/kmsg lines from userspace (10 per 5 s). */
	if (put("/proc/sys/kernel/printk_devkmsg", "on\n"))	/* the newline is required */
		say("kmsg rate limit still on\n");

	say("start\n");
	load_modules();
	say("waiting %d s for deferred probes\n", SETTLE_SECONDS);
	sleep(SETTLE_SECONDS);
	mount("debugfs", "/sys/kernel/debug", "debugfs", 0, NULL);
	dump("/sys/kernel/debug/devices_deferred", NULL);
	dump("/proc/partitions", NULL);
	dump("/proc/modules", NULL);
	dump("/sys/kernel/debug/pinctrl/1000b000.pinctrl/pinmux-pins", "mmc");
	dump("/sys/kernel/debug/mmc0/ios", NULL);
	set_read_only();
	if (access(SHELL, X_OK))
		chain();
	report();
	if (!access("/chain.now", F_OK))
		chain();
	say("restarting\n");
	reboot(RB_AUTOBOOT);
	for (;;)
		pause();
}
