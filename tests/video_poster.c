// SPDX-License-Identifier: GPL-3.0-or-later
/* Poster frames for video messages, from FFmpeg, offline. */
#include "../src/video_poster.h"
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <stdlib.h>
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

/* A clip in the given container, codecs and rate, or NULL without them. */
static char *clip_at(const char *name, const char *size, int rate,
		     const char *video, const char *audio)
{
	g_autofree char *ffmpeg = g_find_program_in_path("ffmpeg");
	char *path = g_build_filename(dir, name, NULL);
	g_autofree char *source =
		g_strdup_printf("testsrc=size=%s:rate=%d", size, rate);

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

static char *clip_as(const char *name, const char *size, const char *video,
		     const char *audio)
{
	return clip_at(name, size, 30, video, audio);
}

/* What ffprobe says about a stream: "h264", "aac", "1920" and so on. */
static char *probe(const char *path, const char *stream, const char *entry)
{
	g_autofree char *ffprobe = g_find_program_in_path("ffprobe");
	g_autofree char *show = strchr(entry, '=') ?
					g_strdup(entry) :
					g_strconcat("stream=", entry, NULL);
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
	const char *name, *size;
	int rate;
	const char *video, *audio;
	gboolean copied;
	const char *width;
};

static void prepare_case(gconstpointer data)
{
	g_autoptr(GError) error = NULL;
	const struct conversion *c = data;
	g_autofree char *path =
		clip_at(c->name, c->size, c->rate, c->video, c->audio);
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
	g_assert_nonnull(converted);
	g_autofree char *video = probe(converted, "v:0", "codec_name");
	g_autofree char *audio = probe(converted, "a:0", "codec_name");
	g_autofree char *width = probe(converted, "v:0", "width");
	g_autofree char *pixels = probe(converted, "v:0", "pix_fmt");
	g_autofree char *profile = probe(converted, "v:0", "profile");
	g_autofree char *level = probe(converted, "v:0", "level");
	g_autofree char *rate = probe(converted, "v:0", "r_frame_rate");

	g_assert_cmpstr(video, ==, "h264");
	g_assert_cmpstr(audio, ==, "aac");
	g_assert_cmpstr(pixels, ==, "yuv420p");
	/* Fitted inside 960 by 540 either way up; a copy keeps its own. */
	g_assert_cmpstr(width, ==, c->width);
	g_assert_cmpint(atoi(level), <=, c->copied ? 41 : 31);
	g_assert_cmpstr(rate, ==, "30/1");
	if (!c->copied)
		g_assert_nonnull(strstr(profile, "Baseline"));
	g_unlink(converted);
	g_unlink(path);
}

/*
 * A portrait phone clip stored on its side with a display matrix. LINE's
 * encoder applies the turn, so the copy is upright and carries none.
 */
static void prepare_rotated(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree char *ffmpeg = g_find_program_in_path("ffmpeg");
	g_autofree char *path = g_build_filename(dir, "phone.mp4", NULL);
	g_autofree char *converted = NULL;

	if (!ffmpeg) {
		g_test_skip("FFmpeg is not installed");
		return;
	}
	const char *const argv[] = { ffmpeg,
				     "-nostdin",
				     "-loglevel",
				     "error",
				     "-y",
				     "-noautorotate",
				     "-display_rotation:v:0",
				     "90",
				     "-f",
				     "lavfi",
				     "-i",
				     "testsrc=size=960x540:rate=30",
				     "-t",
				     "1",
				     "-c:v",
				     "libx264",
				     "-pix_fmt",
				     "yuv420p",
				     path,
				     NULL };
	g_autoptr(GSubprocess) p = g_subprocess_newv(
		argv, G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);
	g_autofree char *turn = NULL;

	if (!p || !g_subprocess_wait_check(p, NULL, NULL)) {
		g_test_skip("FFmpeg cannot make this test clip here");
		return;
	}
	turn = probe(path, "v:0", "stream_side_data=rotation");
	if (!turn || !atoi(turn)) {
		g_test_skip(
			"this FFmpeg wrote no display matrix into the clip");
		g_unlink(path);
		return;
	}
	int fd = open(path, O_RDONLY | O_CLOEXEC);

	g_assert_true(line_video_prepare(fd, "phone.mp4", dir, NULL, NULL, NULL,
					 &converted, &error));
	g_assert_no_error(error);
	close(fd);
	g_autofree char *width = probe(converted, "v:0", "width");
	g_autofree char *height = probe(converted, "v:0", "height");
	g_autofree char *left =
		probe(converted, "v:0", "stream_side_data=rotation");

	g_assert_cmpstr(width, ==, "540");
	g_assert_cmpstr(height, ==, "960");
	g_assert_cmpstr(left, ==, "");
	g_unlink(converted);
	g_unlink(path);
}

static void put_be32(guint8 *p, guint32 v)
{
	p[0] = v >> 24;
	p[1] = v >> 16;
	p[2] = v >> 8;
	p[3] = v;
}

static guint32 get_be32(const guint8 *p)
{
	return (guint32)p[0] << 24 | (guint32)p[1] << 16 | (guint32)p[2] << 8 |
	       p[3];
}

static void add_box(GByteArray *to, const char *type, GByteArray *body)
{
	guint8 head[8];

	put_be32(head, 8 + body->len);
	memcpy(head + 4, type, 4);
	g_byte_array_append(to, head, 8);
	g_byte_array_append(to, body->data, body->len);
	g_byte_array_unref(body);
}

static GByteArray *zeros(gsize n)
{
	GByteArray *b = g_byte_array_sized_new(n);

	g_byte_array_set_size(b, n);
	memset(b->data, 0, n);
	return b;
}

/*
 * The track a camera app left in a real recording: a time scale of 0, no
 * handler and no samples. FFmpeg refuses a file that has one.
 */
static GByteArray *empty_track(void)
{
	GByteArray *stbl = g_byte_array_new(), *minf = g_byte_array_new();
	GByteArray *mdia = g_byte_array_new(), *trak = g_byte_array_new();
	const char *const tables[] = { "stsd", "stts", "stsc", "stco" };

	for (gsize i = 0; i < G_N_ELEMENTS(tables); i++)
		add_box(stbl, tables[i], zeros(8));
	add_box(stbl, "stsz", zeros(12));
	add_box(minf, "stbl", stbl);
	add_box(mdia, "mdhd", zeros(24));
	add_box(mdia, "hdlr", zeros(25));
	add_box(mdia, "minf", minf);
	add_box(trak, "tkhd", zeros(84));
	add_box(trak, "mdia", mdia);
	GByteArray *out = g_byte_array_new();

	add_box(out, "trak", trak);
	return out;
}

/* Adds amount to every 32-bit chunk offset in the file's moov. */
static void move_chunks(guint8 *moov, gsize len, guint32 amount)
{
	for (gsize at = 8; at + 16 <= len; at++) {
		if (memcmp(moov + at + 4, "stco", 4))
			continue;
		guint32 count = get_be32(moov + at + 12);

		for (guint32 i = 0; i < count; i++) {
			guint8 *p = moov + at + 16 + 4 * i;

			put_be32(p, get_be32(p) + amount);
		}
	}
}

/* A recording with an empty track in its moov, at the end or first. */
static char *broken_recording(gboolean moov_first)
{
	g_autofree char *ffmpeg = g_find_program_in_path("ffmpeg");
	g_autofree char *clean = g_build_filename(dir, "clean.mp4", NULL);
	char *path = g_build_filename(
		dir, moov_first ? "broken-first.mp4" : "broken-last.mp4", NULL);
	g_autofree guint8 *data = NULL;
	gsize size = 0;

	if (!ffmpeg) {
		g_free(path);
		return NULL;
	}
	const char *const argv[] = { ffmpeg, "-nostdin", "-loglevel", "error",
				     "-y", "-f", "lavfi", "-i",
				     "testsrc=size=640x480:rate=30", "-t", "2",
				     "-c:v", "libx264", "-pix_fmt", "yuv420p",
				     /* FFmpeg writes moov last unless asked. */
				     moov_first ? "-movflags" : clean,
				     moov_first ? "+faststart" : NULL, clean,
				     NULL };
	g_autoptr(GSubprocess) p = g_subprocess_newv(
		argv, G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);

	if (!p || !g_subprocess_wait_check(p, NULL, NULL) ||
	    !g_file_get_contents(clean, (char **)&data, &size, NULL)) {
		g_free(path);
		return NULL;
	}
	g_unlink(clean);
	/* Find moov at the top level and grow it by the empty track. */
	gsize at = 0;

	while (at + 8 <= size && memcmp(data + at + 4, "moov", 4))
		at += get_be32(data + at);
	g_assert_cmpuint(at + 8, <=, size);
	g_autoptr(GByteArray) track = empty_track();
	guint32 moov = get_be32(data + at);
	GByteArray *out = g_byte_array_new();

	g_byte_array_append(out, data, at + moov);
	put_be32(out->data + at, moov + track->len);
	if (moov_first)
		move_chunks(out->data + at, moov, track->len);
	g_byte_array_append(out, track->data, track->len);
	g_byte_array_append(out, data + at + moov, size - at - moov);
	g_assert_true(
		g_file_set_contents(path, (char *)out->data, out->len, NULL));
	g_byte_array_unref(out);
	return path;
}

/* Whether FFmpeg decodes every frame of the file without an error. */
static gboolean decodes(const char *path)
{
	g_autofree char *ffmpeg = g_find_program_in_path("ffmpeg");
	const char *const argv[] = { ffmpeg,	"-nostdin", "-v", "error",
				     "-xerror", "-i",	    path, "-f",
				     "null",	"-",	    NULL };
	g_autoptr(GSubprocess) p = g_subprocess_newv(
		argv, G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);

	return p && g_subprocess_wait_check(p, NULL, NULL);
}

static void repair_case(gconstpointer data)
{
	g_autoptr(GError) error = NULL;
	gboolean first = GPOINTER_TO_INT(data);
	g_autofree char *path = broken_recording(first);
	g_autofree char *repaired = NULL;
	g_autofree char *converted = NULL;

	if (!path) {
		g_test_skip("FFmpeg cannot make this test clip here");
		return;
	}
	/* As in the real recording, FFmpeg refuses the whole file. */
	g_assert_false(decodes(path));
	int fd = open(path, O_RDONLY | O_CLOEXEC);

	repaired = line_video_repair(fd, dir);
	g_assert_nonnull(repaired);
	g_assert_true(decodes(repaired));
	g_autofree char *video = probe(repaired, "v:0", "codec_name");

	g_assert_cmpstr(video, ==, "h264");
	g_unlink(repaired);
	/* Sending it repairs it the same way. */
	g_assert_true(line_video_prepare(fd, "recording.mp4", dir, NULL, NULL,
					 NULL, &converted, &error));
	g_assert_no_error(error);
	g_assert_nonnull(converted);
	g_assert_true(decodes(converted));
	g_unlink(converted);
	close(fd);
	g_unlink(path);
}

static void repair_needless(void)
{
	g_autofree char *path =
		clip_as("fine.mp4", "640x480", "libx264", "aac");

	if (!path) {
		g_test_skip("FFmpeg cannot make this test clip here");
		return;
	}
	int fd = open(path, O_RDONLY | O_CLOEXEC);

	g_assert_null(line_video_repair(fd, dir));
	close(fd);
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
		/* Already what LINE sends: still rewritten, but only copied. */
		{ "ready.mp4", "960x540", 30, "libx264", "aac", TRUE, "960" },
		{ "h264.mkv", "540x960", 30, "libx264", "aac", TRUE, "540" },
		/* H.264 and AAC, but larger or faster than LINE sends. */
		{ "hd.mp4", "1280x720", 30, "libx264", "aac", FALSE, "960" },
		{ "tall.mp4", "1080x1920", 30, "libx264", "aac", FALSE, "540" },
		{ "fast.mp4", "960x540", 60, "libx264", "aac", FALSE, "960" },
		{ "vp9.webm", "2560x1440", 30, "libvpx-vp9", "libopus", FALSE,
		  "960" },
		{ "mpeg4.avi", "2560x1440", 30, "mpeg4", "mp3", FALSE, "960" },
		{ "hevc.mov", "2560x1440", 30, "libx265", "aac", FALSE, "960" },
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
	g_test_add_func("/video-poster/prepare/rotated", prepare_rotated);
	g_test_add_func("/video-poster/prepare/broken", prepare_broken);
	g_test_add_data_func("/video-poster/repair/moov-last",
			     GINT_TO_POINTER(FALSE), repair_case);
	g_test_add_data_func("/video-poster/repair/moov-first",
			     GINT_TO_POINTER(TRUE), repair_case);
	g_test_add_func("/video-poster/repair/needless", repair_needless);
	status = g_test_run();
	g_rmdir(dir);
	g_free(dir);
	return status;
}
