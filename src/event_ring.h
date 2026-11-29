/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LINE_EVENT_RING_H
#define LINE_EVENT_RING_H

#include <glib.h>
#include <poll.h>

/*
 * The worker's main loop on io_uring. Slot i of the ring watches fds[i] of
 * the caller's pollfd array. The ring is created before the sandbox and
 * locked down at once: it accepts only POLL_ADD, READ_FIXED and
 * ASYNC_CANCEL on its own registered descriptors, and only file table
 * updates afterwards.
 */
struct line_event_ring;

/* NULL when the kernel, a filter or LINE_DISABLE_IO_URING=1 refuses it. */
struct line_event_ring *line_event_ring_open(guint slots);
void line_event_ring_close(struct line_event_ring *ring);
/* Slot is read with READ_FIXED instead of polled (signalfd records). */
void line_event_ring_read_slot(struct line_event_ring *ring, guint slot,
			       gsize record);
/*
 * Like poll(): fills revents, returns the number of slots with events,
 * 0 on timeout, or -1 with errno. A read slot reports POLLIN once its
 * record has been consumed.
 */
int line_event_ring_wait(struct line_event_ring *ring, struct pollfd *fds,
			 guint count, int timeout_ms);

#endif
