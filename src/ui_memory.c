// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Keeps the interface's resident set small while it waits. One thread,
 * line-memory, sleeps in epoll on:
 *
 * - a memory pressure stall (PSI) trigger, so caches go the moment the
 *   system runs short, before the kernel starts reclaiming on its own;
 * - a timerfd armed when the window is hidden or minimized, so after a
 *   while in the tray the process gives back what it can rebuild and pages
 *   out the rest;
 * - a timerfd armed when the renderer starts, so the GPU driver's shader
 *   compilers, used only while pipelines are built, leave memory;
 * - with LINE_DEBUG_MEMORY, a signalfd for SIGUSR2 reports.
 *
 * The thread never touches interface state. It posts an SDL event, and the
 * main thread frees caches.
 */
#include "line.h"
#include "ui_gpu.h"
#include "ui_memory.h"
#include "ui_private.h"
#include <errno.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

/* The window has to stay hidden this long before the process trims. */
#define HIDDEN_DELAY_S 15
/* Pipelines are built within this time after the renderer opens. */
#define WARM_DELAY_S 10

enum memory_source {
	SOURCE_STOP,
	SOURCE_SIGNAL,
	SOURCE_PRESSURE,
	SOURCE_HIDDEN,
	SOURCE_WARM,
	SOURCE_COUNT
};

static struct {
	Uint32 event;
	int epoll;
	int fds[SOURCE_COUNT];
	GThread *thread;
	gboolean hidden;
} mem = { .epoll = -1, .fds = { -1, -1, -1, -1, -1 } };

/* VK_VENDOR_ID values and PCI vendor IDs. */
#define VENDOR_AMD 0x1002u
#define VENDOR_INTEL 0x8086u
#define VENDOR_NVIDIA 0x10deu
#define VENDOR_MESA 0x10005u

static void post(enum memory_source source)
{
	SDL_Event e = { .type = mem.event };

	e.user.code = source;
	SDL_PushEvent(&e);
}

static gpointer watch(gpointer data)
{
	(void)data;
	for (;;) {
		struct epoll_event events[SOURCE_COUNT];
		int n = epoll_wait(mem.epoll, events, G_N_ELEMENTS(events), -1);

		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			return NULL;
		for (int i = 0; i < n; i++) {
			enum memory_source source = events[i].data.u32;
			int fd = mem.fds[source];
			guint64 ticks;

			switch (source) {
			case SOURCE_STOP:
				return NULL;
			case SOURCE_SIGNAL:
				/* Reading /proc/self is safe on any thread. */
				line_memory_signal_read(fd);
				break;
			case SOURCE_PRESSURE:
				if (events[i].events & EPOLLERR)
					epoll_ctl(mem.epoll, EPOLL_CTL_DEL, fd,
						  NULL);
				else
					post(source);
				break;
			default:
				if (read(fd, &ticks, sizeof(ticks)) ==
				    sizeof(ticks))
					post(source);
				break;
			}
		}
	}
}

static void add(enum memory_source source, int fd, guint32 events)
{
	struct epoll_event event = { .events = events, .data.u32 = source };

	if (fd < 0)
		return;
	if (epoll_ctl(mem.epoll, EPOLL_CTL_ADD, fd, &event)) {
		close(fd);
		return;
	}
	mem.fds[source] = fd;
}

void ui_memory_start(void)
{
	mem.event = SDL_RegisterEvents(1);
	if (mem.event == (Uint32)-1)
		return;
	mem.epoll = epoll_create1(EPOLL_CLOEXEC);
	if (mem.epoll < 0)
		return;
	add(SOURCE_STOP, eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), EPOLLIN);
	add(SOURCE_SIGNAL, line_memory_signal_fd(), EPOLLIN);
	add(SOURCE_PRESSURE, line_memory_pressure_open(), EPOLLPRI);
	add(SOURCE_HIDDEN, timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC),
	    EPOLLIN);
	add(SOURCE_WARM, timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC), EPOLLIN);
	if (mem.fds[SOURCE_STOP] < 0)
		return;
	mem.thread = line_thread_new("line-memory", watch, NULL,
				     LINE_STACK_SMALL, NULL);
}

void ui_memory_stop(void)
{
	guint64 one = 1;

	if (mem.thread &&
	    write(mem.fds[SOURCE_STOP], &one, sizeof(one)) == sizeof(one))
		g_thread_join(mem.thread);
	else if (mem.thread)
		g_thread_unref(mem.thread);
	mem.thread = NULL;
	for (int i = 0; i < SOURCE_COUNT; i++)
		if (mem.fds[i] >= 0)
			close(mem.fds[i]);
	if (mem.epoll >= 0)
		close(mem.epoll);
	mem.epoll = -1;
	for (int i = 0; i < SOURCE_COUNT; i++)
		mem.fds[i] = -1;
}

static void arm(enum memory_source source, int seconds)
{
	struct itimerspec when = { .it_value.tv_sec = seconds };

	if (mem.fds[source] >= 0)
		timerfd_settime(mem.fds[source], 0, &when, NULL);
}

void ui_memory_visibility(gboolean visible)
{
	if (mem.hidden == !visible)
		return;
	mem.hidden = !visible;
	arm(SOURCE_HIDDEN, visible ? 0 : HIDDEN_DELAY_S);
}

void ui_memory_renderer_ready(void)
{
	arm(SOURCE_WARM, WARM_DELAY_S);
}

/* The UI pages out its own data only into swap that lives in RAM. */
static unsigned int anon_pageout(void)
{
	return line_memory_swap_in_ram() ? LINE_PAGEOUT_ANON : 0;
}

/*
 * Libraries the GPU driver uses only while it builds pipelines: shader
 * compilers, and the Vulkan drivers of GPUs that the window did not pick
 * (the loader opens every installed driver to list devices).
 */
static void page_out_compilers(void)
{
	const char *names[16];
	guint n = 0;
	guint vendor = ui_gpu_device_vendor();

	if (!ui_gpu_active() || vendor == VENDOR_MESA)
		return;
	names[n++] = "libLLVM";
	names[n++] = "libnvidia-gpucomp";
	names[n++] = "libnvidia-glvkspirv";
	names[n++] = "libvulkan_lvp";
	if (vendor != VENDOR_AMD)
		names[n++] = "libvulkan_radeon";
	if (vendor != VENDOR_INTEL)
		names[n++] = "libvulkan_intel";
	if (vendor != VENDOR_NVIDIA) {
		names[n++] = "libvulkan_nouveau";
		names[n++] = "libGLX_nvidia";
		names[n++] = "libnvidia-";
	}
	names[n] = NULL;
	/* With their relocated data, which holds no message content. */
	line_memory_pageout(LINE_PAGEOUT_FILES | anon_pageout(), names);
	line_memory_report("warm");
}

/*
 * Frees what the interface can rebuild without the network: text layouts,
 * the backing image and the GPU's upload buffers. Hidden for a while, the
 * process also pages out the rest: its code, and its own data when swap
 * lives in RAM (zram), so no message text reaches a disk.
 */
static void release(gboolean hidden)
{
	ui_forget_labels();
	ui_forget_history();
	ui_draw_release_memory();
	/* Hidden and idle: the GPU device and driver go until it shows again. */
	if (hidden && !ui_media_holds_gpu())
		ui_gpu_suspend(ui.window);
	line_trim_memory();
	/* Under pressure, the worker's own trigger fires too. */
	if (hidden && ui.connected)
		ui_rpc("trim_memory", NULL, 0);
	if (hidden)
		line_memory_pageout(LINE_PAGEOUT_FILES | anon_pageout(), NULL);
	line_memory_report(hidden ? "hidden" : "pressure");
}

gboolean ui_memory_event(const SDL_Event *e)
{
	if (!mem.event || e->type != mem.event)
		return FALSE;
	switch (e->user.code) {
	case SOURCE_PRESSURE:
		if (line_memory_pressure_due())
			release(FALSE);
		break;
	case SOURCE_HIDDEN:
		if (mem.hidden)
			release(TRUE);
		break;
	case SOURCE_WARM:
		page_out_compilers();
		break;
	default:
		break;
	}
	return TRUE;
}

/*
 * Before a wait with nothing scheduled: free heap pages a burst of work
 * left behind, at most every few seconds.
 */
void ui_memory_idle(void)
{
	static gint64 last;
	gint64 now = g_get_monotonic_time();

	if (now - last < 3 * G_USEC_PER_SEC)
		return;
	last = now;
	line_trim_memory();
}
