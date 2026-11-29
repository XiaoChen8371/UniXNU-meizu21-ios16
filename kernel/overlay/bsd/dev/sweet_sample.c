/*
 * SWEET process sampler: where is a daemon stuck?
 *
 * The phone has no debugger and daemons log nowhere readable. Every
 * interval a kernel thread prints, for each process named in boot-arg
 * sweetsample (comma separated, default "SpringBoard,backboardd"; "-" = off)
 * and for each of its threads, the user pc/lr/sp and a frame-pointer
 * backtrace as "SMP name[pid] tN pc ... lr ... bt ..." (header line with the
 * shared region slide and the main binary's mach header, to symbolicate
 * with tools/sweet-crash.py). A thread blocked in a syscall shows the
 * syscall stub in pc and its caller in lr/bt.
 *
 * First sample 90 s after start, then every 120 s, 40 samples at most.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/proc_internal.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <kern/locks.h>
#include <mach/thread_act.h>
#include <pexpert/pexpert.h>
/* BSD uses these osfmk counters via declarations, as vm/vm_unix.c does. */
extern unsigned int vm_page_free_count, vm_page_active_count;
extern unsigned int vm_page_inactive_count, vm_page_wire_count;

extern task_t proc_task(proc_t);
extern int hz;
extern void sweet_sample_start(void);

static char sweet_sample_names[128];
#include "Meizu21SampleCache.h"
static LCK_GRP_DECLARE(meizu21_sample_group, "meizu21-samples");
static LCK_MTX_DECLARE(meizu21_sample_lock, &meizu21_sample_group);
static struct Meizu21SampleCache meizu21_samples;
static unsigned meizu21_sample_sequence;

// Dedicated bounded storage survives the final GPU telemetry dump. No stack
// reads, allocations or device IO occur while this lock is held.
void meizu21_sample_record(const char *text, unsigned bytes);
unsigned meizu21_sample_snapshot(char *out, unsigned capacity);
void
meizu21_sample_record(const char *text, unsigned bytes)
{
	lck_mtx_lock(&meizu21_sample_lock);
	meizu21SampleAppend(&meizu21_samples, text, bytes);
	lck_mtx_unlock(&meizu21_sample_lock);
}
unsigned
meizu21_sample_snapshot(char *out, unsigned capacity)
{
	lck_mtx_lock(&meizu21_sample_lock);
	unsigned used = meizu21SampleCopy(&meizu21_samples, out, capacity);
	lck_mtx_unlock(&meizu21_sample_lock);
	return used;
}
static void
meizu21_sample_begin(void)
{
	char line[64];
	lck_mtx_lock(&meizu21_sample_lock);
	meizu21SampleBegin(&meizu21_samples);
	int size = snprintf(line, sizeof(line), "SMP CACHE capture=%u\n", ++meizu21_sample_sequence);
	if (size > 0 && (unsigned)size < sizeof(line)) meizu21SampleAppend(&meizu21_samples, line, (unsigned)size);
	lck_mtx_unlock(&meizu21_sample_lock);
}

static bool
sweet_sample_wanted(const char *name)
{
	size_t n = strlen(name);
	for (const char *t = sweet_sample_names; *t;) {
		const char *end = strchr(t, ',');
		size_t tl = end ? (size_t)(end - t) : strlen(t);
		if (tl == n && n > 0 && strncmp(t, name, n) == 0) {
			return true;
		}
		if (!end) {
			break;
		}
		t = end + 1;
	}
	return false;
}

extern void sweet_sample_task(const char *name, int pid, task_t task);  /* osfmk/kern/exception.c */
/* D224: the processes that used the most CPU time so far (raw get_task_cpu_time units); two consecutive samples give the rate */
extern uint64_t get_task_cpu_time(task_t);
struct sweet_cpu_entry { uint64_t cpu; int pid; char name[20]; };
static struct sweet_cpu_entry sweet_cpu_best[8];
static int
sweet_cpu_proc(proc_t p, __unused void *arg)
{
	task_t task = proc_task(p);
	if (task == TASK_NULL) {
		return PROC_RETURNED;
	}
	uint64_t c = get_task_cpu_time(task);
	for (int i = 0; i < 8; i++) {
		if (c > sweet_cpu_best[i].cpu) {
			for (int j = 7; j > i; j--) {
				sweet_cpu_best[j] = sweet_cpu_best[j - 1];
			}
			sweet_cpu_best[i].cpu = c;
			sweet_cpu_best[i].pid = proc_pid(p);
			proc_name(proc_pid(p), sweet_cpu_best[i].name, sizeof(sweet_cpu_best[i].name));
			break;
		}
	}
	return PROC_RETURNED;
}
static void
sweet_cpu_top(void)
{
	bzero(sweet_cpu_best, sizeof(sweet_cpu_best));
	proc_iterate(PROC_ALLPROCLIST, sweet_cpu_proc, NULL, NULL, NULL);
	for (int i = 0; i < 8; i++) {
		if (sweet_cpu_best[i].cpu) {
			printf("SMP CPU %s[%d] %llu\n", sweet_cpu_best[i].name, sweet_cpu_best[i].pid, sweet_cpu_best[i].cpu);
		}
	}
}


static int
sweet_sample_proc(proc_t p, __unused void *arg)
{
	char name[32];
	proc_name(proc_pid(p), name, sizeof(name));
	if (sweet_sample_wanted(name)) {
		task_t task = proc_task(p);
		if (task != TASK_NULL) {
			task_reference(task);
			meizu21_sample_begin();
			printf("SMP BEGIN %s[%d]\n", name, proc_pid(p));
			sweet_sample_task(name, proc_pid(p), task);
			task_deallocate(task);
		}
	}
	return PROC_RETURNED;
}

#if defined(ARM64_BOARD_CONFIG_SWEET)
extern void meizu21_ufs_checkpoint(const char *, unsigned);
extern void meizu21_framebuffer_counts(uint64_t *, uint64_t *);
extern void meizu21_framebuffer_report(void);
extern void meizu21_location_ipc_report(void);
extern void meizu21_location_exit_report(void);
extern void meizu21_smp_report(void);
extern void meizu21_touch_report(void);
extern void meizu21_touch_driver_report(void);
extern bool gIOPlatformUUIDAndSerialDone;
static int
meizu21_list_proc(proc_t p, void *arg)
{
	char name[32];
	proc_name(proc_pid(p), name, sizeof(name));
	if (arg != NULL || sweet_sample_wanted(name) || proc_pid(p) == 1)
		printf("MEIZU21 PROC: %s[%d]\n", name, proc_pid(p));
	return PROC_RETURNED;
}
#endif

static void
sweet_sample_thread(__unused void *arg, __unused wait_result_t wr)
{
	static int chan;
#if defined(ARM64_BOARD_CONFIG_SWEET)
	int trial = 0;
	PE_parse_boot_argn("meizu21_userland_trial", &trial, sizeof(trial));
	if (trial == 1) {
		int requested_samples = 180;
		PE_parse_boot_argn("meizu21_trial_samples", &requested_samples, sizeof(requested_samples));
		if (requested_samples < 12 || requested_samples > 720)
			requested_samples = 180;
		unsigned total_samples = (unsigned)requested_samples;
		if (!PE_parse_boot_argn("sweetsample", sweet_sample_names, sizeof(sweet_sample_names)))
			strlcpy(sweet_sample_names, "SpringBoard,backboardd", sizeof(sweet_sample_names));
		for (unsigned i = 1; i <= total_samples; i++) {
			(void)tsleep(&chan, PZERO, "meizu21usr", 5 * hz);
			printf("MEIZU21 USERLAND: process inventory sample %u/%u\n", i, total_samples);
			proc_iterate(PROC_ALLPROCLIST, meizu21_list_proc, i == 1 ? (void *)1 : NULL, NULL, NULL);
			printf("MEIZU21 VM: free=%u active=%u inactive=%u wired=%u page_bytes=%lu\n",
			    vm_page_free_count, vm_page_active_count, vm_page_inactive_count,
			    vm_page_wire_count, (unsigned long)PAGE_SIZE);
			uint64_t swaps = 0, presents = 0;
			meizu21_framebuffer_counts(&swaps, &presents);
			printf("MEIZU21 DISPLAY: swaps=%llu presents=%llu\n", swaps, presents);
			meizu21_framebuffer_report();
			printf("MEIZU21 ID: platform UUID published=%u\n", gIOPlatformUUIDAndSerialDone);
			if ((i % 4) == 0) {
				meizu21_location_ipc_report();
				meizu21_location_exit_report();
				meizu21_smp_report();
				meizu21_touch_report();meizu21_touch_driver_report();
				meizu21_ufs_checkpoint("before userland stack sampling", 0);
				proc_iterate(PROC_ALLPROCLIST, sweet_sample_proc, NULL, NULL, NULL);
			}
			char stage[96];
			snprintf(stage, sizeof(stage), "userland process inventory sample %u/%u", i, total_samples);
			meizu21_ufs_checkpoint(stage, i == total_samples ? 7 : 0);
		}
		thread_terminate(current_thread());
		return;
	}
#endif
	if (!PE_parse_boot_argn("sweetsample", sweet_sample_names, sizeof(sweet_sample_names))) {
		/* D224: also the Settings app, the Wi-Fi daemon, configd and mDNSResponder: the Wi-Fi detail page freezes and the main threads of
		 * SpringBoard and backboardd were idle in mach_msg while a big-core domain stayed at 75-80 % load */
		strlcpy(sweet_sample_names, "SpringBoard,backboardd,Preferences,wifid,configd,mDNSResponder,MobileSafari", sizeof(sweet_sample_names));
	}
	if (sweet_sample_names[0] == '-') {
		thread_terminate(current_thread());
		return;
	}
	/* Cover the short interactive trial while preserving bounded snapshots. */
	(void)tsleep(&chan, PZERO, "sweetsmp", 60 * hz);
	/* D400: the CPU ranking goes on for the whole boot (every 60 s after the first 60 samples) so that standby heat can be read; stacks stay bounded. */
	for (unsigned i = 0;; i++) {
		printf("SMP --- D400 sample %u\n", i);
		sweet_cpu_top();
		if (i < 60) {
			proc_iterate(PROC_ALLPROCLIST, sweet_sample_proc, NULL, NULL, NULL);
		}
		(void)tsleep(&chan, PZERO, "sweetsmp", (i < 60 ? 15 : 60) * hz);
	}
	thread_terminate(current_thread());
}

void
sweet_sample_start(void)
{
	thread_t thread;
	if (kernel_thread_start(sweet_sample_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
