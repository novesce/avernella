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

#endif
