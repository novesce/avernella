// SPDX-License-Identifier: GPL-3.0-or-later
/* Poster frames for video messages, from FFmpeg, offline. */
#include "../src/video_poster.h"
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <string.h>
#include <unistd.h>

static char *dir;

/* libx264 where FFmpeg has it; Fedora's ffmpeg-free has MPEG-4 Part 2. */
static char *make_clip(void)
{
	g_autofree char *ffmpeg = g_find_program_in_path("ffmpeg");
	static const char *const encoders[] = { "libx264", "mpeg4" };

	if (!ffmpeg)
		return NULL;
	for (gsize i = 0; i < G_N_ELEMENTS(encoders); i++) {
		char *path = g_build_filename(dir, "clip.mp4", NULL);
		const char *const argv[] = { ffmpeg,
					     "-nostdin",
					     "-loglevel",
					     "error",
					     "-y",
					     "-f",
					     "lavfi",
					     "-i",
					     "testsrc=size=1280x720:rate=30",
					     "-t",
					     "1",
					     "-c:v",
					     encoders[i],
					     "-pix_fmt",
					     "yuv420p",
					     path,
					     NULL };
		g_autoptr(GSubprocess) p = g_subprocess_newv(
			argv, G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);

		if (p && g_subprocess_wait_check(p, NULL, NULL))
			return path;
		g_free(path);
	}
	return NULL;
}

static void poster(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree char *path = make_clip();

	if (!path) {
		g_test_skip("FFmpeg cannot encode a test clip here");
		return;
	}
	int fd = open(path, O_RDONLY | O_CLOEXEC);

	g_autoptr(GBytes) jpeg = line_video_poster(fd, NULL, &error);

	g_assert_no_error(error);
	gsize size;
	const guint8 *p = g_bytes_get_data(jpeg, &size);

	g_assert_cmpuint(size, >, 100);
	g_assert_cmpmem(p, 3, "\xff\xd8\xff", 3);
	g_assert_cmpuint(p[size - 2], ==, 0xff);
	g_assert_cmpuint(p[size - 1], ==, 0xd9);
	/* The descriptor was handed over. */
	g_assert_cmpint(fcntl(fd, F_GETFD), ==, -1);
	g_assert_cmpint(errno, ==, EBADF);
	g_assert_cmpint(g_unlink(path), ==, 0);
}

static void not_a_video(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree char *path = g_build_filename(dir, "broken.mp4", NULL);
	g_autofree char *ffmpeg = g_find_program_in_path("ffmpeg");

	if (!ffmpeg) {
		g_test_skip("FFmpeg is not installed");
		return;
	}
	g_assert_true(g_file_set_contents(path, "not a movie", -1, NULL));
	int fd = open(path, O_RDONLY | O_CLOEXEC);

	g_assert_null(line_video_poster(fd, NULL, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_FAILED);
	g_assert_cmpint(g_unlink(path), ==, 0);
}

static void no_ffmpeg(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree char *saved = g_strdup(g_getenv("PATH"));
	int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);

	g_setenv("PATH", dir, TRUE);
	g_assert_null(line_video_poster(fd, NULL, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
	g_assert_cmpint(fcntl(fd, F_GETFD), ==, -1);
	g_setenv("PATH", saved, TRUE);
}

int main(int argc, char **argv)
{
	int status;

	g_test_init(&argc, &argv, NULL);
	dir = g_dir_make_tmp("line-poster-XXXXXX", NULL);
	g_assert_nonnull(dir);
	g_test_add_func("/video-poster/frame", poster);
	g_test_add_func("/video-poster/not-a-video", not_a_video);
	g_test_add_func("/video-poster/no-ffmpeg", no_ffmpeg);
	status = g_test_run();
	g_rmdir(dir);
	g_free(dir);
	return status;
}
