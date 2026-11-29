/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LINE_VIDEO_POSTER_H
#define LINE_VIDEO_POSTER_H

#include <gio/gio.h>

/*
 * Blocks while FFmpeg reads the clip: call from a helper thread. Takes
 * ownership of fd, also on failure. Returns a JPEG of at most
 * LINE_MEDIA_PREVIEW_LIMIT bytes.
 */
GBytes *line_video_poster(int fd, GCancellable *cancel, GError **error);

/* Called on the helper thread with the share converted so far, 0 to 99. */
typedef void (*LineVideoProgress)(int percent, gpointer data);

/*
 * Makes the clip on fd (still the caller's to close) into one LINE's apps
 * play as a video message: blocks, so call it from a helper thread.
 * *converted is NULL when the clip already is one; otherwise it is a new
 * MP4 in dir, which the caller deletes. FALSE when FFmpeg is missing or
 * cannot read or convert the clip; the caller may then send it as a file.
 */
gboolean line_video_prepare(int fd, const char *name, const char *dir,
			    GCancellable *cancel, LineVideoProgress progress,
			    gpointer data, char **converted, GError **error);

/*
 * A copy of the MP4 on fd in dir without the empty tracks some recorders
 * leave, which make FFmpeg and libmpv refuse the whole clip; NULL when it
 * has none. Only the index is rebuilt. The caller deletes the copy.
 */
char *line_video_repair(int fd, const char *dir);

#endif
