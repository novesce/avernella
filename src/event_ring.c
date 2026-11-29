// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * The worker's main loop on io_uring, with poll() semantics: one-shot
 * POLL_ADD requests on registered descriptors, re-armed after they fire,
 * and one wait per loop for completions or a timeout. The descriptors are
 * registered once (no fdget per request), and records such as signalfd's
 * are read into a registered buffer (no page pinning per request).
 *
 * The ring is created before the worker's seccomp filter, which refuses
 * io_uring_setup, so it is the only ring the worker can ever have. It is
 * restricted before it is enabled: only POLL_ADD, READ_FIXED and
 * ASYNC_CANCEL, each on a registered descriptor, and only file table
 * updates. Requests such as openat or connect, which seccomp could not
 * see, are refused by the ring itself.
 */
#include "event_ring.h"
#include <errno.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#if LINE_HAVE_LIBURING
#include <liburing.h>

#define RING_ENTRIES 16
#define RING_SLOTS 16
#define RECORD_SPACE 256
#define CANCEL_TAG (1ULL << 62)
/* User data: the slot in the low byte, its generation above. */
#define GENERATION_MASK ((CANCEL_TAG - 1) >> 8)

struct ring_slot {
	int fd;
	guint64 generation;
	gsize record;
	gboolean armed, read;
};

struct line_event_ring {
	struct io_uring ring;
	guint8 *buffer;
	struct ring_slot slots[RING_SLOTS];
};

static int ring_setup(struct io_uring *ring)
{
	struct io_uring_params params = {
		.flags = IORING_SETUP_R_DISABLED | IORING_SETUP_SUBMIT_ALL |
			 IORING_SETUP_COOP_TASKRUN | IORING_SETUP_SINGLE_ISSUER,
	};
	int err = io_uring_queue_init_params(RING_ENTRIES, ring, &params);

	if (err == -EINVAL) {
		/* Kernels before 6.0 lack the scheduling flags. */
		params = (struct io_uring_params){
			.flags = IORING_SETUP_R_DISABLED,
		};
		err = io_uring_queue_init_params(RING_ENTRIES, ring, &params);
	}
	if (err)
		return err;
	/* Waiting with a timeout must not need a TIMEOUT request. */
	if (!(params.features & IORING_FEAT_EXT_ARG)) {
		io_uring_queue_exit(ring);
		return -EOPNOTSUPP;
	}
	return 0;
}

static gboolean ring_lock_down(struct line_event_ring *r)
{
	struct io_uring_restriction rules[5] = {
		{ .opcode = IORING_RESTRICTION_REGISTER_OP,
		  .register_op = IORING_REGISTER_FILES_UPDATE },
		{ .opcode = IORING_RESTRICTION_SQE_OP,
		  .sqe_op = IORING_OP_POLL_ADD },
		{ .opcode = IORING_RESTRICTION_SQE_OP,
		  .sqe_op = IORING_OP_READ_FIXED },
		{ .opcode = IORING_RESTRICTION_SQE_OP,
		  .sqe_op = IORING_OP_ASYNC_CANCEL },
		{ .opcode = IORING_RESTRICTION_SQE_FLAGS_REQUIRED,
		  .sqe_flags = IOSQE_FIXED_FILE },
	};
	struct iovec buffer = { r->buffer, RING_SLOTS * RECORD_SPACE };
	int empty[RING_SLOTS];

	for (guint i = 0; i < RING_SLOTS; i++)
		empty[i] = -1;
	return !io_uring_register_files(&r->ring, empty, RING_SLOTS) &&
	       !io_uring_register_buffers(&r->ring, &buffer, 1) &&
	       !io_uring_register_restrictions(&r->ring, rules,
					       G_N_ELEMENTS(rules)) &&
	       !io_uring_enable_rings(&r->ring);
}

struct line_event_ring *line_event_ring_open(guint slots)
{
	struct line_event_ring *r;

	G_STATIC_ASSERT(RING_SLOTS * RECORD_SPACE == 4096);
	if (slots > RING_SLOTS ||
	    !g_strcmp0(g_getenv("LINE_DISABLE_IO_URING"), "1"))
		return NULL;
	r = g_new0(struct line_event_ring, 1);
	if (ring_setup(&r->ring)) {
		g_free(r);
		return NULL;
	}
	r->buffer = mmap(NULL, RING_SLOTS * RECORD_SPACE,
			 PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
			 -1, 0);
	if (r->buffer == MAP_FAILED || !ring_lock_down(r)) {
		if (r->buffer != MAP_FAILED)
			munmap(r->buffer, RING_SLOTS * RECORD_SPACE);
		io_uring_queue_exit(&r->ring);
		g_free(r);
		return NULL;
	}
	for (guint i = 0; i < RING_SLOTS; i++)
		r->slots[i].fd = -1;
	return r;
}

void line_event_ring_close(struct line_event_ring *r)
{
	if (!r)
		return;
	io_uring_queue_exit(&r->ring);
	explicit_bzero(r->buffer, RING_SLOTS * RECORD_SPACE);
	munmap(r->buffer, RING_SLOTS * RECORD_SPACE);
	g_free(r);
}

void line_event_ring_read_slot(struct line_event_ring *r, guint slot,
			       gsize record)
{
	if (r && slot < RING_SLOTS && record <= RECORD_SPACE) {
		r->slots[slot].read = TRUE;
		r->slots[slot].record = record;
	}
}

static guint64 tag(guint slot, guint64 generation)
{
	return (generation & GENERATION_MASK) << 8 | slot;
}

static struct io_uring_sqe *next_sqe(struct line_event_ring *r)
{
	struct io_uring_sqe *sqe = io_uring_get_sqe(&r->ring);

	if (!sqe && io_uring_submit(&r->ring) >= 0)
		sqe = io_uring_get_sqe(&r->ring);
	return sqe;
}

/* A slot whose descriptor changed: cancel its request, swap the file. */
static int replace_file(struct line_event_ring *r, guint slot, int fd)
{
	struct ring_slot *s = &r->slots[slot];

	if (s->armed) {
		struct io_uring_sqe *sqe = next_sqe(r);

		if (!sqe)
			return -EBUSY;
		io_uring_prep_cancel64(sqe, tag(slot, s->generation), 0);
		sqe->flags |= IOSQE_FIXED_FILE;
		io_uring_sqe_set_data64(sqe, CANCEL_TAG);
		s->armed = FALSE;
	}
	int ret = io_uring_register_files_update(&r->ring, slot, &fd, 1);

	if (ret != 1)
		return ret < 0 ? ret : -EIO;
	s->fd = fd;
	s->generation++;
	return 0;
}

static int arm(struct line_event_ring *r, guint slot, short events)
{
	struct ring_slot *s = &r->slots[slot];
	struct io_uring_sqe *sqe = next_sqe(r);

	if (!sqe)
		return -EBUSY;
	if (s->read)
		io_uring_prep_read_fixed(sqe, (int)slot,
					 r->buffer + slot * RECORD_SPACE,
					 (unsigned int)s->record, (__u64)-1, 0);
	else
		io_uring_prep_poll_add(sqe, (int)slot, (unsigned int)events);
	sqe->flags |= IOSQE_FIXED_FILE;
	io_uring_sqe_set_data64(sqe, tag(slot, s->generation));
	s->armed = TRUE;
	return 0;
}

static int collect(struct line_event_ring *r, struct pollfd *fds, guint count)
{
	struct io_uring_cqe *cqe;
	unsigned int head, seen = 0;

	io_uring_for_each_cqe(&r->ring, head, cqe) {
		guint64 data = io_uring_cqe_get_data64(cqe);
		guint slot = data & 0xff;

		seen++;
		if (data & CANCEL_TAG || slot >= count ||
		    data != tag(slot, r->slots[slot].generation))
			continue;
		r->slots[slot].armed = FALSE;
		if (cqe->res >= 0)
			fds[slot].revents |=
				r->slots[slot].read ? POLLIN : (short)cqe->res;
		else if (cqe->res != -ECANCELED)
			fds[slot].revents |= POLLERR;
	}
	io_uring_cq_advance(&r->ring, seen);
	int ready = 0;

	for (guint i = 0; i < count; i++)
		ready += fds[i].revents != 0;
	return ready;
}

int line_event_ring_wait(struct line_event_ring *r, struct pollfd *fds,
			 guint count, int timeout_ms)
{
	struct __kernel_timespec wait = {
		.tv_sec = timeout_ms / 1000,
		.tv_nsec = (long long)(timeout_ms % 1000) * 1000000,
	};
	struct io_uring_cqe *cqe;
	int ret;

	if (count > RING_SLOTS) {
		errno = EINVAL;
		return -1;
	}
	for (guint i = 0; i < count; i++) {
		fds[i].revents = 0;
		if (fds[i].fd != r->slots[i].fd) {
			ret = replace_file(r, i, fds[i].fd);
			if (ret) {
				errno = -ret;
				return -1;
			}
		}
		if (fds[i].fd >= 0 && fds[i].events && !r->slots[i].armed) {
			ret = arm(r, i, fds[i].events);
			if (ret) {
				errno = -ret;
				return -1;
			}
		}
	}
	ret = io_uring_submit_and_wait_timeout(
		&r->ring, &cqe, 1, timeout_ms >= 0 ? &wait : NULL, NULL);
	if (ret < 0 && ret != -ETIME) {
		errno = -ret;
		return -1;
	}
	return collect(r, fds, count);
}

#else

struct line_event_ring *line_event_ring_open(guint slots)
{
	(void)slots;
	return NULL;
}

void line_event_ring_close(struct line_event_ring *ring)
{
	(void)ring;
}

void line_event_ring_read_slot(struct line_event_ring *ring, guint slot,
			       gsize record)
{
	(void)ring;
	(void)slot;
	(void)record;
}

int line_event_ring_wait(struct line_event_ring *ring, struct pollfd *fds,
			 guint count, int timeout_ms)
{
	(void)ring;
	return poll(fds, count, timeout_ms);
}

#endif
