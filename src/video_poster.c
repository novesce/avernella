// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * The poster frame of a video message. LINE's clients show it before the
 * video downloads, so a video message needs one. FFmpeg picks a
 * representative frame from the first second or so and scales it to at
 * most 640 pixels wide. The clip reaches FFmpeg as a descriptor, so no
 * file name is ever read as an FFmpeg protocol URL.
 */
#include "video_poster.h"
#include "media.h"
#include <gio/gio.h>
#include <string.h>
#include <unistd.h>

GBytes *line_video_poster(int fd, GCancellable *cancel, GError **error)
{
	g_autofree char *ffmpeg = g_find_program_in_path("ffmpeg");

	if (!ffmpeg) {
		close(fd);
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
				    "FFmpeg is not installed.");
		return NULL;
	}
	const char *const args[] = { ffmpeg,
				     "-nostdin",
				     "-hide_banner",
				     "-loglevel",
				     "error",
				     "-i",
				     "/proc/self/fd/3",
				     "-map",
				     "0:v:0",
				     "-frames:v",
				     "1",
				     "-vf",
				     "thumbnail=30,scale='min(640,iw)':-2",
				     "-pix_fmt",
				     "yuvj420p",
				     "-q:v",
				     "5",
				     "-f",
				     "mjpeg",
				     "pipe:1",
				     NULL };
	g_autoptr(GSubprocessLauncher) launcher =
		g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
					  G_SUBPROCESS_FLAGS_STDERR_SILENCE);

	g_subprocess_launcher_take_fd(launcher, fd, 3);
	g_subprocess_launcher_setenv(launcher, "DISABLE_MANGOHUD", "1", TRUE);
	g_autoptr(GSubprocess) process =
		g_subprocess_launcher_spawnv(launcher, args, error);
	g_autoptr(GBytes) poster = NULL;

	if (!process || !g_subprocess_communicate(process, NULL, cancel,
						  &poster, NULL, error))
		return NULL;
	gsize size = poster ? g_bytes_get_size(poster) : 0;
	const guint8 *jpeg = size ? g_bytes_get_data(poster, NULL) : NULL;

	if (!g_subprocess_get_successful(process) || size < 4 ||
	    size > LINE_MEDIA_PREVIEW_LIMIT ||
	    memcmp(jpeg, "\xff\xd8\xff", 3) || jpeg[size - 2] != 0xff ||
	    jpeg[size - 1] != 0xd9) {
		g_set_error_literal(
			error, G_IO_ERROR, G_IO_ERROR_FAILED,
			"FFmpeg could not read a picture from this video.");
		return NULL;
	}
	return g_steal_pointer(&poster);
}
