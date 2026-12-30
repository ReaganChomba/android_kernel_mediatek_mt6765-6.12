// SPDX-License-Identifier: GPL-2.0-only
/*
 * X652: measure the real CPU clock of one CPU, read-only.
 *
 * Pins itself to the CPU given, spins for about one second and divides the PMU
 * cycle count (perf_event_open, PERF_COUNT_HW_CPU_CYCLES, this task only) by the
 * CLOCK_MONOTONIC time it ran. Changes no register, no sysfs file. Used to prove
 * what CKDIV1 code 0 (left by LK) divides by before x652-cpufreq "enable" is used:
 * with /1 expect about 1500 MHz on cpu0-3 and 800 MHz on cpu4-7 (run-30 registers).
 *
 * Build (static, NDK): aarch64-linux-android30-clang -O2 -static -o x652_cpuclk x652_cpuclk.c
 * Host syntax check:   gcc -Wall -Wextra -O2 -o /tmp/x652_cpuclk tools/x652_cpuclk.c
 * Run:                 ./x652_cpuclk 0; ./x652_cpuclk 4
 */
#define _GNU_SOURCE
#include <linux/perf_event.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
	struct perf_event_attr a;
	volatile uint64_t spin = 0;
	uint64_t cycles = 0;
	cpu_set_t set;
	double t0, t1;
	int cpu, fd, round;

	if (argc != 2) {
		fprintf(stderr, "usage: %s <cpu>\n", argv[0]);
		return 2;
	}
	cpu = atoi(argv[1]);
	CPU_ZERO(&set);
	CPU_SET(cpu, &set);
	if (sched_setaffinity(0, sizeof(set), &set)) {
		perror("sched_setaffinity");
		return 1;
	}
	memset(&a, 0, sizeof(a));
	a.size = sizeof(a);
	a.type = PERF_TYPE_HARDWARE;
	a.config = PERF_COUNT_HW_CPU_CYCLES;
	a.disabled = 1;
	a.exclude_kernel = 1;
	a.exclude_hv = 1;
	fd = syscall(__NR_perf_event_open, &a, 0, -1, -1, 0);
	if (fd < 0) {
		perror("perf_event_open (no PMU driver or perf_event_paranoid; run as root)");
		return 1;
	}
	for (round = 0; round < 3; round++) {
		ioctl(fd, PERF_EVENT_IOC_RESET, 0);
		t0 = now();
		ioctl(fd, PERF_EVENT_IOC_ENABLE, 0);
		do {
			for (int i = 0; i < 100000; i++)
				spin++;
		} while (now() - t0 < 1.0);
		ioctl(fd, PERF_EVENT_IOC_DISABLE, 0);
		t1 = now();
		if (read(fd, &cycles, sizeof(cycles)) != sizeof(cycles)) {
			perror("read");
			return 1;
		}
		/* user-only count: a few % low if the CPU took interrupts; take the highest */
		printf("cpu%d round %d: %.1f MHz (%llu cycles in %.3f s, on cpu%d)\n", cpu, round,
		       cycles / (t1 - t0) / 1e6, (unsigned long long)cycles, t1 - t0, sched_getcpu());
	}
	return 0;
}
