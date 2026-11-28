// SPDX-License-Identifier: GPL-3.0-or-later AND LGPL-3.0-only
/*
 * Capture loop adapted from Telegram's AudioCapturePostProcessor::Process
 * in tgcalls/group/GroupAudioCapturePostProcessor.cpp, revision
 * 690e8150f36ce6d7144cc11aa12217a31f1f3e5d (LGPL-3.0, Telegram tgcalls
 * contributors). See analysis/tgcalls-LICENSE.
 * Avernella supplies 48 kHz mono, so each RNNoise block is 480 samples.
 */
#include "call_denoise.h"
#include <math.h>
#include <rnnoise.h>

struct line_denoise {
	DenoiseState *state;
	gboolean has_tail;
};

enum {
	DENOISE_FRAME = 480
};

struct line_denoise *line_denoise_new(void)
{
	if (!g_strcmp0(g_getenv("LINE_NOISE_SUPPRESSION"), "0"))
		return NULL;
	int frame = rnnoise_get_frame_size();
	DenoiseState *state = frame == DENOISE_FRAME ? rnnoise_create(NULL) :
						       NULL;

	if (!state)
		return NULL;
	struct line_denoise *d = g_new0(struct line_denoise, 1);

	d->state = state;
	return d;
}

void line_denoise_frame(struct line_denoise *d, gint16 *pcm, int samples)
{
	float source[DENOISE_FRAME], filtered[DENOISE_FRAME];

	if (!d || !pcm)
		return;
	for (int at = 0; at + DENOISE_FRAME <= samples; at += DENOISE_FRAME) {
		float peak = 0.0f;

		for (int i = 0; i < DENOISE_FRAME; i++) {
			source[i] = pcm[at + i];
			peak = MAX(fabsf(source[i]), peak);
		}
		/* Telegram bypasses digital silence. Emit RNNoise's one-block
		 * tail first so the last audio arrives at its intended time.
		 */
		gboolean audible = peak >= 0.01f;

		if (!audible && !d->has_tail)
			continue;
		rnnoise_process_frame(d->state, filtered, source);
		d->has_tail = audible;
		for (int i = 0; i < DENOISE_FRAME; i++)
			pcm[at + i] = (gint16)CLAMP(lrintf(filtered[i]), -32768,
						    32767);
	}
}

void line_denoise_free(struct line_denoise *d)
{
	if (!d)
		return;
	rnnoise_destroy(d->state);
	g_free(d);
}
