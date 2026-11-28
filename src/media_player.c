// SPDX-License-Identifier: GPL-3.0-or-later
#include "media_player.h"
#include "camera.h"
#include "media.h"
#include <SDL.h>
#include <errno.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#include <math.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
	QUEUE = 6, /* decoded pictures waiting for their time */
	RATE = 48000,
	CHANNELS = 2,
	BYTES_PER_SECOND = RATE * CHANNELS * 2,
	IO_BLOCK = 64 * 1024,
	TICK_US = 250 * 1000 /* position updates for the seek bar */
};

/* Keep this much sound queued: volume and mute react within it. */
#define AUDIO_AHEAD 0.35
/* Before the first picture the device waits; files may lead with sound. */
#define AUDIO_PREROLL 4.0
#define LATE_DROP 0.25

struct frame {
	GBytes *pixels;
	double pts;
};

struct line_player {
	int fd;
	guint vendor;
	void (*wake)(gpointer data);
	gpointer data;
	GThread *decoder, *clock;
	SDL_AudioDeviceID audio;
	gboolean audio_init;

	/* Decoder thread only */
	AVFormatContext *format;
	AVIOContext *io;
	AVCodecContext *video, *sound;
	AVBufferRef *hw;
	enum AVPixelFormat hw_format;
	struct SwsContext *sws;
	SwrContext *swr;
	AVFrame *frame, *transfer;
	AVPacket *packet;
	int video_index, audio_index;
	double start, time_base[2], drop_before;
	unsigned int out_w, out_h, rotation;
	gboolean hw_tried, any_picture;

	/* Under lock */
	GMutex lock;
	GCond cond;
	gboolean quit, paused, eof, ended, prerolled, seek_pending, show_one,
		ready;
	double seek_to, base_pts, duration, volume;
	gint64 base_time;
	gboolean muted;
	struct frame queue[QUEUE];
	int head, count;
	struct line_player_picture shown;
	const char *decoder_name;
	char *error;
};

static void wake(LinePlayer *p)
{
	if (p->wake)
		p->wake(p->data);
}

/* Lock held. */
static double position(LinePlayer *p, gint64 now)
{
	if (!p->prerolled || p->paused || p->ended)
		return p->base_pts;
	return p->base_pts + (now - p->base_time) / 1e6;
}

static void fail(LinePlayer *p, const char *message)
{
	g_mutex_lock(&p->lock);
	if (!p->error)
		p->error = g_strdup(message);
	g_cond_broadcast(&p->cond);
	g_mutex_unlock(&p->lock);
	wake(p);
}

static int read_input(void *opaque, uint8_t *buf, int size)
{
	LinePlayer *p = opaque;
	ssize_t n;

	do
		n = read(p->fd, buf, size);
	while (n < 0 && errno == EINTR);
	return n > 0 ? (int)n : n == 0 ? AVERROR_EOF : AVERROR(errno);
}

static int64_t seek_input(void *opaque, int64_t offset, int whence)
{
	LinePlayer *p = opaque;
	struct stat st;

	if (whence & AVSEEK_SIZE)
		return fstat(p->fd, &st) ? AVERROR(errno) : st.st_size;
	off_t at = lseek(p->fd, offset, whence & ~AVSEEK_FORCE);

	return at < 0 ? AVERROR(errno) : at;
}

/* The clip must be self-contained: no external tracks or references. */
static int refuse_open(struct AVFormatContext *s, AVIOContext **pb,
		       const char *url, int flags, AVDictionary **options)
{
	(void)s;
	(void)pb;
	(void)url;
	(void)flags;
	(void)options;
	return AVERROR(EPERM);
}

static gboolean allowed_codec(enum AVCodecID id)
{
	static const enum AVCodecID allowed[] = {
		AV_CODEC_ID_H264,	AV_CODEC_ID_HEVC,
		AV_CODEC_ID_VP8,	AV_CODEC_ID_VP9,
		AV_CODEC_ID_AV1,	AV_CODEC_ID_MPEG4,
		AV_CODEC_ID_MPEG1VIDEO, AV_CODEC_ID_MPEG2VIDEO,
		AV_CODEC_ID_H263,	AV_CODEC_ID_MJPEG,
		AV_CODEC_ID_THEORA,	AV_CODEC_ID_AAC,
		AV_CODEC_ID_MP3,	AV_CODEC_ID_MP2,
		AV_CODEC_ID_OPUS,	AV_CODEC_ID_VORBIS,
		AV_CODEC_ID_FLAC,	AV_CODEC_ID_ALAC,
		AV_CODEC_ID_AC3,	AV_CODEC_ID_EAC3,
		AV_CODEC_ID_AMR_NB,	AV_CODEC_ID_AMR_WB,
		AV_CODEC_ID_PCM_S16LE,	AV_CODEC_ID_PCM_S16BE,
		AV_CODEC_ID_PCM_S24LE,	AV_CODEC_ID_PCM_F32LE,
		AV_CODEC_ID_PCM_U8,	AV_CODEC_ID_PCM_MULAW,
		AV_CODEC_ID_PCM_ALAW,
	};

	for (gsize i = 0; i < G_N_ELEMENTS(allowed); i++)
		if (allowed[i] == id)
			return TRUE;
	return FALSE;
}

static enum AVPixelFormat pick_format(AVCodecContext *c,
				      const enum AVPixelFormat *formats)
{
	LinePlayer *p = c->opaque;
	const enum AVPixelFormat *f;

	for (f = formats; *f != AV_PIX_FMT_NONE; f++)
		if (*f == p->hw_format)
			return *f;
	/* The driver cannot decode this stream: use the software path. */
	for (f = formats; *f != AV_PIX_FMT_NONE; f++) {
		const AVPixFmtDescriptor *d = av_pix_fmt_desc_get(*f);

		if (d && !(d->flags & AV_PIX_FMT_FLAG_HWACCEL))
			return *f;
	}
	return AV_PIX_FMT_NONE;
}

static gboolean attach_hardware(LinePlayer *p, const AVCodec *codec,
				enum AVHWDeviceType type)
{
	for (int i = 0;; i++) {
		const AVCodecHWConfig *config = avcodec_get_hw_config(codec, i);

		if (!config)
			return FALSE;
		if (config->device_type != type ||
		    !(config->methods &
		      AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX))
			continue;
		if (av_hwdevice_ctx_create(&p->hw, type, NULL, NULL, 0) < 0)
			return FALSE;
		p->hw_format = config->pix_fmt;
		return TRUE;
	}
}

static AVCodecContext *open_decoder(LinePlayer *p, AVStream *st,
				    gboolean hardware)
{
	const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
	AVCodecContext *c = codec ? avcodec_alloc_context3(codec) : NULL;

	if (!c)
		return NULL;
	if (avcodec_parameters_to_context(c, st->codecpar) < 0) {
		avcodec_free_context(&c);
		return NULL;
	}
	c->pkt_timebase = st->time_base;
	c->opaque = p;
	if (codec->type == AVMEDIA_TYPE_VIDEO) {
		av_buffer_unref(&p->hw);
		p->hw_format = AV_PIX_FMT_NONE;
		/* NVIDIA drivers decode with CUDA; others with VA-API. */
		if (hardware &&
		    ((p->vendor == 0x10de &&
		      attach_hardware(p, codec, AV_HWDEVICE_TYPE_CUDA)) ||
		     attach_hardware(p, codec, AV_HWDEVICE_TYPE_VAAPI))) {
			c->hw_device_ctx = av_buffer_ref(p->hw);
			c->get_format = pick_format;
		}
		if (!p->hw) {
			c->thread_count = MIN(4, (int)g_get_num_processors());
			c->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
		}
	}
	if (avcodec_open2(c, codec, NULL) < 0)
		avcodec_free_context(&c);
	return c;
}

static void name_decoder(LinePlayer *p)
{
	const char *name = "software";

	if (p->hw)
		name = av_hwdevice_get_type_name(
			((AVHWDeviceContext *)p->hw->data)->type);
	g_mutex_lock(&p->lock);
	p->decoder_name = p->video ? name : NULL;
	g_mutex_unlock(&p->lock);
}

static unsigned int display_rotation(AVStream *st)
{
	const AVPacketSideData *side = av_packet_side_data_get(
		st->codecpar->coded_side_data, st->codecpar->nb_coded_side_data,
		AV_PKT_DATA_DISPLAYMATRIX);

	if (!side || side->size < 9 * sizeof(int32_t))
		return 0;
	/* The matrix gives a counter-clockwise angle. */
	double angle = -av_display_rotation_get((const int32_t *)side->data);

	if (isnan(angle))
		return 0;
	int quarter = (int)lround(angle / 90.0) % 4;

	return (unsigned int)((quarter + 4) % 4) * 90;
}

/* Fit the picture inside the presenters' limit: 1920 × 1080 pixels. */
static void output_size(LinePlayer *p, int w, int h)
{
	double scale = 1;

	if (w > 1920)
		scale = 1920.0 / w;
	if (h * scale > 1920)
		scale = 1920.0 / h;
	if ((double)w * h * scale * scale > 1920.0 * 1080)
		scale = sqrt(1920.0 * 1080 / ((double)w * h));
	p->out_w = MAX(2u, (unsigned int)(w * scale) & ~1u);
	p->out_h = MAX(2u, (unsigned int)(h * scale) & ~1u);
}

static gboolean open_input(LinePlayer *p)
{
	unsigned char *buffer = av_malloc(IO_BLOCK);
	AVDictionary *options = NULL;

	if (!buffer)
		return FALSE;
	p->io = avio_alloc_context(buffer, IO_BLOCK, 0, p, read_input, NULL,
				   seek_input);
	p->format = avformat_alloc_context();
	if (!p->io || !p->format) {
		if (!p->io)
			av_free(buffer);
		return FALSE;
	}
	p->format->pb = p->io;
	p->format->flags |= AVFMT_FLAG_CUSTOM_IO;
	p->format->io_open = refuse_open;
	static const char formats[] =
		"mov,matroska,webm,avi,mpeg,mpegts,mpegvideo,flv,ogg,mp3,wav,aac";

	av_dict_set(&options, "format_whitelist", formats, 0);
	av_dict_set(&options, "enable_drefs", "0", 0);
	av_dict_set(&options, "use_absolute_path", "0", 0);
	int ret = avformat_open_input(&p->format, NULL, NULL, &options);

	av_dict_free(&options);
	if (ret < 0)
		return FALSE;
	for (unsigned int i = 0; i < p->format->nb_streams; i++)
		if (!allowed_codec(p->format->streams[i]->codecpar->codec_id))
			p->format->streams[i]->discard = AVDISCARD_ALL;
	if (avformat_find_stream_info(p->format, NULL) < 0)
		return FALSE;
	p->video_index = av_find_best_stream(p->format, AVMEDIA_TYPE_VIDEO, -1,
					     -1, NULL, 0);
	p->audio_index = av_find_best_stream(p->format, AVMEDIA_TYPE_AUDIO, -1,
					     p->video_index, NULL, 0);
	for (int k = 0; k < 2; k++) {
		int *index = k ? &p->audio_index : &p->video_index;

		if (*index >= 0 &&
		    (p->format->streams[*index]->discard == AVDISCARD_ALL ||
		     p->format->streams[*index]->disposition &
			     AV_DISPOSITION_ATTACHED_PIC))
			*index = -1;
	}
	if (p->video_index < 0 && p->audio_index < 0)
		return FALSE;
	for (unsigned int i = 0; i < p->format->nb_streams; i++)
		if ((int)i != p->video_index && (int)i != p->audio_index)
			p->format->streams[i]->discard = AVDISCARD_ALL;
	p->start = p->format->start_time != AV_NOPTS_VALUE ?
			   p->format->start_time / (double)AV_TIME_BASE :
			   0;
	return TRUE;
}

static gboolean open_streams(LinePlayer *p)
{
	gboolean hardware = g_strcmp0(g_getenv("LINE_VIDEO_HWDEC"), "0");

	if (p->video_index >= 0) {
		AVStream *st = p->format->streams[p->video_index];

		p->video = open_decoder(p, st, hardware);
		if (!p->video && hardware)
			p->video = open_decoder(p, st, FALSE);
		if (!p->video)
			p->video_index = -1;
		else {
			p->time_base[0] = av_q2d(st->time_base);
			p->rotation = display_rotation(st);
			output_size(p, p->video->width, p->video->height);
		}
	}
	if (p->audio_index >= 0) {
		AVStream *st = p->format->streams[p->audio_index];

		p->sound = open_decoder(p, st, FALSE);
		if (p->sound &&
		    swr_alloc_set_opts2(
			    &p->swr, &(AVChannelLayout)AV_CHANNEL_LAYOUT_STEREO,
			    AV_SAMPLE_FMT_S16, RATE, &p->sound->ch_layout,
			    p->sound->sample_fmt, p->sound->sample_rate, 0,
			    NULL) >= 0 &&
		    swr_init(p->swr) >= 0)
			p->time_base[1] = av_q2d(st->time_base);
		else {
			avcodec_free_context(&p->sound);
			p->audio_index = -1;
		}
	}
	if (p->video_index < 0 && p->audio_index < 0)
		return FALSE;
	name_decoder(p);
	if (g_strcmp0(g_getenv("LINE_DEBUG_MEDIA"), "1") == 0)
		g_printerr(
			"media-player: video=%s %ux%u rotation=%u audio=%d\n",
			p->video ? p->decoder_name : "none", p->out_w, p->out_h,
			p->rotation, p->sound != NULL);
	return TRUE;
}

static double frame_time(LinePlayer *p, const AVFrame *f, int kind)
{
	int64_t ts = f->best_effort_timestamp;

	if (ts == AV_NOPTS_VALUE)
		ts = f->pts;
	return ts == AV_NOPTS_VALUE ? NAN : ts * p->time_base[kind] - p->start;
}

/* Lock held. Start the clock once the first picture or sound is ready. */
static void preroll(LinePlayer *p, double pts)
{
	if (p->prerolled)
		return;
	p->prerolled = TRUE;
	p->ready = TRUE;
	if (isfinite(pts) && pts > p->base_pts)
		p->base_pts = pts;
	p->base_time = g_get_monotonic_time();
	if (p->audio && !p->paused)
		SDL_PauseAudioDevice(p->audio, 0);
	g_cond_broadcast(&p->cond);
}

static GBytes *convert_picture(LinePlayer *p, AVFrame *f)
{
	AVFrame *src = f;

	if (f->format == p->hw_format && p->hw) {
		av_frame_unref(p->transfer);
		if (av_hwframe_transfer_data(p->transfer, f, 0) < 0)
			return NULL;
		src = p->transfer;
	}
	p->sws = sws_getCachedContext(p->sws, src->width, src->height,
				      src->format, p->out_w, p->out_h,
				      AV_PIX_FMT_YUV420P, SWS_BILINEAR, NULL,
				      NULL, NULL);
	if (!p->sws)
		return NULL;
	/* The presenters expect BT.601 with limited range, as camera video. */
	int space = src->colorspace == AVCOL_SPC_BT709	    ? SWS_CS_ITU709 :
		    src->colorspace == AVCOL_SPC_BT2020_NCL ? SWS_CS_BT2020 :
							      SWS_CS_ITU601;
	int full = src->color_range == AVCOL_RANGE_JPEG ||
		   src->format == AV_PIX_FMT_YUVJ420P;

	sws_setColorspaceDetails(p->sws, sws_getCoefficients(space), full,
				 sws_getCoefficients(SWS_CS_ITU601), 0, 0,
				 1 << 16, 1 << 16);
	gsize size = line_camera_i420_size(p->out_w, p->out_h);
	guint8 *pixels = g_try_malloc(size);
	struct line_camera_frame out;

	if (!pixels)
		return NULL;
	line_camera_i420_frame(&out, pixels, p->out_w, p->out_h);
	uint8_t *planes[4] = { (uint8_t *)out.plane[0], (uint8_t *)out.plane[1],
			       (uint8_t *)out.plane[2], NULL };
	int strides[4] = { out.stride[0], out.stride[1], out.stride[2], 0 };

	if (sws_scale(p->sws, (const uint8_t *const *)src->data, src->linesize,
		      0, src->height, planes, strides) != (int)p->out_h) {
		g_free(pixels);
		return NULL;
	}
	return g_bytes_new_take(pixels, size);
}

/* Lock held: wait while the queue is full, unless something else is due. */
static gboolean wait_for_room(LinePlayer *p)
{
	while (!p->quit && !p->seek_pending && p->count == QUEUE)
		g_cond_wait(&p->cond, &p->lock);
	return !p->quit && !p->seek_pending;
}

static void queue_picture(LinePlayer *p, AVFrame *f)
{
	double pts = frame_time(p, f, 0);

	if (isfinite(pts) && pts < p->drop_before - 0.001)
		return;
	GBytes *pixels = convert_picture(p, f);

	if (!pixels)
		return;
	p->any_picture = TRUE;
	g_mutex_lock(&p->lock);
	if (!wait_for_room(p)) {
		g_mutex_unlock(&p->lock);
		g_bytes_unref(pixels);
		return;
	}
	if (!isfinite(pts))
		pts = p->count ?
			      p->queue[(p->head + p->count - 1) % QUEUE].pts :
			      p->base_pts;
	p->queue[(p->head + p->count) % QUEUE] = (struct frame){ pixels, pts };
	p->count++;
	preroll(p, pts);
	g_cond_broadcast(&p->cond);
	g_mutex_unlock(&p->lock);
}

static void scale_samples(int16_t *s, gsize n, double gain)
{
	if (gain >= 0.999)
		return;
	int q = (int)lround(gain * 32768);

	for (gsize i = 0; i < n; i++)
		s[i] = (int16_t)((s[i] * q) / 32768);
}

static void queue_sound(LinePlayer *p, AVFrame *f)
{
	double pts = frame_time(p, f, 1);
	int room = swr_get_out_samples(p->swr, f->nb_samples);

	if (room <= 0)
		return;
	g_autofree int16_t *out = g_try_malloc((gsize)room * CHANNELS * 2);
	uint8_t *planes[1] = { (uint8_t *)out };

	if (!out)
		return;
	int got = swr_convert(p->swr, planes, room,
			      (const uint8_t **)f->extended_data,
			      f->nb_samples);
	if (got <= 0)
		return;
	if (!p->audio) {
		/* No sound device: sound-only clips still run their clock. */
		g_mutex_lock(&p->lock);
		if (p->video_index < 0)
			preroll(p, pts);
		g_mutex_unlock(&p->lock);
		return;
	}
	gsize bytes = (gsize)got * CHANNELS * 2, skip = 0;
	double length = got / (double)RATE;

	if (isfinite(pts) && pts + length < p->drop_before)
		return;
	g_mutex_lock(&p->lock);
	/* Leave the device about AUDIO_AHEAD seconds of sound. */
	while (!p->quit && !p->seek_pending &&
	       SDL_GetQueuedAudioSize(p->audio) >
		       (p->prerolled ? AUDIO_AHEAD : AUDIO_PREROLL) *
			       BYTES_PER_SECOND) {
		gint64 until = g_get_monotonic_time() + 10000;

		g_cond_wait_until(&p->cond, &p->lock, until);
	}
	if (p->quit || p->seek_pending) {
		g_mutex_unlock(&p->lock);
		return;
	}
	if (p->video_index < 0)
		preroll(p, pts);
	double gain = p->muted ? 0 : p->volume;
	double queued =
		SDL_GetQueuedAudioSize(p->audio) / (double)BYTES_PER_SECOND;
	/*
	 * Keep sound on the picture clock. Positive drift means this frame
	 * would play late, after a seek or a cleared queue it would play early.
	 */
	double drift = isfinite(pts) ? position(p, g_get_monotonic_time()) +
					       queued - pts :
				       0;

	g_mutex_unlock(&p->lock);
	if (drift > 0.08) {
		skip = MIN(bytes, (gsize)(drift * RATE) * CHANNELS * 2);
	} else if (drift < -0.04) {
		gsize pad = (gsize)(MIN(-drift, 1.0) * RATE) * CHANNELS * 2;
		g_autofree guint8 *silence = g_malloc0(pad);

		SDL_QueueAudio(p->audio, silence, pad);
	}
	scale_samples(out, bytes / 2, gain);
	if (bytes > skip)
		SDL_QueueAudio(p->audio, (guint8 *)out + skip, bytes - skip);
}

/* Decode errors before the first picture switch to software decoding. */
static gboolean software_fallback(LinePlayer *p)
{
	if (!p->hw || p->any_picture)
		return FALSE;
	AVStream *st = p->format->streams[p->video_index];

	avcodec_free_context(&p->video);
	av_buffer_unref(&p->hw);
	p->hw_format = AV_PIX_FMT_NONE;
	p->video = open_decoder(p, st, FALSE);
	name_decoder(p);
	if (!p->video)
		return FALSE;
	if (g_strcmp0(g_getenv("LINE_DEBUG_MEDIA"), "1") == 0)
		g_printerr("media-player: hardware decoding failed\n");
	g_mutex_lock(&p->lock);
	p->seek_pending = TRUE;
	p->seek_to = p->base_pts;
	g_mutex_unlock(&p->lock);
	return TRUE;
}

static void drain(LinePlayer *p, AVCodecContext *c, int kind)
{
	int ret;

	while ((ret = avcodec_receive_frame(c, p->frame)) >= 0) {
		if (kind == 0)
			queue_picture(p, p->frame);
		else
			queue_sound(p, p->frame);
		av_frame_unref(p->frame);
	}
	if (ret != AVERROR(EAGAIN) && ret != AVERROR_EOF && kind == 0)
		software_fallback(p);
}

static void decode(LinePlayer *p, AVCodecContext *c, const AVPacket *pkt,
		   int kind)
{
	int ret = avcodec_send_packet(c, pkt);

	if (ret == AVERROR(EAGAIN)) {
		drain(p, c, kind);
		ret = avcodec_send_packet(c, pkt);
	}
	if (ret < 0 && ret != AVERROR_EOF && kind == 0 && software_fallback(p))
		return;
	drain(p, c, kind);
}

/* Lock held on entry and exit. */
static void do_seek(LinePlayer *p)
{
	double target = CLAMP(p->seek_to, 0,
			      p->duration > 0 ? p->duration : G_MAXDOUBLE);

	p->seek_pending = FALSE;
	for (; p->count; p->count--, p->head = (p->head + 1) % QUEUE)
		g_clear_pointer(&p->queue[p->head].pixels, g_bytes_unref);
	p->head = 0;
	if (p->audio) {
		SDL_PauseAudioDevice(p->audio, 1);
		SDL_ClearQueuedAudio(p->audio);
	}
	p->base_pts = target;
	p->prerolled = p->eof = p->ended = FALSE;
	p->show_one = TRUE;
	g_cond_broadcast(&p->cond);
	g_mutex_unlock(&p->lock);
	int64_t ts = (int64_t)((target + p->start) * AV_TIME_BASE);

	avformat_seek_file(p->format, -1, INT64_MIN, ts, ts, 0);
	if (p->video)
		avcodec_flush_buffers(p->video);
	if (p->sound) {
		avcodec_flush_buffers(p->sound);
		swr_close(p->swr);
		swr_init(p->swr);
	}
	p->drop_before = target;
	g_mutex_lock(&p->lock);
}

static gpointer decode_thread(gpointer data)
{
	LinePlayer *p = data;

	if (!open_input(p) || !open_streams(p)) {
		static const char nothing[] =
			"This video has no picture or sound that Avernella can play.";

		fail(p, p->format && p->video_index < 0 && p->audio_index < 0 ?
				nothing :
				"Could not open this video.");
		return NULL;
	}
	g_mutex_lock(&p->lock);
	p->duration = p->format->duration > 0 ?
			      p->format->duration / (double)AV_TIME_BASE :
			      0;
	g_mutex_unlock(&p->lock);
	wake(p);
	for (;;) {
		g_mutex_lock(&p->lock);
		while (!p->quit && !p->seek_pending && p->eof)
			g_cond_wait(&p->cond, &p->lock);
		if (p->seek_pending)
			do_seek(p);
		gboolean quit = p->quit;

		g_mutex_unlock(&p->lock);
		if (quit)
			break;
		int ret = av_read_frame(p->format, p->packet);

		if (ret < 0) {
			/* End of the file: flush the decoders. */
			if (p->video)
				decode(p, p->video, NULL, 0);
			if (p->sound)
				decode(p, p->sound, NULL, 1);
			g_mutex_lock(&p->lock);
			if (!p->seek_pending) {
				p->eof = TRUE;
				/* A clip shorter than its first picture. */
				preroll(p, p->base_pts);
			}
			g_cond_broadcast(&p->cond);
			g_mutex_unlock(&p->lock);
			continue;
		}
		if (p->packet->stream_index == p->video_index)
			decode(p, p->video, p->packet, 0);
		else if (p->packet->stream_index == p->audio_index)
			decode(p, p->sound, p->packet, 1);
		av_packet_unref(p->packet);
	}
	return NULL;
}

/* Lock held. */
static void show(LinePlayer *p, struct frame *f)
{
	g_clear_pointer(&p->shown.pixels, g_bytes_unref);
	p->shown = (struct line_player_picture){
		.pixels = f->pixels,
		.width = p->out_w,
		.height = p->out_h,
		.rotation = p->rotation,
		.serial = p->shown.serial + 1,
	};
	f->pixels = NULL;
}

static gpointer clock_thread(gpointer data)
{
	LinePlayer *p = data;
	gint64 tick = 0;

	g_mutex_lock(&p->lock);
	while (!p->quit) {
		gint64 now = g_get_monotonic_time(), until = now + TICK_US;
		gboolean changed = FALSE;

		if (p->count && (p->show_one || (p->prerolled && !p->paused))) {
			struct frame *f = &p->queue[p->head];
			double at = position(p, now);

			if (p->show_one || f->pts <= at + 0.002) {
				gboolean late = !p->show_one && p->count > 1 &&
						f->pts < at - LATE_DROP;

				if (!late)
					show(p, f);
				g_clear_pointer(&f->pixels, g_bytes_unref);
				p->head = (p->head + 1) % QUEUE;
				p->count--;
				p->show_one = FALSE;
				g_cond_broadcast(&p->cond);
				changed = !late;
				until = now;
			} else {
				until = now + MIN((gint64)((f->pts - at) * 1e6),
						  TICK_US);
			}
		} else if (p->eof && !p->count && p->prerolled && !p->ended &&
			   !p->paused &&
			   (!p->audio || !SDL_GetQueuedAudioSize(p->audio))) {
			p->base_pts = MAX(position(p, now), p->duration);
			p->ended = TRUE;
			changed = TRUE;
		}
		if (p->prerolled && !p->paused && !p->ended &&
		    now - tick >= TICK_US) {
			tick = now;
			changed = TRUE;
		}
		if (changed) {
			g_mutex_unlock(&p->lock);
			wake(p);
			g_mutex_lock(&p->lock);
			continue;
		}
		if (until > now)
			g_cond_wait_until(&p->cond, &p->lock, until);
	}
	g_mutex_unlock(&p->lock);
	return NULL;
}

static gboolean open_audio(LinePlayer *p)
{
	SDL_AudioSpec want = { .freq = RATE,
			       .format = AUDIO_S16SYS,
			       .channels = CHANNELS,
			       .samples = 1024 };

	p->audio_init = SDL_InitSubSystem(SDL_INIT_AUDIO) == 0;
	if (!p->audio_init)
		return FALSE;
	p->audio = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
	return p->audio != 0;
}

static gboolean playable_fd(int fd)
{
	struct stat st;
	int flags = fcntl(fd, F_GETFL);

	return flags >= 0 && !(flags & O_PATH) &&
	       (flags & O_ACCMODE) == O_RDONLY && !fstat(fd, &st) &&
	       S_ISREG(st.st_mode) && st.st_size > 0 &&
	       st.st_size <= LINE_MEDIA_LIMIT;
}

LinePlayer *line_player_open(int fd, guint gpu_vendor,
			     void (*wake_ui)(gpointer), gpointer data,
			     GError **error)
{
	if (fd < 0 || !playable_fd(fd)) {
		if (fd >= 0)
			close(fd);
		g_set_error_literal(
			error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"Choose a readable attachment up to 64 MiB.");
		return NULL;
	}
	LinePlayer *p = g_new0(LinePlayer, 1);

	/* Read from offset zero through a private file description. */
	g_autofree char *self = g_strdup_printf("/proc/self/fd/%d", fd);

	p->fd = open(self, O_RDONLY | O_CLOEXEC);
	if (p->fd < 0)
		p->fd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
	close(fd);
	if (p->fd >= 0)
		lseek(p->fd, 0, SEEK_SET);
	p->vendor = gpu_vendor;
	p->wake = wake_ui;
	p->data = data;
	p->volume = 1;
	p->video_index = p->audio_index = -1;
	p->hw_format = AV_PIX_FMT_NONE;
	g_mutex_init(&p->lock);
	g_cond_init(&p->cond);
	p->frame = av_frame_alloc();
	p->transfer = av_frame_alloc();
	p->packet = av_packet_alloc();
	if (p->fd < 0 || !p->frame || !p->transfer || !p->packet) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
				    "Could not start the video player.");
		line_player_free(p);
		return NULL;
	}
	/* Without a sound device the picture still plays. */
	if (!open_audio(p) && g_strcmp0(g_getenv("LINE_DEBUG_MEDIA"), "1") == 0)
		g_printerr("media-player: no audio device: %s\n",
			   SDL_GetError());
	p->decoder = g_thread_try_new("line-player", decode_thread, p, error);
	p->clock = p->decoder ? g_thread_try_new("line-player-clock",
						 clock_thread, p, error) :
				NULL;
	if (!p->clock) {
		line_player_free(p);
		return NULL;
	}
	return p;
}

void line_player_free(LinePlayer *p)
{
	if (!p)
		return;
	g_mutex_lock(&p->lock);
	p->quit = TRUE;
	g_cond_broadcast(&p->cond);
	g_mutex_unlock(&p->lock);
	if (p->decoder)
		g_thread_join(p->decoder);
	if (p->clock)
		g_thread_join(p->clock);
	if (p->audio)
		SDL_CloseAudioDevice(p->audio);
	if (p->audio_init)
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
	for (int i = 0; i < QUEUE; i++)
		g_clear_pointer(&p->queue[i].pixels, g_bytes_unref);
	g_clear_pointer(&p->shown.pixels, g_bytes_unref);
	avcodec_free_context(&p->video);
	avcodec_free_context(&p->sound);
	av_buffer_unref(&p->hw);
	sws_freeContext(p->sws);
	swr_free(&p->swr);
	av_frame_free(&p->frame);
	av_frame_free(&p->transfer);
	av_packet_free(&p->packet);
	avformat_close_input(&p->format);
	if (p->io) {
		av_freep(&p->io->buffer);
		avio_context_free(&p->io);
	}
	if (p->fd >= 0)
		close(p->fd);
	g_free(p->error);
	g_mutex_clear(&p->lock);
	g_cond_clear(&p->cond);
	g_free(p);
}

void line_player_set_paused(LinePlayer *p, gboolean paused)
{
	g_mutex_lock(&p->lock);
	if (p->ended && !paused) {
		/* Play again from the start. */
		p->seek_pending = TRUE;
		p->seek_to = 0;
	} else if (paused != p->paused) {
		gint64 now = g_get_monotonic_time();

		p->base_pts = position(p, now);
		p->base_time = now;
	}
	p->paused = paused;
	if (p->audio && p->prerolled)
		SDL_PauseAudioDevice(p->audio, paused);
	g_cond_broadcast(&p->cond);
	g_mutex_unlock(&p->lock);
	wake(p);
}

void line_player_seek(LinePlayer *p, double seconds)
{
	g_mutex_lock(&p->lock);
	p->seek_pending = TRUE;
	p->seek_to = MAX(0, seconds);
	p->base_pts = p->duration > 0 ? CLAMP(seconds, 0, p->duration) :
					MAX(0, seconds);
	p->ended = FALSE;
	g_cond_broadcast(&p->cond);
	g_mutex_unlock(&p->lock);
	wake(p);
}

void line_player_set_volume(LinePlayer *p, double volume, gboolean muted)
{
	g_mutex_lock(&p->lock);
	gboolean quieter = (muted && !p->muted) || volume < p->volume - 0.2;

	p->volume = CLAMP(volume, 0, 1);
	p->muted = muted;
	/* Silence the queued sound now; the clock pads the gap. */
	if (quieter && p->audio)
		SDL_ClearQueuedAudio(p->audio);
	g_cond_broadcast(&p->cond);
	g_mutex_unlock(&p->lock);
}

void line_player_status(LinePlayer *p, struct line_player_status *out)
{
	g_mutex_lock(&p->lock);
	*out = (struct line_player_status){
		.position = position(p, g_get_monotonic_time()),
		.duration = p->duration,
		.paused = p->paused,
		.ended = p->ended,
		.video = p->video_index >= 0,
		.audio = p->audio_index >= 0 && p->audio,
		.ready = p->ready,
		.decoder = p->decoder_name,
		.error = g_strdup(p->error),
	};
	if (out->duration > 0)
		out->position = MIN(out->position, out->duration);
	g_mutex_unlock(&p->lock);
}

gboolean line_player_take_picture(LinePlayer *p, uint64_t seen,
				  struct line_player_picture *out)
{
	gboolean fresh;

	g_mutex_lock(&p->lock);
	fresh = p->shown.pixels && p->shown.serial != seen;
	if (fresh) {
		*out = p->shown;
		out->pixels = g_bytes_ref(p->shown.pixels);
	}
	g_mutex_unlock(&p->lock);
	return fresh;
}
