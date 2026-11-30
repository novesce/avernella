// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * The worker's io_uring event loop must behave like poll(): level-triggered
 * readiness, timeouts, descriptors that change between waits, and signalfd
 * records read into the registered buffer. The ring must also refuse every
 * request outside its allowlist. Built without liburing, there is no ring
 * and waiting is poll(): the readiness checks still run against that.
 */
#include "../src/event_ring.c"
#include <signal.h>
#include <sys/eventfd.h>
#include <sys/signalfd.h>

#ifndef LINE_HAVE_LIBURING
#define LINE_HAVE_LIBURING 0
#endif

static struct line_event_ring *open_or_skip(void)
{
	struct line_event_ring *ring = line_event_ring_open(4);

	if (!ring && LINE_HAVE_LIBURING)
		g_test_skip("io_uring is not available here");
	return ring;
}

static void test_poll(void)
{
	struct line_event_ring *ring = open_or_skip();
	int a = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	int b = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	struct pollfd fds[] = { { .fd = a, .events = POLLIN },
				{ .fd = b, .events = POLLIN },
				{ .fd = -1, .events = POLLIN } };
	guint64 one = 1;

	if (!ring && LINE_HAVE_LIBURING)
		return;
	g_assert_cmpint(line_event_ring_wait(ring, fds, 3, 20), ==, 0);
	g_assert_cmpint(write(b, &one, sizeof(one)), ==, sizeof(one));
	g_assert_cmpint(line_event_ring_wait(ring, fds, 3, 1000), ==, 1);
	g_assert_cmpint(fds[0].revents, ==, 0);
	g_assert_true(fds[1].revents & POLLIN);
	/* Level-triggered: still readable until it is read. */
	g_assert_cmpint(line_event_ring_wait(ring, fds, 3, 1000), ==, 1);
	g_assert_true(fds[1].revents & POLLIN);
	g_assert_cmpint(read(b, &one, sizeof(one)), ==, sizeof(one));
	g_assert_cmpint(line_event_ring_wait(ring, fds, 3, 20), ==, 0);

	/* Swap the armed slot's descriptor: the old request is cancelled. */
	int c = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);

	fds[0].fd = c;
	g_assert_cmpint(write(a, &one, sizeof(one)), ==, sizeof(one));
	g_assert_cmpint(line_event_ring_wait(ring, fds, 3, 20), ==, 0);
	g_assert_cmpint(write(c, &one, sizeof(one)), ==, sizeof(one));
	g_assert_cmpint(line_event_ring_wait(ring, fds, 3, 1000), ==, 1);
	g_assert_true(fds[0].revents & POLLIN);
	fds[0].fd = -1;
	g_assert_cmpint(line_event_ring_wait(ring, fds, 3, 20), ==, 0);
	line_event_ring_close(ring);
	close(a);
	close(b);
	close(c);
}

#if LINE_HAVE_LIBURING
static void test_read_slot(void)
{
	struct line_event_ring *ring = open_or_skip();
	sigset_t set, old;

	if (!ring)
		return;
	sigemptyset(&set);
	sigaddset(&set, SIGUSR2);
	g_assert_cmpint(pthread_sigmask(SIG_BLOCK, &set, &old), ==, 0);
	int fd = signalfd(-1, &set, SFD_CLOEXEC);
	struct pollfd fds[] = { { .fd = fd, .events = POLLIN } };

	line_event_ring_read_slot(ring, 0, sizeof(struct signalfd_siginfo));
	g_assert_cmpint(line_event_ring_wait(ring, fds, 1, 20), ==, 0);
	g_assert_cmpint(kill(getpid(), SIGUSR2), ==, 0);
	g_assert_cmpint(line_event_ring_wait(ring, fds, 1, 1000), ==, 1);
	g_assert_true(fds[0].revents & POLLIN);
	const struct signalfd_siginfo *info = (const void *)ring->buffer;

	g_assert_cmpuint(info->ssi_signo, ==, SIGUSR2);
	/* Consumed by the ring: nothing is left to read. */
	g_assert_cmpint(line_event_ring_wait(ring, fds, 1, 20), ==, 0);
	line_event_ring_close(ring);
	close(fd);
	pthread_sigmask(SIG_SETMASK, &old, NULL);
}

static int submit_one(struct line_event_ring *ring, guint8 opcode,
		      gboolean fixed)
{
	struct io_uring_sqe *sqe = io_uring_get_sqe(&ring->ring);
	struct io_uring_cqe *cqe;

	g_assert_nonnull(sqe);
	io_uring_prep_nop(sqe);
	sqe->opcode = opcode;
	sqe->fd = 0;
	if (fixed)
		sqe->flags |= IOSQE_FIXED_FILE;
	io_uring_sqe_set_data64(sqe, CANCEL_TAG);
	g_assert_cmpint(io_uring_submit_and_wait(&ring->ring, 1), >=, 0);
	g_assert_cmpint(io_uring_peek_cqe(&ring->ring, &cqe), ==, 0);
	int res = cqe->res;

	io_uring_cqe_seen(&ring->ring, cqe);
	return res;
}

static void test_restricted(void)
{
	struct line_event_ring *ring = open_or_skip();
	int pipe_fds[2];

	if (!ring)
		return;
	g_assert_cmpint(submit_one(ring, IORING_OP_NOP, TRUE), ==, -EACCES);
	g_assert_cmpint(submit_one(ring, IORING_OP_OPENAT, TRUE), ==, -EACCES);
	g_assert_cmpint(submit_one(ring, IORING_OP_CONNECT, TRUE), ==, -EACCES);
	/* An allowed request on a raw descriptor is refused too. */
	g_assert_cmpint(submit_one(ring, IORING_OP_POLL_ADD, FALSE), ==,
			-EACCES);
	/* Registering anything but file updates is refused. */
	g_assert_cmpint(pipe(pipe_fds), ==, 0);
	g_assert_cmpint(io_uring_register_files(&ring->ring, pipe_fds, 2), <,
			0);
	struct iovec buffer = { ring->buffer, 64 };

	g_assert_cmpint(io_uring_register_buffers(&ring->ring, &buffer, 1), <,
			0);
	g_assert_cmpint(io_uring_unregister_files(&ring->ring), <, 0);
	close(pipe_fds[0]);
	close(pipe_fds[1]);
	line_event_ring_close(ring);
}
#endif

static void test_switch_off(void)
{
	g_setenv("LINE_DISABLE_IO_URING", "1", TRUE);
	g_assert_null(line_event_ring_open(4));
	g_unsetenv("LINE_DISABLE_IO_URING");
#if LINE_HAVE_LIBURING
	g_assert_null(line_event_ring_open(RING_SLOTS + 1));
#endif
}

int main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/event-ring/poll", test_poll);
#if LINE_HAVE_LIBURING
	g_test_add_func("/event-ring/read-slot", test_read_slot);
	g_test_add_func("/event-ring/restricted", test_restricted);
#endif
	g_test_add_func("/event-ring/switch-off", test_switch_off);
	return g_test_run();
}
