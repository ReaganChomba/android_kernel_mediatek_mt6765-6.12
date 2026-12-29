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
 *
 * Exception, for a local Android boot image only: with ANDROID_DIAG in the ramdisk it
 * loads the modules (with lib/modules/modules.options), starts the USB kernel log and
 * hands over to CHAIN_INIT (Android first-stage init) at once. The log keeps running
 * under Android, nothing is marked read-only and no test runs.
 */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <signal.h>
#include <stdint.h>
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
#include <linux/dma-heap.h>
#include <linux/input.h>
#include <sys/mman.h>

#define SETTLE_SECONDS 8
#define CHAIN_INIT "/init.chain"
#define ANDROID_DIAG "/x652.android-diag"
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

/*
 * Parameters for name from lib/modules/modules.options ("options <module> <params>",
 * module names with '-' or '_'), as Android's first-stage modprobe applies them.
 */
static const char *module_options(const char *name)
{
	static char line[512], want[128];
	FILE *f = fopen("/lib/modules/modules.options", "re");
	size_t i;

	snprintf(want, sizeof(want), "%s", name);
	for (i = 0; want[i]; i++)
		if (want[i] == '-')
			want[i] = '_';
	if (i > 3 && !strcmp(want + i - 3, ".ko"))
		want[i - 3] = '\0';
	while (f && fgets(line, sizeof(line), f)) {
		char mod[128];
		int at = 0;

		line[strcspn(line, "\n")] = '\0';
		if (sscanf(line, "options %127s %n", mod, &at) != 1 || !at)
			continue;
		for (i = 0; mod[i]; i++)
			if (mod[i] == '-')
				mod[i] = '_';
		if (!strcmp(mod, want)) {
			fclose(f);
			return line + at;
		}
	}
	if (f)
		fclose(f);
	return "";
}

static int load_one(const char *name)
{
	char path[256];
	const char *opts = module_options(name);
	int mod;
	long ret;

	snprintf(path, sizeof(path), "/lib/modules/%s", name);
	mod = open(path, O_RDONLY | O_CLOEXEC);
	if (mod < 0) {
		say("open %s: %s\n", name, strerror(errno));
		return -1;
	}
	ret = syscall(SYS_finit_module, mod, opts, 0);
	close(mod);
	if (ret && errno != EEXIST) {
		say("load %s: %s\n", name, strerror(errno));
		return -1;
	}
	if (opts[0])
		say("load %s (%s): ok\n", name, opts);
	else
		note("load %s: ok\n", name);
	return 0;
}

/*
 * Audio stage 1: the donor MT6765/MT6357 legacy ASoC stack and one quiet tone.
 *
 * The audio modules are not loaded by PID 1. The 6.12 kernel panics on oops
 * (CONFIG_PANIC_ON_OOPS=y) and this vendor stack is new here, so audio_test()
 * loads them in a child process with kernel.panic_on_oops=0 for its runtime;
 * the parent sets it back to 1 once the child has ended. Nothing is written to
 * any block device and no setting survives the reboot.
 *
 * The tone: 0.5 s of 1 kHz at -30 dBFS (amplitude 1036 of 32767), 10 ms fades,
 * between 0.1 s of silence on each side, S16_LE stereo at 48 kHz on the DL1
 * PCM ("MultiMedia1_PLayback", mtk-soc-machine.c). Line-out gain index 18 is
 * -10 dB (DAC_DL_PGA_Speaker_GAIN in mtk-soc-codec-6357.c; index 0 is +8 dB,
 * 19 is -40 dB). Order as the codec controls expect: gains, Speaker_Amp_Switch
 * (MT6357 line-out), Ext_Speaker_Amp_Switch (GPIO151 amplifier, 40 ms warm-up),
 * and in reverse at the end, gains back to -40 dB. PCM writes are non-blocking
 * with a poll timeout and the child has a 20 s alarm.
 */
#include <sound/asound.h>

static const char *const audio_prefix[] = {
	"mtk-soc-", "mtk-auddrv-", "snd-mtk-soc-codec-6357", "mt6357-accdet",
	"mtk-btcvsd", "nvmem-mt635x-efuse",
};
static char audio_mods[48][48];
static int audio_count;

static int is_audio(const char *name)
{
	size_t i;

	for (i = 0; i < sizeof(audio_prefix) / sizeof(audio_prefix[0]); i++)
		if (!strncmp(name, audio_prefix[i], strlen(audio_prefix[i]))) {
			if (audio_count < (int)(sizeof(audio_mods) / sizeof(audio_mods[0])))
				snprintf(audio_mods[audio_count++], sizeof(audio_mods[0]), "%s", name);
			else
				say("audio: too many modules, %s not loaded\n", name);
			return 1;
		}
	return 0;
}

/* Load the audio set: passes until nothing more loads (finit_module fails on unknown symbols). */
static void audio_load(void)
{
	int done[48] = { 0 }, left = audio_count, progress = 1, i;

	while (left && progress) {
		progress = 0;
		for (i = 0; i < audio_count; i++) {
			char path[96];
			int fd;

			if (done[i])
				continue;
			snprintf(path, sizeof(path), "/lib/modules/%.47s", audio_mods[i]);
			fd = open(path, O_RDONLY | O_CLOEXEC);
			if (fd < 0) {
				say("  audio: open %s: %s\n", audio_mods[i], strerror(errno));
				done[i] = 1;
				left--;
				continue;
			}
			if (!syscall(SYS_finit_module, fd, "", 0) || errno == EEXIST) {
				note("audio load %s: ok\n", audio_mods[i]);
				done[i] = 1;
				left--;
				progress = 1;
			}
			close(fd);
		}
	}
	for (i = 0; i < audio_count; i++)
		if (!done[i])
			say("  audio: %s did not load\n", audio_mods[i]);
	say("  audio: %d of %d modules loaded\n", audio_count - left, audio_count);
}

static int ctl_enum(int fd, const char *name, unsigned int item)
{
	struct snd_ctl_elem_value v;

	memset(&v, 0, sizeof(v));
	v.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
	snprintf((char *)v.id.name, sizeof(v.id.name), "%s", name);
	v.value.enumerated.item[0] = item;
	if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &v)) {
		say("  audio: %s=%u: %s\n", name, item, strerror(errno));
		return -1;
	}
	return 0;
}

static void hw_any(struct snd_pcm_hw_params *p)
{
	int n;

	memset(p, 0, sizeof(*p));
	for (n = SNDRV_PCM_HW_PARAM_FIRST_MASK; n <= SNDRV_PCM_HW_PARAM_LAST_MASK; n++)
		memset(&p->masks[n - SNDRV_PCM_HW_PARAM_FIRST_MASK], 0xff, sizeof(struct snd_mask));
	for (n = SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; n <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL; n++)
		p->intervals[n - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].max = ~0u;
	p->rmask = ~0u;
	p->info = ~0u;
}

static void hw_mask(struct snd_pcm_hw_params *p, int n, unsigned int bit)
{
	struct snd_mask *m = &p->masks[n - SNDRV_PCM_HW_PARAM_FIRST_MASK];

	memset(m, 0, sizeof(*m));
	m->bits[bit >> 5] = 1u << (bit & 31);
}

static void hw_int(struct snd_pcm_hw_params *p, int n, unsigned int value)
{
	struct snd_interval *i = &p->intervals[n - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];

	i->min = i->max = value;
	i->integer = 1;
}

/* Set an enumerated mixer control by item name (looked up, not assumed). */
static int ctl_set(int fd, const char *name, const char *item)
{
	struct snd_ctl_elem_info info;
	unsigned int i, items;

	memset(&info, 0, sizeof(info));
	info.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
	snprintf((char *)info.id.name, sizeof(info.id.name), "%s", name);
	if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) || info.type != SNDRV_CTL_ELEM_TYPE_ENUMERATED) {
		say("  audio: %s: %s\n", name, errno ? strerror(errno) : "not an enum");
		return -1;
	}
	items = info.value.enumerated.items;
	for (i = 0; i < items; i++) {
		info.value.enumerated.item = i;
		if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info))
			break;
		if (!strcmp(info.value.enumerated.name, item))
			return ctl_enum(fd, name, i);
	}
	say("  audio: %s has no item %s\n", name, item);
	return -1;
}

/* "CC-DD: id : name : playback N" line of a stream; -1 if absent. */
static int find_pcm(int *card, const char *stream, const char *dir)
{
	char line[256];
	int c, d, found = -1;
	FILE *f = fopen("/proc/asound/pcm", "re");

	while (f && fgets(line, sizeof(line), f))
		if (strstr(line, stream) && strstr(line, dir) &&
		    sscanf(line, "%d-%d:", &c, &d) == 2) {
			*card = c;
			found = d;
			break;
		}
	if (f)
		fclose(f);
	return found;
}

#define TONE_RATE 48000
#define TONE_FRAMES (TONE_RATE / 2)
#define TONE_FADE (TONE_RATE / 100)
#define TONE_GAP (TONE_RATE / 10)
#define TONE_AMPLITUDE 1036.0

static int open_class(const char *sys, const char *path, int flags);
static int open_input(const char *name, const char *node, int flags);

static int pcm_open(int card, int dev, char dir, int channels)
{
	struct snd_pcm_hw_params hw;
	char path[64], sys[96];
	int fd;

	snprintf(sys, sizeof(sys), "/sys/class/sound/pcmC%dD%d%c/dev", card, dev, dir);
	snprintf(path, sizeof(path), "/dev/snd/pcmC%dD%d%c", card, dev, dir);
	fd = open_class(sys, path, O_RDWR | O_NONBLOCK);
	if (fd < 0) {
		say("  audio: open %s: %s\n", path, strerror(errno));
		return -1;
	}
	hw_any(&hw);
	hw_mask(&hw, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
	hw_mask(&hw, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S16_LE);
	hw_mask(&hw, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
	hw_int(&hw, SNDRV_PCM_HW_PARAM_SAMPLE_BITS, 16);
	hw_int(&hw, SNDRV_PCM_HW_PARAM_FRAME_BITS, 16 * channels);
	hw_int(&hw, SNDRV_PCM_HW_PARAM_CHANNELS, channels);
	hw_int(&hw, SNDRV_PCM_HW_PARAM_RATE, TONE_RATE);
	hw_int(&hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 1024);
	hw_int(&hw, SNDRV_PCM_HW_PARAM_PERIODS, 4);
	if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) || ioctl(fd, SNDRV_PCM_IOCTL_PREPARE)) {
		say("  audio: %s hw_params/prepare: %s\n", path, strerror(errno));
		close(fd);
		return -1;
	}
	return fd;
}

#define MIC_FRAMES TONE_RATE		/* 1 s */
#define MIC_SKIP (TONE_RATE / 10)	/* the first 100 ms: ADC start-up */

/*
 * Stock vendor/etc/audio_device.xml paths (AudioParamOptions.xml: MTK_AUDIO_NUMBER_OF_MIC
 * 1, MTK_DUAL_MIC_SUPPORT no):
 * "builtin_Mic_SingleMic": MicSource1 ADC1, ADC_1 on, Preamp1/2 IN_ADC1; off: Preamp1/2
 * OPEN, ADC_1 off. ADC_2 stays off, so the right channel is 0 (as device run 23).
 * "builtin_Mic_Mic1": the same with ADC_2 on as well; both channels carry the one mic.
 * Records 1 s from MultiMedia1_Capture (UL1) and prints level per channel.
 */
static void mic_test(int ctl, const char *name, int adc2)
{
	static int16_t buf[MIC_FRAMES * 2];
	long got = 0, peak[2] = { 0, 0 }, sum[2] = { 0, 0 }, abs_sum[2] = { 0, 0 }, n;
	int card = -1, dev = find_pcm(&card, "MultiMedia1_Capture", "capture"), pcm, c;
	int xruns = 0, wakeups = 0, timeouts = 0;
	struct timespec t0, now;

	if (dev < 0) {
		say("  mic: no MultiMedia1_Capture PCM\n");
		return;
	}
	pcm = pcm_open(card, dev, 'c', 2);
	if (pcm < 0)
		return;
	say("  mic: path %s\n", name);
	if (ctl_set(ctl, "Audio_MicSource1_Setting", "ADC1") || ctl_set(ctl, "Audio_ADC_1_Switch", "On") ||
	    (adc2 && ctl_set(ctl, "Audio_ADC_2_Switch", "On")) ||
	    ctl_set(ctl, "Audio_Preamp1_Switch", "IN_ADC1") || ctl_set(ctl, "Audio_Preamp2_Switch", "IN_ADC1"))
		goto off;
	if (ioctl(pcm, SNDRV_PCM_IOCTL_START)) {
		say("  mic: start: %s\n", strerror(errno));
		goto off;
	}
	clock_gettime(CLOCK_MONOTONIC, &t0);
	while (got < MIC_FRAMES) {
		struct snd_xferi x = { .buf = buf + got * 2, .frames = MIC_FRAMES - got };
		struct pollfd p = { .fd = pcm, .events = POLLIN };

		clock_gettime(CLOCK_MONOTONIC, &now);
		if (now.tv_sec - t0.tv_sec > 3) {
			say("  mic: read timed out at %ld frames\n", got);
			break;
		}
		if (!ioctl(pcm, SNDRV_PCM_IOCTL_READI_FRAMES, &x)) {
			got += x.result;
		} else if (errno == EAGAIN) {
			/*
			 * Short timeout: run 22 overran after one full 4096-frame buffer with a
			 * 200 ms poll, so period wake-ups may not arrive. Count both outcomes.
			 */
			if (poll(&p, 1, 10) > 0)
				wakeups++;
			else
				timeouts++;
		} else if (errno == EPIPE && xruns < 5) {
			xruns++;
			if (ioctl(pcm, SNDRV_PCM_IOCTL_PREPARE) || ioctl(pcm, SNDRV_PCM_IOCTL_START)) {
				say("  mic: restart after overrun: %s\n", strerror(errno));
				break;
			}
		} else {
			say("  mic: read at %ld frames: %s\n", got, strerror(errno));
			break;
		}
	}
	say("  mic: overruns %d, poll wake-ups %d, poll timeouts %d\n", xruns, wakeups, timeouts);
	for (n = MIC_SKIP; n < got; n++)
		for (c = 0; c < 2; c++) {
			long v = buf[n * 2 + c];

			sum[c] += v;
			abs_sum[c] += v < 0 ? -v : v;
			if ((v < 0 ? -v : v) > peak[c])
				peak[c] = v < 0 ? -v : v;
		}
	n = got > MIC_SKIP ? got - MIC_SKIP : 1;
	say("  mic: %ld frames; L peak %ld mean|x| %ld dc %ld; R peak %ld mean|x| %ld dc %ld\n", got,
	    peak[0], abs_sum[0] / n, sum[0] / n, peak[1], abs_sum[1] / n, sum[1] / n);
off:
	/* Always: a partly applied path is undone too. */
	ctl_set(ctl, "Audio_Preamp1_Switch", "OPEN");
	ctl_set(ctl, "Audio_Preamp2_Switch", "OPEN");
	ctl_set(ctl, "Audio_ADC_1_Switch", "Off");
	if (adc2)
		ctl_set(ctl, "Audio_ADC_2_Switch", "Off");
	ioctl(pcm, SNDRV_PCM_IOCTL_DROP);
	close(pcm);
}

/* The machine driver's jack (snd_soc_card_jack_new "Headset Jack"): SW_HEADPHONE_INSERT, SW_MICROPHONE_INSERT. */
static void jack_report(void)
{
	unsigned long sw[(SW_MAX + 1 + 8 * sizeof(long) - 1) / (8 * sizeof(long))];
	int fd = open_input("mt-snd-card Headset Jack", "/dev/smoke-jack", O_RDONLY);

	memset(sw, 0, sizeof(sw));
	if (fd < 0 || ioctl(fd, EVIOCGSW(sizeof(sw)), sw) < 0) {
		say("  audio: headset jack: %s\n", strerror(errno));
	} else {
		say("  audio: headset jack: headphone %d, microphone %d\n",
		    !!(sw[0] & (1UL << SW_HEADPHONE_INSERT)), !!(sw[0] & (1UL << SW_MICROPHONE_INSERT)));
	}
	if (fd >= 0)
		close(fd);
}

static void audio_test(void)
{
	static int16_t buf[(TONE_GAP * 2 + TONE_FRAMES) * 2];
	char path[64], sys[96];
	double s0 = 0, s1 = 0.13052619222005157, k = 2 * 0.99144486137381038;	/* sin, 2cos of 2pi/48 */
	int card = -1, dev = -1, ctl = -1, pcm = -1, i, tries, xruns = 0, amp = 0;
	long total = sizeof(buf) / sizeof(buf[0]) / 2, written = 0;
	struct timespec t0, now;

	alarm(25);
	audio_load();
	for (tries = 0; tries < 50 && (dev = find_pcm(&card, "MultiMedia1_PLayback", "playback")) < 0; tries++)
		usleep(100000);
	if (dev < 0) {
		say("  audio: no MultiMedia1_PLayback PCM after 5 s\n");
		dump("/proc/asound/cards", NULL);
		dump("/proc/asound/pcm", NULL);
		return;
	}
	say("  audio: DL1 is card %d device %d\n", card, dev);
	dump("/proc/asound/cards", NULL);

	/* 1 kHz: a sine recurrence, so no libm in the static init. */
	for (i = 0; i < TONE_FRAMES; i++) {
		double g = i < TONE_FADE ? (double)i / TONE_FADE :
			   i >= TONE_FRAMES - TONE_FADE ? (double)(TONE_FRAMES - 1 - i) / TONE_FADE : 1.0;
		int16_t v = (int16_t)(s0 * TONE_AMPLITUDE * g);
		double s2 = k * s1 - s0;

		buf[(TONE_GAP + i) * 2] = buf[(TONE_GAP + i) * 2 + 1] = v;
		s0 = s1;
		s1 = s2;
	}

	/* No devtmpfs here: make the nodes from sysfs, like the display and input. */
	mkdir("/dev/snd", 0755);
	snprintf(sys, sizeof(sys), "/sys/class/sound/controlC%d/dev", card);
	snprintf(path, sizeof(path), "/dev/snd/controlC%d", card);
	ctl = open_class(sys, path, O_RDWR);
	if (ctl < 0) {
		say("  audio: open %s: %s\n", path, strerror(errno));
		goto out;
	}
	pcm = pcm_open(card, dev, 'p', 2);
	if (pcm < 0)
		goto out;
	if (ctl_enum(ctl, "Lineout_PGAL_GAIN", 18) || ctl_enum(ctl, "Lineout_PGAR_GAIN", 18) ||
	    ctl_enum(ctl, "Speaker_Amp_Switch", 1))
		goto off;
	amp = 1;
	if (ctl_enum(ctl, "Ext_Speaker_Amp_Switch", 1))
		goto off;
	amp = 2;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	while (written < total) {
		struct snd_xferi x = { .buf = buf + written * 2, .frames = total - written };
		struct pollfd p = { .fd = pcm, .events = POLLOUT };

		clock_gettime(CLOCK_MONOTONIC, &now);
		if (now.tv_sec - t0.tv_sec > 3) {
			say("  audio: write timed out at %ld of %ld frames\n", written, total);
			break;
		}
		if (!ioctl(pcm, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x)) {
			written += x.result;
		} else if (errno == EPIPE) {
			xruns++;
			if (ioctl(pcm, SNDRV_PCM_IOCTL_PREPARE))
				break;
		} else if (errno == EAGAIN) {
			if (poll(&p, 1, 200) <= 0) {
				say("  audio: no room in the buffer for 200 ms at %ld frames\n", written);
				break;
			}
		} else {
			say("  audio: write: %s\n", strerror(errno));
			break;
		}
	}
	usleep(200000);	/* the 4 x 1024 frame buffer drains in 85 ms */
	say("  audio: tone wrote %ld of %ld frames, %d underruns\n", written, total, xruns);
off:
	if (amp >= 2)
		ctl_enum(ctl, "Ext_Speaker_Amp_Switch", 0);
	if (amp >= 1)
		ctl_enum(ctl, "Speaker_Amp_Switch", 0);
	ctl_enum(ctl, "Lineout_PGAL_GAIN", 19);
	ctl_enum(ctl, "Lineout_PGAR_GAIN", 19);
	ioctl(pcm, SNDRV_PCM_IOCTL_DROP);
	close(pcm);
	pcm = -1;
	jack_report();
	mic_test(ctl, "builtin_Mic_SingleMic", 0);
	mic_test(ctl, "builtin_Mic_Mic1", 1);
out:
	if (pcm >= 0)
		close(pcm);
	if (ctl >= 0)
		close(ctl);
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
		if (is_first(name) || is_audio(name))
			continue;
		if (load_one(name))
			failed++;
		else
			loaded++;
	}
	say("modules loaded %d, failed %d, audio deferred %d\n", loaded, failed, audio_count);
}

static pid_t children[8];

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

static void chain(int keep_log)
{
	char *const argv[] = { "/init", NULL };
	struct stat st;

	if (stat(CHAIN_INIT, &st) || !S_ISREG(st.st_mode))
		return;
	say("handing over to %s as /init%s\n", CHAIN_INIT, keep_log ? ", USB log kept" : "");
	if (!keep_log)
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
/*
 * The read-only MT6357 gauge module (MFD cell "mt6357-gauge"): each read latches the
 * gauge once, nothing is reset or calibrated. i_ma > 0 is charging; dcar_mah counts
 * from the module's probe; soc_est is an estimate from the stock battery0 table only.
 */
#define GAUGE_DRIVER "/sys/bus/platform/drivers/mt6357-gauge-x652"
static void report_gauge(void)
{
	char path[300], line[240] = "";
	struct dirent *e;
	DIR *dir = opendir(GAUGE_DRIVER);

	while (dir && (e = readdir(dir)))
		if (strstr(e->d_name, "gauge")) {
			snprintf(path, sizeof(path), GAUGE_DRIVER "/%.200s/x652_gauge", e->d_name);
			if (*get(path, line, sizeof(line)))
				break;
		}
	if (dir)
		closedir(dir);
	say("  gauge: %s\n", *line ? line : "no gauge driver");
}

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
	report_gauge();
	say("  cpu dvfs: %s\n", get("/sys/bus/platform/devices/cpu-dvfs-monitor/state", line, sizeof(line)));
	{
		char state[1024];	/* read only; the smoke test never writes x652-cpufreq/enable */

		say("  cpufreq: %s\n", get("/sys/bus/platform/devices/x652-cpufreq/state", state, sizeof(state)));
	}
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
/*
 * Output off/on, three times, 3 s off each, with the display driver's panel_power
 * (the 4.9 panel power-off/on sequence, on by default; written once more here in
 * case it was switched off). After each wake the vsync checks must pass again: DSI
 * video and RDMA0 frame done are back. Kernel lines to expect per cycle:
 * "panel off: video stopped, path stopped, 0x28 0x10, bias off",
 * "panel on: path reset, bias (0 I2C errors), reset, 113 commands sent, ...", and
 * from the touch driver "chip answers after panel power on". The person at the phone
 * checks the picture after the last wake (no columns at the left) and touches it.
 */
#define PANEL_POWER "/sys/module/x652_display/parameters/panel_power"
static void sleep_check(struct screen *s)
{
	struct drm_mode_crtc off = { .crtc_id = s->crtc };
	struct timespec t0;
	int cycle, power = !put(PANEL_POWER, "Y");

	say("  panel: power off/on %s\n", power ? "with the 4.9 sequence" : "not available, backlight only");
	for (cycle = 1; cycle <= 3; cycle++) {
		clock_gettime(CLOCK_MONOTONIC, &t0);
		if (ioctl(s->fd, DRM_IOCTL_MODE_SETCRTC, &off)) {
			say("  panel %d: off failed: %s\n", cycle, strerror(errno));
			break;
		}
		say("  panel %d: off in %ld ms, on again in 3 s\n", cycle, ms_since(&t0));
		sleep(3);
		clock_gettime(CLOCK_MONOTONIC, &t0);
		if (show(s, s->fb)) {
			say("  panel %d: on failed: %s\n", cycle, strerror(errno));
			break;
		}
		say("  panel %d: on in %ld ms\n", cycle, ms_since(&t0));
		vsync_checks(s);
	}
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

/*
 * USB OTG host mode (stage 1). In host mode the USB serial link is gone, so every change
 * is also appended to /otg.log (initramfs): `cat /otg.log` after reconnecting the PC.
 *   role     /sys/class/usb_role/<sw>/role (musb is_host: host, else device)
 *   vbus_on  /sys/module/musb_hdrc/parameters/vbus_on, set right before the GPIO42 boost
 *   iddig    /sys/module/musb_hdrc/parameters/iddig_cnt, ID EINT count
 *   GPIO41/42 debugfs pinctrl "pins": "<mode><dir><out><in>" (41 = ID in, 42 = boost enable)
 * A USB disk is made read-only (BLKROSET) before 4 MiB of it are read; nothing is mounted.
 */
#define OTG_LOG "/otg.log"
#define PINS "/sys/kernel/debug/pinctrl/1000b000.pinctrl/pins"

static void otg_pin(int gpio, char *out, size_t size)
{
	char want[16], line[256];
	FILE *f = fopen(PINS, "re");

	snprintf(want, sizeof(want), "(GPIO%d)", gpio);
	snprintf(out, size, "?");
	while (f && fgets(line, sizeof(line), f))
		if (strstr(line, want)) {
			char *p = strchr(line, ':');	/* "pin 42 (GPIO42) 042: 0111..." */

			if (p && p[1] == ' ')
				snprintf(out, size, "%.4s", p + 2);	/* mode dir out in */
			break;
		}
	if (f)
		fclose(f);
}

static void otg_role(char *out, size_t size)
{
	char path[300];
	struct dirent *e;
	DIR *dir = opendir("/sys/class/usb_role");

	snprintf(out, size, "?");
	while (dir && (e = readdir(dir)))
		if (e->d_name[0] != '.') {
			snprintf(path, sizeof(path), "/sys/class/usb_role/%.200s/role", e->d_name);
			get(path, out, size);
		}
	if (dir)
		closedir(dir);
}

/* USB devices behind the root hub: "1-1 058f:6387 Mass Storage" ... */
static void otg_devices(char *out, size_t size)
{
	char path[300], vid[8], pid[8], name[48];
	struct dirent *e;
	size_t used = 0;
	DIR *dir = opendir("/sys/bus/usb/devices");

	out[0] = '\0';
	while (dir && (e = readdir(dir)) && used < size)
		if (isdigit((unsigned char)e->d_name[0]) && !strchr(e->d_name, ':')) {
			snprintf(path, sizeof(path), "/sys/bus/usb/devices/%.200s/idVendor", e->d_name);
			get(path, vid, sizeof(vid));
			snprintf(path, sizeof(path), "/sys/bus/usb/devices/%.200s/idProduct", e->d_name);
			get(path, pid, sizeof(pid));
			snprintf(path, sizeof(path), "/sys/bus/usb/devices/%.200s/product", e->d_name);
			get(path, name, sizeof(name));
			used += snprintf(out + used, size - used, " %s %s:%s %s", e->d_name, vid, pid, name);
		}
	if (dir)
		closedir(dir);
}

static void otg_state(char *line, size_t size)
{
	char role[16], vbus[8], cnt[16], id[8], boost[8], online[8], devs[300];

	otg_role(role, sizeof(role));
	get("/sys/module/musb_hdrc/parameters/vbus_on", vbus, sizeof(vbus));
	get("/sys/module/musb_hdrc/parameters/iddig_cnt", cnt, sizeof(cnt));
	otg_pin(41, id, sizeof(id));
	otg_pin(42, boost, sizeof(boost));
	get("/sys/class/power_supply/usb/online", online, sizeof(online));
	otg_devices(devs, sizeof(devs));
	snprintf(line, size, "role %s, vbus_on %s, iddig %s, GPIO41 %s, GPIO42 %s, usb online %s,%s",
		 role, vbus, cnt, id, boost, online, *devs ? devs : " no devices");
}

/* Called from report(): one line per report. */
static void report_otg(void)
{
	char line[512];

	otg_state(line, sizeof(line));
	say("  otg: %s\n", line);
}

/* Mark any USB disk read-only before anything reads it, then read 4 MiB of it. */
static void otg_disk(FILE *log)
{
	struct dirent *e;
	DIR *dir = opendir("/sys/class/block");

	while (dir && (e = readdir(dir))) {
		char path[300], buf[65536];
		int fd, on = 1, i;
		struct timespec t0, t1;

		if (strncmp(e->d_name, "sd", 2) || strlen(e->d_name) != 3)
			continue;
		fd = block_node(e->d_name, path, sizeof(path)) ? -1 : open(path, O_RDONLY | O_CLOEXEC);
		if (fd < 0 || ioctl(fd, BLKROSET, &on)) {
			say("  otg: %s not made read-only, not read\n", e->d_name);
			if (fd >= 0)
				close(fd);
			continue;
		}
		clock_gettime(CLOCK_MONOTONIC, &t0);
		for (i = 0; i < 64 && read(fd, buf, sizeof(buf)) == sizeof(buf); i++)
			;
		clock_gettime(CLOCK_MONOTONIC, &t1);
		close(fd);
		say("  otg: %s read-only, read %d KiB in %ld ms\n", e->d_name, i * 64,
		    (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000);
		if (log)
			fprintf(log, "%s read %d KiB\n", e->d_name, i * 64);
	}
	if (dir)
		closedir(dir);
}

/*
 * Child: poll once a second, log every change. After host mode the kernel gives the
 * gadget its device role back (mt6357-charger-x652: mt_usb_connect() on the next VBUS
 * edge, as 4.9 charger detection; kernel line "VBUS in: USB connect"), so this only
 * logs it. The earlier userspace workaround (cmode 0 then 3) is gone so that the
 * kernel path is what gets tested.
 */
static void otg_watch(void)
{
	char last[512] = "", now[512], role[16], was[16] = "device";

	for (;;) {
		otg_state(now, sizeof(now));
		if (strcmp(now, last)) {
			FILE *log = fopen(OTG_LOG, "ae");
			struct timespec t;

			clock_gettime(CLOCK_MONOTONIC, &t);
			say("  otg: %s\n", now);
			if (log)
				fprintf(log, "%ld s: %s\n", (long)t.tv_sec, now);
			otg_role(role, sizeof(role));
			if (!strcmp(role, "host") && strstr(now, " 1-"))
				otg_disk(log);
			if (!strcmp(was, "host") && !strcmp(role, "device")) {
				say("  otg: host mode ended; plug the PC in for the device role\n");
				if (log)
					fprintf(log, "host mode ended\n");
			}
			snprintf(was, sizeof(was), "%s", role);
			snprintf(last, sizeof(last), "%s", now);
			if (log)
				fclose(log);
		}
		sleep(1);
	}
}
/*
 * CONNSYS stage 1a: the read-only probe's snapshot (SPM power status, CONN bus
 * protection, CONNSYS CPU reset bit, EMI carve-out, supplies). Nothing is powered.
 */
#define CONSYS_DEV "/sys/bus/platform/devices/18002000.consys"

static void report_consys(void)
{
	char buf[1024], drv[256];
	ssize_t n;
	int fd;

	n = readlink(CONSYS_DEV "/driver", drv, sizeof(drv) - 1);
	if (n < 0) {
		say("  consys: no driver bound: %s\n", strerror(errno));
		return;
	}
	drv[n] = 0;
	say("  consys: driver %s\n", strrchr(drv, '/') ? strrchr(drv, '/') + 1 : drv);
	fd = open(CONSYS_DEV "/snapshot", O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		say("  consys: snapshot: %s\n", strerror(errno));
		return;
	}
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return;
	buf[n] = 0;
	for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n"))
		say("  consys: %s\n", line);
	/* Stage 1b runs from report(), last (report 4): see report_consys_chipid(). */
}

/*
 * GPU stage 1: x652-gpu-probe snapshot (always-on SPM/INFRA registers only); with run, the
 * once-per-boot id_test: 4.9 first GPU power-on, RGX BVNC read, 4.9 power-off.
 */
#define GPU_DEV "/sys/bus/platform/devices/13000000.mfg_doma"

static void report_gpu(int run)
{
	char buf[1024], drv[256];
	ssize_t n;
	int fd;

	n = readlink(GPU_DEV "/driver", drv, sizeof(drv) - 1);
	if (n < 0) {
		say("  gpu: no driver bound: %s\n", strerror(errno));
		return;
	}
	drv[n] = 0;
	say("  gpu: driver %s\n", strrchr(drv, '/') ? strrchr(drv, '/') + 1 : drv);
	if (run) {
		int ret = put(GPU_DEV "/id_test", "1");

		say("  gpu: id_test: %s\n", ret ? strerror(-ret) : "ran");
		say("  gpu: result: %s\n", get(GPU_DEV "/id_test", buf, sizeof(buf)));
	}
	fd = open(GPU_DEV "/snapshot", O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		say("  gpu: snapshot: %s\n", strerror(errno));
		return;
	}
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return;
	buf[n] = 0;
	for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n"))
		say("  gpu: %s\n", line);
}

/*
 * Sensors stage 1: write 1 to "identify", every result line to the console. Report 3: it reads
 * SCP clock-control registers that LK left powered down in recovery, so it runs after the
 * report-2 tests and before the CONN test.
 */
#define SENSOR_DEV "/sys/bus/platform/drivers/x652-sensor-probe/x652-sensor-probe"
static void report_sensors(void)
{
	char line[256];
	FILE *f;
	int ret = put(SENSOR_DEV "/identify", "1");

	if (ret) {
		say("  sensors: no device or identify failed: %s\n", strerror(-ret));
		return;
	}
	f = fopen(SENSOR_DEV "/result", "re");
	while (f && fgets(line, sizeof(line), f))
		say("  sensors: %s", line);
	if (f)
		fclose(f);
}

/*
 * Sensors stage 2: one reading of every channel of the AP IIO sensor drivers. Each driver
 * names its IIO device: mmc5633-x652 "mmc5603", mc3416-x652 "mc3416", stk3337-x652
 * "stk3337". Other IIO devices (AUXADC) are skipped.
 */
static void report_iio(void)
{
	static const struct {
		const char *name;
		const char *chans[6];
	} devs[] = {
		{ "mmc5603", { "in_magn_x_raw", "in_magn_y_raw", "in_magn_z_raw", "in_temp_raw" } },
		{ "mc3416", { "in_accel_x_raw", "in_accel_y_raw", "in_accel_z_raw", "in_accel_scale",
			      "in_accel_mount_matrix" } },
		{ "stk3337", { "in_illuminance_raw", "in_illuminance_input", "in_intensity_raw",
			       "in_proximity_raw" } },
	};
	char path[160], name[32], val[64];
	struct dirent *e;
	DIR *d = opendir("/sys/bus/iio/devices");
	int found = 0;

	while (d && (e = readdir(d))) {
		size_t i, k;

		if (strncmp(e->d_name, "iio:device", 10))
			continue;
		snprintf(path, sizeof(path), "/sys/bus/iio/devices/%s/name", e->d_name);
		get(path, name, sizeof(name));
		for (i = 0; i < sizeof(devs) / sizeof(devs[0]) && strcmp(name, devs[i].name); i++)
			;
		if (i == sizeof(devs) / sizeof(devs[0]))
			continue;
		found++;
		for (k = 0; k < sizeof(devs[i].chans) / sizeof(devs[i].chans[0]) && devs[i].chans[k]; k++) {
			snprintf(path, sizeof(path), "/sys/bus/iio/devices/%s/%s", e->d_name, devs[i].chans[k]);
			say("  iio: %s %s %s = %s\n", e->d_name, name, devs[i].chans[k],
			    *get(path, val, sizeof(val)) ? val : "(unreadable)");
		}
	}
	if (d)
		closedir(d);
	if (!found)
		say("  iio: no sensor IIO device (%s)\n", d ? "none named mmc5603/mc3416/stk3337" : strerror(errno));
}

/*
 * DMA-BUF heaps (x652-system-heap.ko, the pinned ACK system heap): list /sys/class/dma_heap,
 * then allocate from "system" (4 MiB, so the 1 MiB-order path runs) and "system-uncached",
 * mmap each, write a pattern and read it back. This is what Android's codec2 and gralloc
 * do through /dev/dma_heap/<name>. Report 1.
 */
static void report_dma_heap(void)
{
	static const struct {
		const char *name;
		size_t len;
	} tests[] = { { "system", 4 << 20 }, { "system-uncached", 64 << 10 } };
	char sys[96], path[64], list[160] = "";
	struct dirent *e;
	DIR *d = opendir("/sys/class/dma_heap");
	size_t i, k;

	while (d && (e = readdir(d)))
		if (e->d_name[0] != '.' && strlen(list) + strlen(e->d_name) + 2 < sizeof(list))
			strcat(strcat(list, " "), e->d_name);
	if (d)
		closedir(d);
	say("  dma_heap: heaps:%s\n", d ? (*list ? list : " none") : " (no /sys/class/dma_heap)");
	mkdir("/dev/dma_heap", 0755);
	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		struct dma_heap_allocation_data alloc = { .len = tests[i].len, .fd_flags = O_RDWR | O_CLOEXEC };
		unsigned char *p;
		int heap, bad = 0;

		snprintf(sys, sizeof(sys), "/sys/class/dma_heap/%s/dev", tests[i].name);
		snprintf(path, sizeof(path), "/dev/dma_heap/%s", tests[i].name);
		heap = open_class(sys, path, O_RDONLY);
		if (heap < 0) {
			say("  dma_heap: %s: no device\n", tests[i].name);
			continue;
		}
		if (ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &alloc)) {
			say("  dma_heap: %s: alloc %zu failed: %s\n", tests[i].name, tests[i].len, strerror(errno));
			close(heap);
			continue;
		}
		close(heap);
		p = mmap(NULL, tests[i].len, PROT_READ | PROT_WRITE, MAP_SHARED, alloc.fd, 0);
		if (p == MAP_FAILED) {
			say("  dma_heap: %s: mmap failed: %s\n", tests[i].name, strerror(errno));
			close(alloc.fd);
			continue;
		}
		for (k = 0; k < tests[i].len; k++)
			bad += p[k] != 0;	/* the heap hands out zeroed pages (__GFP_ZERO) */
		for (k = 0; k < tests[i].len; k++)
			p[k] = (unsigned char)(k * 7 + 1);
		for (k = 0; k < tests[i].len; k++)
			bad += p[k] != (unsigned char)(k * 7 + 1);
		munmap(p, tests[i].len);
		close(alloc.fd);
		say("  dma_heap: %s: %zu bytes alloc+mmap %s (%d bad bytes)\n", tests[i].name, tests[i].len,
		    bad ? "FAILED" : "ok", bad);
	}
}

/* Stage 1b: once per boot; 4.9 CONN power-on to the chip-ID read, CPU reset held, all off again. */
static void report_consys_chipid(void)
{
	char line[256];
	/* 2 = stage 1c: the 4.9 order without the HIF_ON clock gate that stopped run 22 */
	int ret = put(CONSYS_DEV "/chipid_test", "2");

	say("  consys: chipid_test: %s\n", ret ? strerror(-ret) : "ran");
	say("  consys: chipid: %s\n", get(CONSYS_DEV "/chipid", line, sizeof(line)));
	say("  consys: after: %s\n", get(CONSYS_DEV "/snapshot", line, sizeof(line)));
}

/*
 * MD1/CCCI stage 1: x652-md-probe's read-only snapshot (LK hand-off, ccci carve-outs, MD1
 * MTCMOS/bus protection/srcclkena/clock mode, VMODEM). Nothing is powered.
 * The node has reg 0x0d0cf000, so the platform device is "d0cf000.mddriver".
 */
#define MD_DEV "/sys/bus/platform/devices/d0cf000.mddriver"

static void report_modem(void)
{
	char buf[4096], drv[256];
	ssize_t n;
	int fd;

	n = readlink(MD_DEV "/driver", drv, sizeof(drv) - 1);
	if (n < 0) {
		say("  modem: no driver bound: %s\n", strerror(errno));
		return;
	}
	drv[n] = 0;
	say("  modem: driver %s\n", strrchr(drv, '/') ? strrchr(drv, '/') + 1 : drv);
	fd = open(MD_DEV "/snapshot", O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		say("  modem: snapshot: %s\n", strerror(errno));
		return;
	}
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return;
	buf[n] = 0;
	for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n"))
		say("  modem: %s\n", line);
}

/*
 * Camera stage 1: x652-camera powers each sensor with its 4.9 sequence, reads its ID and
 * powers it off again, when 1 is written to "scan". One console line per slot.
 */
#define CAMERA_DEV "/sys/bus/platform/drivers/x652-camera/1a040000.kd_camera_hw1"
static void report_camera(void)
{
	char line[128];
	int ret = put(CAMERA_DEV "/scan", "1");
	FILE *f;

	if (ret) {
		say("  camera: no x652-camera device or scan failed: %s\n", strerror(-ret));
		return;
	}
	f = fopen(CAMERA_DEV "/sensors", "re");
	while (f && fgets(line, sizeof(line), f))
		say("  camera: %s", line);
	if (f)
		fclose(f);
}

/* Fingerprint / rear flash stage 1: write 1 to "identify", one console line each. */
#define FP_DEV "/sys/bus/spi/drivers/x652-fp-probe/spi0.0"
#define FLASH_DEV "/sys/bus/i2c/drivers/x652-flash-probe/5-0063"
static void report_identify(const char *what, const char *dev)
{
	char path[128], line[128];
	FILE *f;
	int ret;

	snprintf(path, sizeof(path), "%s/identify", dev);
	ret = put(path, "1");
	if (ret) {
		say("  %s: no device or identify failed: %s\n", what, strerror(-ret));
		return;
	}
	snprintf(path, sizeof(path), "%s/result", dev);
	f = fopen(path, "re");
	if (f && fgets(line, sizeof(line), f))
		say("  %s: %s", what, line);
	if (f)
		fclose(f);
}

/* Vibrator stage 1: donor regulator-vibrator (LED class "vibrator", VIBR LDO at the stock 3.0 V). */
static void report_vibrator(void)
{
	int on = put("/sys/class/leds/vibrator/brightness", "255"), off;

	usleep(200000);
	off = put("/sys/class/leds/vibrator/brightness", "0");
	say("  vibrator: 200 ms buzz, on %d off %d\n", on, off);
}

/*
 * The 4.9 vibrator files activate/duration/state (4.9 vibrator_drv.c:190-192) are the
 * standard "transient" LED trigger in 6.12. One 200 ms buzz through it; afterwards
 * activate must read 0 again (the trigger timer ended it).
 */
#define VIBR "/sys/class/leds/vibrator/"
static void report_vibrator_transient(void)
{
	char act[16] = "";
	int t = put(VIBR "trigger", "transient"), d = -1, s = -1, a = -1;

	if (!t) {
		d = put(VIBR "duration", "200");
		s = put(VIBR "state", "1");
		a = put(VIBR "activate", "1");
		usleep(400000);
		get(VIBR "activate", act, sizeof(act));
		put(VIBR "trigger", "none");
	}
	say("  vibrator: transient 200 ms: trigger %d duration %d state %d activate %d, after: activate %s\n",
	    t, d, s, a, act);
}

/*
 * Rear flash, LED class flash "x652:flash" (x652-flash-probe.c): torch at the lowest 4.9
 * torch level for 200 ms, then one flash at the lowest 4.9 flash level for 100 ms (the 4.9
 * default timeout). flash_strobe must read 0 afterwards (the driver's timeout ended it).
 */
#define FLED "/sys/class/leds/x652:flash/"
static void report_flash_led(void)
{
	char max[16] = "", fmax[16] = "", strobe[16] = "";
	int on, off, b, t, s;

	get(FLED "max_brightness", max, sizeof(max));
	get(FLED "max_flash_brightness", fmax, sizeof(fmax));
	on = put(FLED "brightness", "1");
	usleep(200000);
	off = put(FLED "brightness", "0");
	b = put(FLED "flash_brightness", "1");
	t = put(FLED "flash_timeout", "100000");
	s = put(FLED "flash_strobe", "1");
	usleep(300000);
	get(FLED "flash_strobe", strobe, sizeof(strobe));
	say("  flash led: max %s/%s, torch on %d off %d, flash level %d timeout %d strobe %d, after: strobe %s\n",
	    max, fmax, on, off, b, t, s, strobe);
}

/* SD card: mmc1 with the stock detect pin (GPIO0, high = card). A card shows up as mmc1:NNNN. */
static void report_sd(void)
{
	DIR *dir = opendir("/sys/class/mmc_host/mmc1");
	struct dirent *e;
	char card[64] = "";

	while (dir && (e = readdir(dir)))
		if (!strncmp(e->d_name, "mmc1:", 5))
			snprintf(card, sizeof(card), "%.60s", e->d_name);
	if (dir)
		closedir(dir);
	say("  sd: %s\n", !dir ? "no mmc1 host" : *card ? card : "no card detected");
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
	children[6] = start(otg_watch);
	if (shell)
		*sh = start(usb_shell);
	do {
		say("=== report %d: cpus online %s ===\n", ++n,
		    get("/sys/devices/system/cpu/online", online, sizeof(online)));
		report_handoff();
		report_irqs(6);
		report_power();
		report_otg();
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
		if (n == 1) {
			dump("/proc/interrupts", NULL);	/* once: the log buffer is small */
			report_consys();
			report_modem();
			report_gpu(0);
			report_dma_heap();
			/* Raise-only: VSRAM then VPROC to the 4.9 voltage for LK's clocks. */
			say("  cpu dvfs: raise to the 4.9 voltage: %d\n",
			    put("/sys/bus/platform/devices/cpu-dvfs-monitor/raise", "1"));
		}
		if (n == 2) {
			report_camera();	/* after the first report is out */
			report_vibrator();
			report_vibrator_transient();
			report_identify("fingerprint", FP_DEV);
			report_identify("flash", FLASH_DEV);
			report_flash_led();
			report_sd();
			say("  audio: read-only check %d (kernel lines x652-audio)\n",
			    put("/sys/module/x652_audio_probe/parameters/run", "1"));
			if (audio_count) {
				say("  audio: panic_on_oops=0 for the test: %d\n",
				    put("/proc/sys/kernel/panic_on_oops", "0"));
				children[7] = start(audio_test);
			}
		}
		if (n == 3) {
			report_sensors();
			report_iio();
			report_gpu(1);
		}
		if (n == 4)	/* last: it powers the CONN domain */
			report_consys_chipid();
		if (n > 2 && children[7] > 0) {
			int status;

			if (waitpid(children[7], &status, WNOHANG) == children[7]) {
				say("  audio: test ended (status 0x%x), panic_on_oops=1: %d\n", status,
				    put("/proc/sys/kernel/panic_on_oops", "1"));
				children[7] = 0;
			} else {
				say("  audio: test still running\n");
			}
		}
		clock_gettime(CLOCK_MONOTONIC, &now);
	} while (now.tv_sec - t0.tv_sec < limit);
}

/*
 * Modem stage 1, read only.
 *
 * Logs what the stock LK told the kernel about the modem and checks that the
 * modem memory is either absent (modem not loaded) or reserved exactly as the
 * stock 4.9 boot had it. It reads only /sys/firmware/devicetree (the FDT LK
 * passed) and /proc/iomem. It loads no CCCI module, maps no memory, touches no
 * register, regulator, clock, EMI MPU or partition. Nothing here can start or
 * power the modem.
 *
 * Called once after set_read_only().
 *
 * Sources:
 *  - struct layout: 4.9 drivers/misc/mediatek/ccci_util/ccci_util_lib_fo.c:70-84
 *    (_ccci_lk_info, _ccci_lk_info_v2); the property is LK's raw little-endian
 *    struct, which 4.9 memcpy()s (same file :1069) and the donor too
 *    (ccci_util_lib_fo.c:696).
 *  - "no image enabled" when base == 0 and err_no == 0: 4.9 :1083-1088.
 *  - LK writes ccci,modem_info_v2 into /chosen: board/loader-dt-contract.json
 *    (/chosen writes); LK logs "[ccci] create modem arguments info DT OK" in
 *    recovery mode too (smoke612 workspace run2_20261221/expdb_1_12bee03.log:1719).
 *  - Normal-boot carve-outs: board/loader-reservations.json mblock-12/13/14-ccci
 *    = 4.9 LK log run2_20261221/pl_lk.txt:4258-4262.
 *  - Recovery boot: "[ccci] recovery mode, no need load modem" (expdb_1:1674),
 *    and the 6.12 kernel got no mblock-1x-ccci node (run9_20261221/kmsg.txt:10-28).
 */
#define MD_DT "/sys/firmware/devicetree/base"

/* Normal-boot LK carve-outs (board/loader-reservations.json). no_map as LK sets it. */
static const struct {
	const char *node;
	uint64_t base, size;
	int no_map;
} ccci_stock[] = {
	{ "mblock-12-ccci", 0x78000000ull, 0x170000ull, 1 },	/* AP-MD share memory, lk_info */
	{ "mblock-13-ccci", 0xae000000ull, 0x10000000ull, 0 },	/* MD ROM/RAM (map:1 in LK) */
	{ "mblock-14-ccci", 0x7c000000ull, 0x1600000ull, 1 },	/* CCB data buffer */
};

static const char *mroot = "";

static ssize_t md_prop(const char *rel, unsigned char *buf, size_t size)
{
	char path[512];
	ssize_t len;
	int fd;

	snprintf(path, sizeof(path), "%s" MD_DT "/%s", mroot, rel);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	len = read(fd, buf, size);
	close(fd);
	return len;
}

static int md_exists(const char *rel)
{
	char path[512];
	struct stat st;

	snprintf(path, sizeof(path), "%s" MD_DT "/%s", mroot, rel);
	return stat(path, &st) == 0;
}

static uint32_t md_le32(const unsigned char *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t md_be32(const unsigned char *p)
{
	return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static void md_hex_prop(const char *rel)
{
	unsigned char buf[64];
	char line[3 * sizeof(buf) + 1] = "";
	ssize_t len = md_prop(rel, buf, sizeof(buf)), i;

	if (len < 0) {
		say("  modem: %s absent\n", rel);
		return;
	}
	for (i = 0; i < len; i++)
		snprintf(line + 3 * i, 4, " %02x", buf[i]);
	say("  modem: %s (%zd bytes):%s\n", rel, len, line);
}

/* /firmware/android options LK fills from its env (loader-dt-contract.json). serialno is never read. */
static void md_lk_options(void)
{
	static const char *const keys[] = { "mode", "opt_md1_support", "opt_md3_support", "opt_lte_support",
		"opt_c2k_support", "opt_c2k_lte_mode", "opt_ps1_rat", "opt_eccci_c2k", "opt_using_default" };
	unsigned char buf[64];
	char rel[96];
	size_t i;
	ssize_t len;

	for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		snprintf(rel, sizeof(rel), "firmware/android/%s", keys[i]);
		len = md_prop(rel, buf, sizeof(buf) - 1);
		buf[len > 0 ? len : 0] = '\0';
		say("  modem: android.%s=%s\n", keys[i], len < 0 ? "(absent)" : (char *)buf);
	}
	say("  modem: md_attr_node %s\n", md_exists("md_attr_node") ? "present" : "absent");
}

/* Every reserved-memory child whose name has "ccci"; returns how many match stock exactly. */
static int md_carve_outs(int *found)
{
	char path[256], rel[320];
	unsigned char reg[16];
	struct dirent *e;
	DIR *d;
	int match = 0;
	size_t i;

	*found = 0;
	snprintf(path, sizeof(path), "%s" MD_DT "/reserved-memory", mroot);
	d = opendir(path);
	if (!d) {
		say("  modem: no /reserved-memory\n");
		return 0;
	}
	while ((e = readdir(d))) {
		uint64_t base, size;
		int nomap, ok = 0;

		if (!strstr(e->d_name, "ccci"))
			continue;
		(*found)++;
		snprintf(rel, sizeof(rel), "reserved-memory/%s/reg", e->d_name);
		if (md_prop(rel, reg, sizeof(reg)) != 16) {	/* 2/2 cells: loader-dt-contract.json */
			say("  modem: carve-out %s: no 2+2 cell reg\n", e->d_name);
			continue;
		}
		base = (uint64_t)md_be32(reg) << 32 | md_be32(reg + 4);
		size = (uint64_t)md_be32(reg + 8) << 32 | md_be32(reg + 12);
		snprintf(rel, sizeof(rel), "reserved-memory/%s/no-map", e->d_name);
		nomap = md_exists(rel);
		for (i = 0; i < sizeof(ccci_stock) / sizeof(ccci_stock[0]); i++)
			if (!strcmp(e->d_name, ccci_stock[i].node) && base == ccci_stock[i].base &&
			    size == ccci_stock[i].size && nomap == ccci_stock[i].no_map)
				ok = 1;
		match += ok;
		say("  modem: carve-out %s [%#llx,+%#llx) %s: %s\n", e->d_name, (unsigned long long)base,
		    (unsigned long long)size, nomap ? "no-map" : "map", ok ? "= stock" : "DIFFERS from stock");
	}
	closedir(d);
	return match;
}

/* Top-level /proc/iomem entries overlapping the stock modem ranges (needs root). */
static void md_iomem(void)
{
	char path[64], line[160];
	unsigned long long s, e;
	size_t i;
	FILE *f;

	snprintf(path, sizeof(path), "%s/proc/iomem", mroot);
	f = fopen(path, "re");
	if (!f) {
		say("  modem: /proc/iomem unreadable\n");
		return;
	}
	while (fgets(line, sizeof(line), f)) {
		if (line[0] == ' ' || sscanf(line, "%llx-%llx", &s, &e) != 2)
			continue;
		for (i = 0; i < sizeof(ccci_stock) / sizeof(ccci_stock[0]); i++)
			if (s < ccci_stock[i].base + ccci_stock[i].size && ccci_stock[i].base <= e) {
				line[strcspn(line, "\n")] = '\0';
				say("  modem: iomem over %s range: %s\n", ccci_stock[i].node, line);
			}
	}
	fclose(f);
}

static void modem_evidence(const char *root)
{
	unsigned char v2[64];
	ssize_t len;
	uint64_t base = 0;
	int err = 0, found, match, loaded;

	mroot = root;
	say("modem stage 1 (read only)\n");
	len = md_prop("chosen/ccci,modem_info_v2", v2, sizeof(v2));
	if (len >= 44) {
		base = (uint64_t)md_le32(v2 + 4) << 32 | md_le32(v2);
		err = (int)md_le32(v2 + 12);
		say("  modem: lk_info_v2 len %zd base %#llx size %#x err %d ver %d tags %d flag %#x ld_errno %d %d %d %d\n",
		    len, (unsigned long long)base, md_le32(v2 + 8), err, (int)md_le32(v2 + 16), (int)md_le32(v2 + 20),
		    md_le32(v2 + 24), (int)md_le32(v2 + 28), (int)md_le32(v2 + 32), (int)md_le32(v2 + 36), (int)md_le32(v2 + 40));
	} else {
		say("  modem: ccci,modem_info_v2 %s (len %zd)\n", len < 0 ? "absent" : "too short", len);
	}
	md_hex_prop("chosen/ccci,modem_info_v2");
	md_hex_prop("chosen/ccci,modem_info");
	md_hex_prop("chosen/atag,mdinfo");
	md_lk_options();
	match = md_carve_outs(&found);
	md_iomem();
	loaded = len >= 44 && base != 0;
	if (len < 44)
		say("modem: RESULT unknown: LK modem info missing\n");
	else if (!loaded && !found)
		say("modem: RESULT not loaded by LK (%s), no carve-outs: consistent\n",
		    err ? "load error" : "no image enabled");
	else if (!loaded)
		say("modem: RESULT WARN %d ccci carve-outs but LK reports no image\n", found);
	else if (match == 3 && found == 3 && base >= ccci_stock[0].base &&
		 base < ccci_stock[0].base + ccci_stock[0].size)
		say("modem: RESULT loaded by LK, carve-outs equal stock, lk_info inside share memory\n");
	else
		say("modem: RESULT FAIL loaded by LK but carve-outs %d/%d match stock: do not load CCCI\n",
		    match, found);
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
	if (!access(ANDROID_DIAG, F_OK)) {
		say("Android diagnostic boot: USB log, no read-only lock, no tests\n");
		children[1] = start(usb_log);
		sleep(2);	/* let the gadget bind before init takes over */
		chain(1);
		say("Android handover failed, restarting\n");
		reboot(RB_AUTOBOOT);
	}
	set_read_only();
	modem_evidence("");
	if (access(SHELL, X_OK))
		chain(0);
	report();
	if (!access("/chain.now", F_OK))
		chain(0);
	say("restarting\n");
	reboot(RB_AUTOBOOT);
	for (;;)
		pause();
}
