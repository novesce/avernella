/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <glib.h>
#include <stdint.h>

/*
 * The in-app video player. One thread demuxes and decodes with libavformat
 * and libavcodec, using VA-API or NVDEC (CUDA) when the driver offers it and
 * software decoding otherwise. Pictures become tightly packed BT.601 I420 for
 * the same presenters as call video. Sound goes to an SDL audio device.
 */
typedef struct line_player LinePlayer;

struct line_player_picture {
	GBytes *pixels; /* I420: Y, then U, then V */
	unsigned int width, height, rotation; /* rotation is clockwise */
	uint64_t serial;
};

struct line_player_status {
	double position, duration; /* seconds; duration 0 when unknown */
	gboolean paused, ended, video, audio, ready;
	const char *decoder; /* "software", "vaapi" or "cuda" */
	char *error; /* caller frees */
};

/*
 * Takes ownership of fd, including on failure. wake() runs on a player
 * thread when a picture or the state changes; it must only post an event.
 * gpu_vendor is the PCI vendor of the display GPU, or 0.
 */
LinePlayer *line_player_open(int fd, guint gpu_vendor, void (*wake)(gpointer),
			     gpointer data, GError **error);
/* Stops, joins and closes the audio device. Not from wake(). */
void line_player_free(LinePlayer *player);

void line_player_set_paused(LinePlayer *player, gboolean paused);
void line_player_seek(LinePlayer *player, double seconds);
void line_player_set_volume(LinePlayer *player, double volume, gboolean muted);
void line_player_status(LinePlayer *player, struct line_player_status *out);
/* A new reference when the shown picture's serial differs from seen. */
gboolean line_player_take_picture(LinePlayer *player, uint64_t seen,
				  struct line_player_picture *out);
