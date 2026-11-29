// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Keeping the resident set small: glibc malloc tuning before main(),
 * trimming, page-out of cold mappings with process_madvise(), pressure
 * stall (PSI) triggers, page-granular buffers, and the LINE_DEBUG_MEMORY
 * reports. Every kernel feature here is advisory: a kernel or seccomp
 * filter that refuses one leaves the previous behaviour.
 */
#include "line.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <malloc.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/signalfd.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#ifndef MADV_PAGEOUT
#define MADV_PAGEOUT 21
#endif
#ifndef MADV_FREE
#define MADV_FREE 8
#endif

/* Allocations from this size up come from mmap() and return on free(). */
#define LINE_MMAP_THRESHOLD (16 * 1024)

static const char *report_role = "process";
static int report_level;

/*
 * Runs before main(), so the first allocations of the program already use
 * these settings. One arena: glibc otherwise gives each thread that meets
 * contention its own arena of up to 64 MiB, whose free pages stay resident.
 * Blocks of 16 KiB and more come from mmap(), so free() gives them back to
 * the kernel at once, and realloc() of one moves pages with mremap()
 * instead of copying them. The heap top is trimmed past 16 KiB and grows
 * without padding. LINE_MALLOC=default keeps glibc's own settings.
 */
__attribute__((constructor)) static void tame_malloc(void)
{
	const char *mode = getenv("LINE_MALLOC");

	if (mode && !strcmp(mode, "default"))
		return;
	mallopt(M_ARENA_MAX, 1);
	mallopt(M_MMAP_THRESHOLD, LINE_MMAP_THRESHOLD);
	mallopt(M_TRIM_THRESHOLD, LINE_MMAP_THRESHOLD);
	mallopt(M_TOP_PAD, 0);
}

/*
 * malloc_trim(0) also returns free pages inside the heap (MADV_DONTNEED),
 * not only at its top. Call it when a burst of work ends and before idling.
 */
void line_trim_memory(void)
{
	malloc_trim(0);
}

/* Page-granular buffers, for large buffers whose size changes. */
static size_t page_round(size_t size)
{
	size_t page = (size_t)sysconf(_SC_PAGESIZE);

	return size > SIZE_MAX - page ? 0 : (size + page - 1) & ~(page - 1);
}

void *line_vm_alloc(size_t size)
{
	size_t length = page_round(size);
	void *p;

	if (!length)
		return NULL;
	p = mmap(NULL, length, PROT_READ | PROT_WRITE,
		 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	return p == MAP_FAILED ? NULL : p;
}

/*
 * The kernel moves the page table entries, so growing a buffer never holds
 * two copies of it. Returns NULL and leaves the buffer as it was on failure.
 */
void *line_vm_resize(void *p, size_t old_size, size_t size)
{
	size_t from = page_round(old_size), to = page_round(size);
	void *moved;

	if (!p)
		return line_vm_alloc(size);
	if (!to)
		return NULL;
	if (from == to)
		return p;
	moved = mremap(p, from, to, MREMAP_MAYMOVE);
	return moved == MAP_FAILED ? NULL : moved;
}

void line_vm_free(void *p, size_t size)
{
	if (p && size)
		munmap(p, page_round(size));
}

/* Drops the pages now; the range reads back as zeroes. */
void line_vm_discard(void *p, size_t size)
{
	if (p && size)
		madvise(p, page_round(size), MADV_DONTNEED);
}

/*
 * The kernel may take the pages back when it needs memory; until then they
 * keep their contents. Only for buffers whose contents are not needed again.
 */
void line_vm_lazy_free(void *p, size_t size)
{
	if (p && size && madvise(p, page_round(size), MADV_FREE))
		madvise(p, page_round(size), MADV_DONTNEED);
}

/*
 * Lets Kernel Samepage Merging share identical pages, when the system runs
 * it (/sys/kernel/mm/ksm/run). Only for the UI's pictures: merging lets
 * another process time writes to find out what a page holds, so the worker,
 * which holds the keys, never asks for it.
 */
void line_vm_mergeable(void *p, size_t size)
{
	size_t page = (size_t)sysconf(_SC_PAGESIZE);
	guintptr start = ((guintptr)p + page - 1) & ~(guintptr)(page - 1);
	guintptr end = ((guintptr)p + size) & ~(guintptr)(page - 1);

	if (p && end > start)
		madvise((void *)start, end - start, MADV_MERGEABLE);
}

/*
 * Swap that lives in RAM (zram) never writes a paged-out page to a disk.
 * Only then may the UI page out its anonymous memory, which holds message
 * text and pictures.
 */
gboolean line_memory_swap_in_ram(void)
{
	char text[2048];
	gboolean any = FALSE;
	FILE *swaps = fopen("/proc/swaps", "re");

	if (!swaps)
		return FALSE;
	if (!fgets(text, sizeof(text), swaps)) {
		fclose(swaps);
		return FALSE;
	}
	while (fgets(text, sizeof(text), swaps)) {
		if (!g_str_has_prefix(text, "/dev/zram")) {
			fclose(swaps);
			return FALSE;
		}
		any = TRUE;
	}
	fclose(swaps);
	return any;
}

struct pageout {
	int pidfd;
	struct iovec ranges[UIO_MAXIOV];
	unsigned int count;
	size_t bytes;
};

static void pageout_flush(struct pageout *p)
{
	unsigned int done = 0;

	if (!p->count)
		return;
	if (p->pidfd >= 0) {
		/* One call for up to 1024 ranges. It stops at the first range it
		 * refuses, such as one unmapped meanwhile.
		 */
		ssize_t n = syscall(SYS_process_madvise, p->pidfd, p->ranges,
				    p->count, MADV_PAGEOUT, 0);

		for (size_t left = n > 0 ? (size_t)n : 0;
		     done < p->count && left >= p->ranges[done].iov_len; done++)
			left -= p->ranges[done].iov_len;
		if (n < 0 && (errno == ENOSYS || errno == EPERM)) {
			close(p->pidfd);
			p->pidfd = -1;
		}
	}
	for (unsigned int i = done; i < p->count; i++)
		madvise(p->ranges[i].iov_base, p->ranges[i].iov_len,
			MADV_PAGEOUT);
	for (unsigned int i = 0; i < p->count; i++)
		p->bytes += p->ranges[i].iov_len;
	p->count = 0;
}

static gboolean wanted_mapping(const char *perms, unsigned long inode,
			       const char *path, unsigned int what,
			       const char *const *names)
{
	/* Private, readable and not the main thread's stack. */
	if (perms[0] != 'r' || perms[3] != 'p' || !strcmp(path, "[stack]"))
		return FALSE;
	if (!inode) {
		/* Anonymous memory and the heap; not [vdso], [vvar] etc. */
		if (*path && strcmp(path, "[heap]"))
			return FALSE;
		return (what & LINE_PAGEOUT_ANON) && !names;
	}
	/* Device memory (GPU drivers) refuses page-out; shmem is shared. */
	if (*path != '/' || g_str_has_prefix(path, "/dev/") ||
	    g_str_has_prefix(path, "/memfd:") || strstr(path, " (deleted)"))
		return FALSE;
	/* Pages written in a private file mapping are anonymous. */
	if (!(what & LINE_PAGEOUT_FILES) ||
	    (perms[1] == 'w' && !(what & LINE_PAGEOUT_ANON)))
		return FALSE;
	if (!names)
		return TRUE;
	const char *base = strrchr(path, '/') + 1;

	for (; *names; names++)
		if (g_str_has_prefix(base, *names))
			return TRUE;
	return FALSE;
}

/*
 * Asks the kernel to reclaim this process's pages now (MADV_PAGEOUT): file
 * pages go back to the page cache or are dropped, and with
 * LINE_PAGEOUT_ANON, anonymous pages are compressed into swap. The kernel
 * leaves pages that another process also maps, and a page used again comes
 * back on its next access. With names (prefixes of library file names,
 * NULL-terminated), only those files are paged out. Returns the bytes of
 * mappings it advised.
 */
size_t line_memory_pageout(unsigned int what, const char *const *names)
{
	struct pageout *p = g_new0(struct pageout, 1);
	FILE *maps = fopen("/proc/self/maps", "re");
	char text[PATH_MAX + 128];
	size_t bytes;

	if (!maps) {
		g_free(p);
		return 0;
	}
	p->pidfd = (int)syscall(SYS_pidfd_open, getpid(), 0);
	while (fgets(text, sizeof(text), maps)) {
		unsigned long start, end, inode;
		char perms[8];
		int field = 0;

		if (sscanf(text, "%lx-%lx %7s %*s %*s %lu %n", &start, &end,
			   perms, &inode, &field) != 4)
			continue;
		char *path = g_strchomp(text + field);

		if (end <= start ||
		    !wanted_mapping(perms, inode, path, what, names))
			continue;
		p->ranges[p->count++] = (struct iovec){
			.iov_base = (void *)start,
			.iov_len = end - start,
		};
		if (p->count == G_N_ELEMENTS(p->ranges))
			pageout_flush(p);
	}
	fclose(maps);
	pageout_flush(p);
	if (p->pidfd >= 0)
		close(p->pidfd);
	bytes = p->bytes;
	g_free(p);
	return bytes;
}

/*
 * A pressure stall trigger: the descriptor reports POLLPRI when tasks wait
 * on memory (reclaim, compaction, swap-in, refaults) for 200 ms within
 * 2 s, anywhere on the system. Unprivileged triggers need Linux 6.5 and a
 * window of whole 2 s units. Returns -1 when the kernel has no PSI or
 * refuses the trigger.
 */
int line_memory_pressure_open(void)
{
	static const char trigger[] = "some 200000 2000000";
	int fd;

	if (!g_strcmp0(g_getenv("LINE_DISABLE_MEMORY_PRESSURE"), "1"))
		return -1;
	fd = open("/proc/pressure/memory", O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return -1;
	if (write(fd, trigger, sizeof(trigger)) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

/*
 * Acts at most every 30 s, however often the trigger fires, and not while
 * the process itself starts: compaction for its first large allocations
 * stalls too.
 */
gboolean line_memory_pressure_due(void)
{
	static gint64 first, last;
	gint64 now = g_get_monotonic_time();

	if (!first)
		first = now;
	if (now - first < 15 * G_USEC_PER_SEC ||
	    (last && now - last < 30 * G_USEC_PER_SEC))
		return FALSE;
	last = now;
	return TRUE;
}

/*
 * Threads with a bounded stack. glibc gives every thread an 8 MiB stack
 * mapping (RLIMIT_STACK) and caches up to 40 MiB of them after threads
 * exit; only touched pages are resident, but a deep call leaves its pages
 * behind for the thread's life. The sizes below leave several times the
 * depth each kind of thread was measured to reach.
 */
struct thread_start {
	char name[16];
	GThreadFunc func;
	gpointer data;
};

static gpointer thread_start(gpointer p)
{
	struct thread_start start = *(struct thread_start *)p;

	g_free(p);
	prctl(PR_SET_NAME, start.name, 0, 0, 0);
	return start.func(start.data);
}

GThread *line_thread_new(const char *name, GThreadFunc func, gpointer data,
			 gsize stack, GError **error)
{
	struct thread_start *start = g_new(struct thread_start, 1);
	GThread *thread;

	g_strlcpy(start->name, name, sizeof(start->name));
	start->func = func;
	start->data = data;
	/* The only GLib call that takes a stack size for a joinable thread. */
	G_GNUC_BEGIN_IGNORE_DEPRECATIONS
	thread = g_thread_create_full(thread_start, start, stack, TRUE, FALSE,
				      G_THREAD_PRIORITY_NORMAL, NULL);
	G_GNUC_END_IGNORE_DEPRECATIONS
	if (thread)
		return thread;
	/* A libc that wants more room for thread-local storage. */
	g_free(start);
	if (!error)
		return g_thread_new(name, func, data);
	return g_thread_try_new(name, func, data, error);
}

/* LINE_DEBUG_MEMORY reports. */
struct rollup_field {
	const char *key;
	const char *label;
};

static const struct rollup_field rollup_fields[] = {
	{ "Rss:", "rss" },
	{ "Pss:", "pss" },
	{ "Pss_Anon:", "pss_anon" },
	{ "Pss_File:", "pss_file" },
	{ "Pss_Shmem:", "pss_shmem" },
	{ "Private_Dirty:", "private_dirty" },
	{ "AnonHugePages:", "anon_huge" },
	{ "Swap:", "swap" },
	{ "SwapPss:", "swap_pss" },
};

static gboolean read_proc(const char *path, char *buffer, size_t size)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	size_t used = 0;

	if (fd < 0)
		return FALSE;
	while (used + 1 < size) {
		ssize_t n = read(fd, buffer + used, size - used - 1);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		used += (size_t)n;
	}
	close(fd);
	buffer[used] = 0;
	return used > 0;
}

static guint64 rollup_value(const char *text, const char *key)
{
	const char *at = strstr(text, key);

	return at ? g_ascii_strtoull(at + strlen(key), NULL, 10) : 0;
}

void line_memory_report(const char *why)
{
	guint64 values[G_N_ELEMENTS(rollup_fields)];
	char text[4096], line[512];
	int used;

	if (!report_level ||
	    !read_proc("/proc/self/smaps_rollup", text, sizeof(text)))
		return;
	for (size_t i = 0; i < G_N_ELEMENTS(rollup_fields); i++)
		values[i] = rollup_value(text, rollup_fields[i].key);
	used = g_snprintf(line, sizeof(line), "line-memory %s pid=%d %s",
			  report_role, (int)getpid(), why ? why : "report");
	for (size_t i = 0;
	     i < G_N_ELEMENTS(rollup_fields) && used < (int)sizeof(line); i++)
		used += g_snprintf(line + used, sizeof(line) - used,
				   " %s=%" G_GUINT64_FORMAT,
				   rollup_fields[i].label, values[i]);
	if (used < (int)sizeof(line) &&
	    read_proc("/proc/self/status", text, sizeof(text)))
		g_snprintf(line + used, sizeof(line) - used,
			   " threads=%" G_GUINT64_FORMAT,
			   rollup_value(text, "Threads:"));
	g_printerr("%s\n", line);
}

/*
 * LINE_DEBUG_MEMORY=2 also sums /proc/self/smaps by mapping name, so the
 * largest users stand out: [heap], each library, anonymous mappings by
 * size class and the GPU driver's device mappings.
 */
struct mapping_sum {
	guint64 rss, pss, anon, count;
};

static struct mapping_sum *mapping_for(GHashTable *sums, const char *text,
				       int field, const char *perms,
				       unsigned long size)
{
	g_autofree char *key = g_strchomp(g_strdup(text + field));
	struct mapping_sum *sum;

	if (!*key) {
		g_free(key);
		key = g_strdup_printf("[anon %s %s]", perms,
				      size >= 8 << 20 ? ">=8M" :
				      size >= 1 << 20 ? ">=1M" :
							"<1M");
	}
	sum = g_hash_table_lookup(sums, key);
	if (!sum) {
		sum = g_new0(struct mapping_sum, 1);
		g_hash_table_insert(sums, g_steal_pointer(&key), sum);
	}
	sum->count++;
	return sum;
}

static void print_largest(GHashTable *sums)
{
	g_autoptr(GPtrArray) rows = g_hash_table_get_keys_as_ptr_array(sums);

	for (guint shown = 0; shown < 30 && rows->len; shown++) {
		guint best = 0;
		guint64 most = 0;

		for (guint i = 0; i < rows->len; i++) {
			struct mapping_sum *sum =
				g_hash_table_lookup(sums, rows->pdata[i]);

			if (sum->pss >= most) {
				most = sum->pss;
				best = i;
			}
		}
		struct mapping_sum *sum =
			g_hash_table_lookup(sums, rows->pdata[best]);

		g_printerr("line-memory %s   pss=%-7" G_GUINT64_FORMAT
			   " rss=%-7" G_GUINT64_FORMAT
			   " anon=%-7" G_GUINT64_FORMAT
			   " maps=%-4" G_GUINT64_FORMAT " %s\n",
			   report_role, sum->pss, sum->rss, sum->anon,
			   sum->count, (char *)rows->pdata[best]);
		g_ptr_array_remove_index_fast(rows, best);
	}
}

static void sum_mappings(void)
{
	g_autoptr(GHashTable) sums =
		g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	FILE *smaps = fopen("/proc/self/smaps", "re");
	struct mapping_sum *current = NULL;
	char text[PATH_MAX + 128];

	if (!smaps)
		return;
	while (fgets(text, sizeof(text), smaps)) {
		unsigned long start, end;
		char perms[8];
		int field = 0;

		if (sscanf(text, "%lx-%lx %7s %*s %*s %*s %n", &start, &end,
			   perms, &field) == 3) {
			current = mapping_for(sums, text, field, perms,
					      end - start);
		} else if (!current) {
			continue;
		} else if (g_str_has_prefix(text, "Rss:")) {
			current->rss += g_ascii_strtoull(text + 4, NULL, 10);
		} else if (g_str_has_prefix(text, "Pss:")) {
			current->pss += g_ascii_strtoull(text + 4, NULL, 10);
		} else if (g_str_has_prefix(text, "Anonymous:")) {
			current->anon += g_ascii_strtoull(text + 10, NULL, 10);
		}
	}
	fclose(smaps);
	print_largest(sums);
}

/*
 * Call before any thread starts. With LINE_DEBUG_MEMORY set, SIGUSR2 stays
 * blocked in every thread, and the process's event loop reads it from
 * line_memory_signal_fd(): `kill -USR2` then reports any process, including
 * the worker, which other processes may not inspect.
 */
void line_memory_debug_start(const char *role)
{
	const char *level = g_getenv("LINE_DEBUG_MEMORY");
	sigset_t wanted;

	report_role = role;
	report_level = level ? atoi(level) : 0;
	if (report_level <= 0) {
		report_level = 0;
		return;
	}
	sigemptyset(&wanted);
	sigaddset(&wanted, SIGUSR2);
	pthread_sigmask(SIG_BLOCK, &wanted, NULL);
	line_memory_report("start");
}

int line_memory_signal_fd(void)
{
	sigset_t wanted;

	if (!report_level)
		return -1;
	sigemptyset(&wanted);
	sigaddset(&wanted, SIGUSR2);
	/* Blocking: io_uring would answer a non-blocking read with EAGAIN. */
	return signalfd(-1, &wanted, SFD_CLOEXEC);
}

/* After the descriptor polled readable: reads the signal and reports. */
void line_memory_signal_read(int fd)
{
	struct signalfd_siginfo info;

	if (read(fd, &info, sizeof(info)) == sizeof(info))
		line_memory_signal_report();
}

void line_memory_signal_report(void)
{
	line_memory_report("signal");
	if (report_level > 1)
		sum_mappings();
}
