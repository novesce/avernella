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

/* A clip in the given container and codecs, or NULL when FFmpeg lacks one. */
static char *clip_as(const char *name, const char *size, const char *video,
		     const char *audio)
{
	g_autofree char *ffmpeg = g_find_program_in_path("ffmpeg");
	char *path = g_build_filename(dir, name, NULL);
	g_autofree char *source =
		g_strdup_printf("testsrc=size=%s:rate=30", size);

	if (!ffmpeg) {
		g_free(path);
		return NULL;
	}
	const char *const argv[] = { ffmpeg,
				     "-nostdin",
				     "-loglevel",
				     "error",
				     "-y",
				     "-f",
				     "lavfi",
				     "-i",
				     source,
				     "-f",
				     "lavfi",
				     "-i",
				     "sine=f=440:r=48000",
				     "-t",
				     "1",
				     "-c:v",
				     video,
				     "-pix_fmt",
				     "yuv420p",
				     "-c:a",
				     audio,
				     path,
				     NULL };
	g_autoptr(GSubprocess) p = g_subprocess_newv(
		argv, G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);

	if (p && g_subprocess_wait_check(p, NULL, NULL))
		return path;
	g_unlink(path);
	g_free(path);
	return NULL;
}

/* What ffprobe says about a stream: "h264", "aac", "1920" and so on. */
static char *probe(const char *path, const char *stream, const char *entry)
{
	g_autofree char *ffprobe = g_find_program_in_path("ffprobe");
	g_autofree char *show = g_strconcat("stream=", entry, NULL);
	const char *const argv[] = { ffprobe,	"-v",
				     "error",	"-select_streams",
				     stream,	"-show_entries",
				     show,	"-of",
				     "csv=p=0", path,
				     NULL };
	g_autoptr(GSubprocess) p =
		g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE, NULL);
	g_autofree char *out = NULL;

	if (!ffprobe || !p ||
	    !g_subprocess_communicate_utf8(p, NULL, NULL, &out, NULL, NULL))
		return NULL;
	return g_strstrip(g_strdup(out ? out : ""));
}

struct conversion {
	const char *name, *size, *video, *audio;
	gboolean copied;
};

static void prepare_case(gconstpointer data)
{
	g_autoptr(GError) error = NULL;
	const struct conversion *c = data;
	g_autofree char *path = clip_as(c->name, c->size, c->video, c->audio);
	g_autofree char *converted = NULL;
	int percent = -1;

	if (!path) {
		g_test_skip("FFmpeg cannot make this test clip here");
		return;
	}
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	gboolean ok = line_video_prepare(fd, c->name, dir, NULL, NULL, &percent,
					 &converted, &error);

	close(fd);
	if (!ok && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_FAILED) &&
	    !c->copied) {
		/* No H.264 encoder in this FFmpeg (Fedora's ffmpeg-free). */
		g_test_skip("this FFmpeg has no H.264 encoder");
		g_unlink(path);
		return;
	}
	g_assert_no_error(error);
	g_assert_true(ok);
	if (!strcmp(c->name, "ready.mp4")) {
		/* Already what LINE plays: sent as it is. */
		g_assert_null(converted);
		g_unlink(path);
		return;
	}
	g_assert_nonnull(converted);
	g_autofree char *video = probe(converted, "v:0", "codec_name");
	g_autofree char *audio = probe(converted, "a:0", "codec_name");
	g_autofree char *width = probe(converted, "v:0", "width");
	g_autofree char *pixels = probe(converted, "v:0", "pix_fmt");

	g_assert_cmpstr(video, ==, "h264");
	g_assert_cmpstr(audio, ==, "aac");
	g_assert_cmpstr(pixels, ==, "yuv420p");
	/* A 2560 px clip comes down to 1920; a copy keeps its pictures. */
	g_assert_cmpstr(width, ==, c->copied ? "1280" : "1920");
	g_unlink(converted);
	g_unlink(path);
}

static void prepare_broken(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree char *path = g_build_filename(dir, "broken.mov", NULL);
	g_autofree char *converted = NULL;
	g_autofree char *ffmpeg = g_find_program_in_path("ffmpeg");

	if (!ffmpeg) {
		g_test_skip("FFmpeg is not installed");
		return;
	}
	g_assert_true(g_file_set_contents(path, "not a movie", -1, NULL));
	int fd = open(path, O_RDONLY | O_CLOEXEC);

	g_assert_false(line_video_prepare(fd, "broken.mov", dir, NULL, NULL,
					  NULL, &converted, &error));
	g_assert_nonnull(error);
	g_assert_null(converted);
	close(fd);
	g_unlink(path);
}

int main(int argc, char **argv)
{
	static const struct conversion cases[] = {
		{ "ready.mp4", "1280x720", "libx264", "aac", FALSE },
		{ "h264.mkv", "1280x720", "libx264", "aac", TRUE },
		{ "vp9.webm", "2560x1440", "libvpx-vp9", "libopus", FALSE },
		{ "mpeg4.avi", "2560x1440", "mpeg4", "mp3", FALSE },
		{ "hevc.mov", "2560x1440", "libx265", "aac", FALSE },
	};
	int status;

	g_test_init(&argc, &argv, NULL);
	dir = g_dir_make_tmp("line-poster-XXXXXX", NULL);
	g_assert_nonnull(dir);
	g_test_add_func("/video-poster/frame", poster);
	g_test_add_func("/video-poster/not-a-video", not_a_video);
	g_test_add_func("/video-poster/no-ffmpeg", no_ffmpeg);
	for (gsize i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autofree char *name = g_strconcat("/video-poster/prepare/",
						    cases[i].name, NULL);

		g_test_add_data_func(name, &cases[i], prepare_case);
	}
	g_test_add_func("/video-poster/prepare/broken", prepare_broken);
	status = g_test_run();
	g_rmdir(dir);
	g_free(dir);
	return status;
}
