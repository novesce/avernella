// SPDX-License-Identifier: GPL-3.0-or-later
#include "media_player.h"
#include <fcntl.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <math.h>
#include <stdlib.h>
#include <unistd.h>

/* Synthetic clips are made with the ffmpeg executable, as in the recording
 * tests. The player itself decodes with libavcodec in software.
 */
struct fixture {
	char *dir;
};

static GMutex wake_lock;
static GCond wake_cond;
static guint wakes;

static void woken(gpointer data)
{
	(void)data;
	g_mutex_lock(&wake_lock);
	wakes++;
	g_cond_broadcast(&wake_cond);
	g_mutex_unlock(&wake_lock);
}

static char *make_clip(const char *dir, const char *name,
		       const char *const *args)
{
	g_autoptr(GPtrArray) argv = g_ptr_array_new();
	g_autofree char *ffmpeg = g_find_program_in_path("ffmpeg");
	char *path = g_build_filename(dir, name, NULL);

	if (!ffmpeg)
		return NULL;
	g_ptr_array_add(argv, ffmpeg);
	g_ptr_array_add(argv, "-loglevel");
	g_ptr_array_add(argv, "error");
	g_ptr_array_add(argv, "-y");
	for (; *args; args++)
		g_ptr_array_add(argv, (gpointer)*args);
	g_ptr_array_add(argv, path);
	g_ptr_array_add(argv, NULL);
	g_autoptr(GError) error = NULL;
	gint status = 0;

	g_assert_true(g_spawn_sync(NULL, (char **)argv->pdata, NULL,
				   G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL,
				   &status, &error));
	g_assert_true(g_spawn_check_wait_status(status, NULL));
	return path;
}

/*
 * Whether FFmpeg wrote a display matrix into the clip. FFmpeg 8 and
 * newer copy -display_rotation into an MP4 written with -noautorotate;
 * some older releases write the clip without it.
 */
static gboolean clip_rotated(const char *path)
{
	g_autofree char *ffprobe = g_find_program_in_path("ffprobe");
	g_autofree char *out = NULL;
	gint status = 0;

	if (!ffprobe)
		return FALSE;
	const char *const argv[] = { ffprobe,
				     "-v",
				     "error",
				     "-select_streams",
				     "v:0",
				     "-show_entries",
				     "stream_side_data=rotation",
				     "-of",
				     "csv=p=0",
				     path,
				     NULL };

	return g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_DEFAULT, NULL,
			    NULL, &out, NULL, &status, NULL) &&
	       g_spawn_check_wait_status(status, NULL) && out &&
	       g_ascii_strtoll(out, NULL, 10) != 0;
}

static LinePlayer *open_clip(const char *path)
{
	g_autoptr(GError) error = NULL;
	int fd = open(path, O_RDONLY | O_CLOEXEC);

	g_assert_cmpint(fd, >=, 0);
	LinePlayer *p = line_player_open(fd, 0, woken, NULL, &error);

	g_assert_no_error(error);
	g_assert_nonnull(p);
	return p;
}

/* Waits until cond() holds, or fails after a few seconds. */
static void wait_for(LinePlayer *p, gboolean (*cond)(LinePlayer *))
{
	gint64 deadline = g_get_monotonic_time() + 8 * G_USEC_PER_SEC;

	g_mutex_lock(&wake_lock);
	while (!cond(p)) {
		g_assert_true(
			g_cond_wait_until(&wake_cond, &wake_lock, deadline) ||
			cond(p));
	}
	g_mutex_unlock(&wake_lock);
}

static gboolean has_picture(LinePlayer *p)
{
	struct line_player_picture pic;
	gboolean fresh = line_player_take_picture(p, 0, &pic);

	if (fresh)
		g_bytes_unref(pic.pixels);
	return fresh;
}

static gboolean has_ended(LinePlayer *p)
{
	struct line_player_status st;

	line_player_status(p, &st);
	g_assert_null(st.error);
	return st.ended;
}

static gboolean has_failed(LinePlayer *p)
{
	struct line_player_status st;

	line_player_status(p, &st);
	g_free(st.error);
	return st.error != NULL;
}

static void setup(struct fixture *f, gconstpointer data)
{
	(void)data;
	f->dir = g_dir_make_tmp("line-player-XXXXXX", NULL);
	g_assert_nonnull(f->dir);
}

static void teardown(struct fixture *f, gconstpointer data)
{
	(void)data;
	g_autoptr(GDir) dir = g_dir_open(f->dir, 0, NULL);
	const char *name;

	while (dir && (name = g_dir_read_name(dir))) {
		g_autofree char *path = g_build_filename(f->dir, name, NULL);

		g_unlink(path);
	}
	g_rmdir(f->dir);
	g_free(f->dir);
}

static void plays_video_and_sound(struct fixture *f, gconstpointer data)
{
	static const char *const args[] = {
		"-f",	     "lavfi",
		"-i",	     "testsrc2=size=320x240:rate=25:duration=1",
		"-f",	     "lavfi",
		"-i",	     "sine=f=440:duration=1",
		"-c:v",	     "mpeg4",
		"-c:a",	     "aac",
		"-shortest", NULL
	};
	g_autofree char *path = make_clip(f->dir, "clip.mp4", args);

	(void)data;
	if (!path) {
		g_test_skip("ffmpeg is not installed");
		return;
	}
	LinePlayer *p = open_clip(path);
	struct line_player_picture pic;
	struct line_player_status st;

	wait_for(p, has_picture);
	g_assert_true(line_player_take_picture(p, 0, &pic));
	g_assert_cmpuint(pic.width, ==, 320);
	g_assert_cmpuint(pic.height, ==, 240);
	g_assert_cmpuint(pic.rotation, ==, 0);
	g_assert_cmpuint(g_bytes_get_size(pic.pixels), ==,
			 320 * 240 + 2 * 160 * 120);
	/* testsrc2 is colourful: the picture is not a black frame. */
	const guint8 *y = g_bytes_get_data(pic.pixels, NULL);
	guint bright = 0;

	for (gsize i = 0; i < 320 * 240; i++)
		bright += y[i] > 40;
	g_assert_cmpuint(bright, >, 320 * 240 / 4);
	g_bytes_unref(pic.pixels);
	line_player_status(p, &st);
	g_assert_null(st.error);
	g_assert_true(st.video);
	g_assert_cmpstr(st.decoder, ==, "software");
	g_assert_cmpfloat(fabs(st.duration - 1), <, 0.2);
	wait_for(p, has_ended);
	line_player_status(p, &st);
	g_assert_cmpfloat(st.position, >=, 0.9);
	line_player_free(p);
}

static void pauses_and_seeks(struct fixture *f, gconstpointer data)
{
	static const char *const args[] = {
		"-f",	"lavfi",
		"-i",	"testsrc2=size=160x120:rate=25:duration=4",
		"-c:v", "mpeg4",
		NULL
	};
	g_autofree char *path = make_clip(f->dir, "long.mkv", args);
	struct line_player_status st;

	(void)data;
	if (!path) {
		g_test_skip("ffmpeg is not installed");
		return;
	}
	LinePlayer *p = open_clip(path);

	wait_for(p, has_picture);
	line_player_set_paused(p, TRUE);
	line_player_status(p, &st);
	double paused_at = st.position;

	g_usleep(200000);
	line_player_status(p, &st);
	g_assert_true(st.paused);
	g_assert_cmpfloat(st.position, ==, paused_at);
	/* A seek while paused shows the picture at the new position. */
	line_player_seek(p, 3);
	line_player_status(p, &st);
	g_assert_cmpfloat(fabs(st.position - 3), <, 0.05);
	g_usleep(300000);
	line_player_status(p, &st);
	g_assert_cmpfloat(fabs(st.position - 3), <, 0.05);
	line_player_set_paused(p, FALSE);
	wait_for(p, has_ended);
	/* Play after the end starts again from the beginning. */
	line_player_set_paused(p, FALSE);
	g_usleep(300000);
	line_player_status(p, &st);
	g_assert_false(st.ended);
	g_assert_cmpfloat(st.position, <, 1.5);
	line_player_free(p);
}

static void scales_large_video(struct fixture *f, gconstpointer data)
{
	static const char *const args[] = {
		"-f",	"lavfi",
		"-i",	"testsrc2=size=2560x1440:rate=5:duration=0.4",
		"-c:v", "mpeg4",
		NULL
	};
	g_autofree char *path = make_clip(f->dir, "big.mp4", args);
	struct line_player_picture pic;

	(void)data;
	if (!path) {
		g_test_skip("ffmpeg is not installed");
		return;
	}
	LinePlayer *p = open_clip(path);

	wait_for(p, has_picture);
	g_assert_true(line_player_take_picture(p, 0, &pic));
	/* Scaled into the presenters' 1920 x 1080 limit. */
	g_assert_cmpuint(pic.width, ==, 1920);
	g_assert_cmpuint(pic.height, ==, 1080);
	g_bytes_unref(pic.pixels);
	line_player_free(p);
}

static void keeps_phone_rotation(struct fixture *f, gconstpointer data)
{
	/* A phone clip recorded in portrait: rotate 90 degrees to display. */
	static const char *const args[] = {
		"-noautorotate",
		"-display_rotation:v:0",
		"90",
		"-f",
		"lavfi",
		"-i",
		"testsrc2=size=160x120:rate=5:duration=0.4",
		"-c:v",
		"mpeg4",
		NULL
	};
	g_autofree char *path = make_clip(f->dir, "phone.mp4", args);
	struct line_player_picture pic;

	(void)data;
	if (!path) {
		g_test_skip("ffmpeg is not installed");
		return;
	}
	if (!clip_rotated(path)) {
		g_test_skip(
			"this FFmpeg wrote no display matrix into the clip");
		return;
	}
	LinePlayer *p = open_clip(path);

	wait_for(p, has_picture);
	g_assert_true(line_player_take_picture(p, 0, &pic));
	/* Not turned by mpv: the presenters apply the rotation. */
	g_assert_cmpuint(pic.width, ==, 160);
	g_assert_cmpuint(pic.height, ==, 120);
	/* Counter-clockwise 90 is 270 clockwise, as the presenters take it. */
	g_assert_cmpuint(pic.rotation, ==, 270);
	g_bytes_unref(pic.pixels);
	line_player_free(p);
}

/* Solid colors come out as BT.601 limited-range I420, as libswscale does. */
static void keeps_colors(struct fixture *f, gconstpointer data)
{
	static const struct {
		const char *color;
		guint8 y, u, v;
	} cases[] = {
		{ "red", 81, 90, 240 },	   { "lime", 145, 54, 34 },
		{ "blue", 41, 240, 110 },  { "white", 235, 128, 128 },
		{ "black", 16, 128, 128 },
	};

	(void)data;
	for (gsize i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autofree char *source = g_strdup_printf(
			"color=c=%s:size=64x48:rate=5:duration=0.4",
			cases[i].color);
		g_autofree char *name =
			g_strdup_printf("%s.mkv", cases[i].color);
		const char *const args[] = { "-f",	 "lavfi",   "-i",
					     source,	 "-c:v",    "ffv1",
					     "-pix_fmt", "yuv444p", NULL };
		g_autofree char *path = make_clip(f->dir, name, args);
		struct line_player_picture pic;
		LinePlayer *p;

		if (!path) {
			g_test_skip("ffmpeg is not installed");
			return;
		}
		p = open_clip(path);
		wait_for(p, has_picture);
		g_assert_true(line_player_take_picture(p, 0, &pic));
		const guint8 *px = g_bytes_get_data(pic.pixels, NULL);
		gsize luma = (gsize)pic.width * pic.height;
		gsize mid = (gsize)(pic.height / 2) * pic.width + pic.width / 2;
		gsize half = (gsize)(pic.height / 4) * (pic.width / 2) +
			     pic.width / 4;

		g_assert_cmpint(abs(px[mid] - cases[i].y), <=, 3);
		g_assert_cmpint(abs(px[luma + half] - cases[i].u), <=, 3);
		g_assert_cmpint(abs(px[luma + luma / 4 + half] - cases[i].v),
				<=, 3);
		g_bytes_unref(pic.pixels);
		line_player_free(p);
	}
}

static void rejects_garbage(struct fixture *f, gconstpointer data)
{
	g_autofree char *path = g_build_filename(f->dir, "junk.mp4", NULL);
	static const char junk[4096] = "not a video";

	(void)data;
	g_assert_true(g_file_set_contents(path, junk, sizeof(junk), NULL));
	LinePlayer *p = open_clip(path);

	wait_for(p, has_failed);
	line_player_free(p);
}

/*
 * Sound that starts well after the picture, as in clips whose audio track
 * begins late, must not upset the clock: the video still plays to its end.
 */
static void plays_late_sound(struct fixture *f, gconstpointer data)
{
	static const char *const args[] = {
		"-f",	      "lavfi",
		"-i",	      "testsrc2=size=160x120:rate=30:duration=2",
		"-itsoffset", "1",
		"-f",	      "lavfi",
		"-i",	      "sine=f=440:sample_rate=48000:duration=1",
		"-c:v",	      "mpeg4",
		"-c:a",	      "aac",
		NULL
	};
	g_autofree char *path = make_clip(f->dir, "late.mp4", args);
	struct line_player_status st;

	(void)data;
	if (!path) {
		g_test_skip("ffmpeg is not installed");
		return;
	}
	LinePlayer *p = open_clip(path);

	wait_for(p, has_ended);
	line_player_status(p, &st);
	g_assert_true(isfinite(st.position));
	g_assert_cmpfloat(st.position, >=, 1.9);
	line_player_free(p);
}

static void rejects_bad_descriptors(void)
{
	g_autoptr(GError) error = NULL;
	int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);

	g_assert_null(line_player_open(fd, 0, woken, NULL, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_null(line_player_open(-1, 0, woken, NULL, &error));
	g_assert_nonnull(error);
}

/* Without libmpv the player refuses, and the UI uses an ffplay window. */
static void needs_libmpv(void)
{
	g_autoptr(GError) error = NULL;
	int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);

	g_assert_null(line_player_open(fd, 0, woken, NULL, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
	g_test_skip("libmpv.so.2 is not installed");
}

int main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);
	if (!line_player_available()) {
		g_test_add_func("/player/needs-libmpv", needs_libmpv);
		return g_test_run();
	}
	/* No sound card in tests; software decoding for exact results. */
	g_setenv("LINE_VIDEO_HWDEC", "0", TRUE);
	/* mpv's null sound output, not the desktop's. */
	g_setenv("LINE_VIDEO_AO", "null", TRUE);
	g_test_add("/player/plays-video-and-sound", struct fixture, NULL, setup,
		   plays_video_and_sound, teardown);
	g_test_add("/player/pauses-and-seeks", struct fixture, NULL, setup,
		   pauses_and_seeks, teardown);
	g_test_add("/player/scales-large-video", struct fixture, NULL, setup,
		   scales_large_video, teardown);
	g_test_add("/player/keeps-phone-rotation", struct fixture, NULL, setup,
		   keeps_phone_rotation, teardown);
	g_test_add("/player/keeps-colors", struct fixture, NULL, setup,
		   keeps_colors, teardown);
	g_test_add("/player/rejects-garbage", struct fixture, NULL, setup,
		   rejects_garbage, teardown);
	g_test_add("/player/plays-late-sound", struct fixture, NULL, setup,
		   plays_late_sound, teardown);
	g_test_add_func("/player/rejects-bad-descriptors",
			rejects_bad_descriptors);
	return g_test_run();
}
