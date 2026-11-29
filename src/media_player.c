// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * The in-app video player on libmpv. mpv demuxes, decodes, plays the sound
 * and keeps the picture in step with it exactly as the mpv player does. Its
 * software renderer draws each frame as RGB into memory at the video's
 * display size within the presenters' 1920 x 1080 limit, turned into the
 * BT.601 I420 the call-video presenters take (camera_pixels.c). mpv does
 * not turn phone clips (its software renderer asserts on some, as libmpv
 * 0.41 does): the file's rotation goes to the presenters, which turn the
 * picture on the GPU as they do for call video.
 *
 * Threads follow libmpv's render API rules: mpv runs its own threads; an
 * event thread waits in mpv_wait_event(); a render thread calls only the
 * mpv_render_* functions. The UI thread sends asynchronous commands. No
 * thread calls mpv while it holds p->lock.
 */
#include "media_player.h"
#include "camera.h"
#include "media.h"
#include <fcntl.h>
#include <gio/gio.h>
#include <math.h>
#include <mpv/client.h>
#include <mpv/render.h>
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* A seek that never finishes stops holding the position after this. */
#define SEEK_HOLD_US (2 * G_USEC_PER_SEC)

enum watch {
	WATCH_TIME = 1,
	WATCH_DURATION,
	WATCH_PAUSE,
	WATCH_EOF,
	WATCH_PICTURE,
	WATCH_HWDEC,
	WATCH_AUDIO,
	WATCH_ROTATION
};

struct line_player {
	int fd;
	mpv_handle *mpv;
	mpv_render_context *render;
	void (*wake)(gpointer data);
	gpointer data;
	GThread *events, *renderer;

	/* Render thread only */
	guint8 *rgb;
	gsize rgb_size;

	GMutex lock;
	GCond cond;
	/* Under lock */
	gboolean quit, redraw, paused, ended, video, audio, ready;
	unsigned int out_w, out_h, rotation;
	double position, duration;
	gint64 seek_until; /* time-pos is stale until the seek lands */
	const char *decoder;
	char *error;
	struct line_player_picture shown;
};

static gboolean debug_media(void)
{
	return g_strcmp0(g_getenv("LINE_DEBUG_MEDIA"), "1") == 0;
}

/*
 * libmpv is opened at run time, so a build with the player still starts
 * where libmpv is missing (the Flatpak runtime has none) and plays video
 * in an ffplay window instead. It is never closed: libraries stay mapped
 * once loaded, as the memory hardening expects.
 */
static struct {
	/* Each has the type of the libmpv function it points to. */
	__typeof__(mpv_command_async) *command_async;
	__typeof__(mpv_create) *create;
	__typeof__(mpv_error_string) *error_string;
	__typeof__(mpv_initialize) *initialize;
	__typeof__(mpv_observe_property) *observe_property;
	__typeof__(mpv_render_context_create) *render_context_create;
	__typeof__(mpv_render_context_free) *render_context_free;
	__typeof__(mpv_render_context_render) *render_context_render;
	__typeof__(mpv_render_context_set_update_callback) *set_update;
	__typeof__(mpv_render_context_update) *render_context_update;
	__typeof__(mpv_request_log_messages) *request_log_messages;
	__typeof__(mpv_set_option_string) *set_option_string;
	__typeof__(mpv_set_property_async) *set_property_async;
	__typeof__(mpv_terminate_destroy) *terminate_destroy;
	__typeof__(mpv_wait_event) *wait_event;
	__typeof__(mpv_wakeup) *wakeup;
} api;

static gpointer load_mpv(gpointer unused)
{
	static const char *const names[] = {
		"mpv_command_async",
		"mpv_create",
		"mpv_error_string",
		"mpv_initialize",
		"mpv_observe_property",
		"mpv_render_context_create",
		"mpv_render_context_free",
		"mpv_render_context_render",
		"mpv_render_context_set_update_callback",
		"mpv_render_context_update",
		"mpv_request_log_messages",
		"mpv_set_option_string",
		"mpv_set_property_async",
		"mpv_terminate_destroy",
		"mpv_wait_event",
		"mpv_wakeup",
	};
	void **slots = (void **)&api;
	void *lib = dlopen("libmpv.so.2", RTLD_NOW | RTLD_LOCAL);
	void *symbol = lib ? dlsym(lib, "mpv_client_api_version") : NULL;
	unsigned long (*version)(void) = NULL;

	/* POSIX's way to turn dlsym()'s object pointer into a function. */
	memcpy(&version, &symbol, sizeof(symbol));
	(void)unused;
	G_STATIC_ASSERT(sizeof(api) == sizeof(void *) * G_N_ELEMENTS(names));
	if (!version || version() >> 16 != 2)
		goto missing;
	for (gsize i = 0; i < G_N_ELEMENTS(names); i++) {
		slots[i] = dlsym(lib, names[i]);
		if (!slots[i])
			goto missing;
	}
	return GINT_TO_POINTER(TRUE);
missing:
	if (debug_media())
		g_printerr("media-player: no libmpv.so.2 (%s)\n",
			   lib ? "wrong version" : dlerror());
	memset(&api, 0, sizeof(api));
	return GINT_TO_POINTER(FALSE);
}

gboolean line_player_available(void)
{
	static GOnce once = G_ONCE_INIT;

	return GPOINTER_TO_INT(g_once(&once, load_mpv, NULL));
}

static void wake(LinePlayer *p)
{
	if (p->wake)
		p->wake(p->data);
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

/* Fit the picture inside the presenters' limit: 1920 × 1080 pixels. */
static void output_size(LinePlayer *p, gint64 w, gint64 h)
{
	double scale = 1;

	if (w <= 0 || h <= 0) {
		p->out_w = p->out_h = 0;
		return;
	}
	if (w > 1920)
		scale = 1920.0 / w;
	if (h * scale > 1920)
		scale = 1920.0 / h;
	if ((double)w * h * scale * scale > 1920.0 * 1080)
		scale = sqrt(1920.0 * 1080 / ((double)w * h));
	p->out_w = MAX(2u, (unsigned int)(w * scale) & ~1u);
	p->out_h = MAX(2u, (unsigned int)(h * scale) & ~1u);
}

static void on_update(void *data)
{
	LinePlayer *p = data;

	g_mutex_lock(&p->lock);
	p->redraw = TRUE;
	g_cond_signal(&p->cond);
	g_mutex_unlock(&p->lock);
}

/* Render thread. Draws the current frame and publishes it as I420. */
static void draw_frame(LinePlayer *p, unsigned int w, unsigned int h,
		       unsigned int rotation)
{
	size_t stride = ((gsize)w * 4 + 63) & ~(gsize)63;
	gsize need = stride * h;

	if (p->rgb_size < need) {
		free(p->rgb);
		p->rgb_size = 0;
		if (posix_memalign((void **)&p->rgb, 64, need)) {
			p->rgb = NULL;
			return;
		}
		p->rgb_size = need;
	}
	int size[2] = { (int)w, (int)h };
	mpv_render_param params[] = {
		{ MPV_RENDER_PARAM_SW_SIZE, size },
		{ MPV_RENDER_PARAM_SW_FORMAT, "bgr0" },
		{ MPV_RENDER_PARAM_SW_STRIDE, &stride },
		{ MPV_RENDER_PARAM_SW_POINTER, p->rgb },
		{ MPV_RENDER_PARAM_INVALID, NULL },
	};

	if (api.render_context_render(p->render, params) < 0)
		return;
	/* "bgr0" is native-endian XRGB8888 on little-endian machines. */
	gsize luma = (gsize)w * h, chroma = luma / 4;
	guint8 *yuv = g_try_malloc(luma + 2 * chroma);

	if (!yuv)
		return;
	line_camera_xrgb_to_i420(p->rgb, stride, w, h, yuv);
	g_mutex_lock(&p->lock);
	g_clear_pointer(&p->shown.pixels, g_bytes_unref);
	p->shown.pixels = g_bytes_new_take(yuv, luma + 2 * chroma);
	p->shown.width = w;
	p->shown.height = h;
	p->shown.rotation = rotation;
	p->shown.serial++;
	p->ready = TRUE;
	g_mutex_unlock(&p->lock);
	wake(p);
}

static gpointer render_thread(gpointer data)
{
	LinePlayer *p = data;

	g_mutex_lock(&p->lock);
	while (!p->quit) {
		if (!p->redraw) {
			g_cond_wait(&p->cond, &p->lock);
			continue;
		}
		p->redraw = FALSE;
		unsigned int w = p->out_w, h = p->out_h, turn = p->rotation;

		g_mutex_unlock(&p->lock);
		uint64_t flags = api.render_context_update(p->render);

		if ((flags & MPV_RENDER_UPDATE_FRAME) && w && h)
			draw_frame(p, w, h, turn);
		g_mutex_lock(&p->lock);
	}
	g_mutex_unlock(&p->lock);
	return NULL;
}

static gint64 node_int(const mpv_node *map, const char *key)
{
	if (map->format != MPV_FORMAT_NODE_MAP)
		return 0;
	for (int i = 0; i < map->u.list->num; i++) {
		const mpv_node *v = &map->u.list->values[i];

		if (!strcmp(map->u.list->keys[i], key) &&
		    v->format == MPV_FORMAT_INT64)
			return v->u.int64;
	}
	return 0;
}

static const char *decoder_name(const char *hwdec)
{
	if (!hwdec)
		return "software";
	if (strstr(hwdec, "vaapi"))
		return "vaapi";
	if (strstr(hwdec, "nvdec") || strstr(hwdec, "cuda"))
		return "cuda";
	return "software";
}

/* Event thread, lock held. */
static void property_changed(LinePlayer *p, const mpv_event_property *prop,
			     guint64 what)
{
	gboolean have = prop->format != MPV_FORMAT_NONE && prop->data;
	gint64 now = g_get_monotonic_time();

	switch (what) {
	case WATCH_TIME:
		/*
		 * Paused, the position stays where the pause or seek put
		 * it: mpv may still report a frame from before the pause.
		 */
		if (have && now >= p->seek_until && !p->paused)
			p->position = MAX(0, *(double *)prop->data);
		break;
	case WATCH_DURATION:
		p->duration = have ? MAX(0, *(double *)prop->data) : 0;
		break;
	case WATCH_PAUSE:
		if (have)
			p->paused = *(int *)prop->data;
		break;
	case WATCH_EOF:
		p->ended = have && *(int *)prop->data;
		if (p->ended && p->duration > 0)
			p->position = p->duration;
		break;
	case WATCH_PICTURE: {
		const mpv_node *node = have ? prop->data : NULL;
		gint64 w = node ? node_int(node, "dw") : 0;
		gint64 h = node ? node_int(node, "dh") : 0;

		/* Not turned: the presenters apply p->rotation. */
		output_size(p, w, h);
		p->video = p->out_w > 0;
		p->redraw = TRUE;
		g_cond_broadcast(&p->cond);
		if (p->video && debug_media())
			g_printerr(
				"media-player: mpv video=%s %ux%u rotation=%u\n",
				p->decoder, p->out_w, p->out_h, p->rotation);
		break;
	}
	case WATCH_HWDEC:
		p->decoder = decoder_name(have ? *(char **)prop->data : NULL);
		break;
	case WATCH_AUDIO:
		p->audio = have && strcmp(*(char **)prop->data, "no");
		break;
	case WATCH_ROTATION: {
		/* Clockwise, as the presenters take it. */
		gint64 turn = have ? *(gint64 *)prop->data : 0;

		p->rotation =
			(unsigned int)(((turn % 360 + 360) % 360) / 90 * 90);
		p->redraw = TRUE;
		g_cond_broadcast(&p->cond);
		break;
	}
	default:
		break;
	}
}

/* Event thread, lock held. */
static void file_ended(LinePlayer *p, const mpv_event_end_file *end)
{
	if (end->reason != MPV_END_FILE_REASON_ERROR || p->error)
		return;
	p->error = g_strdup(
		end->error == MPV_ERROR_NOTHING_TO_PLAY ?
			"This video has no picture or sound that Avernella can play." :
			"Could not open this video.");
	if (debug_media())
		g_printerr("media-player: mpv: %s\n",
			   api.error_string(end->error));
}

static gpointer event_thread(gpointer data)
{
	LinePlayer *p = data;

	for (;;) {
		mpv_event *e = api.wait_event(p->mpv, -1);

		if (e->event_id == MPV_EVENT_SHUTDOWN)
			break;
		if (e->event_id == MPV_EVENT_LOG_MESSAGE) {
			const mpv_event_log_message *log = e->data;

			g_printerr("media-player: mpv %s: %s", log->prefix,
				   log->text);
			continue;
		}
		g_mutex_lock(&p->lock);
		if (p->quit) {
			g_mutex_unlock(&p->lock);
			break;
		}
		switch (e->event_id) {
		case MPV_EVENT_PROPERTY_CHANGE:
			property_changed(p, e->data, e->reply_userdata);
			break;
		case MPV_EVENT_END_FILE:
			file_ended(p, e->data);
			break;
		case MPV_EVENT_PLAYBACK_RESTART:
			p->seek_until = 0;
			/* Sound alone is ready once it plays. */
			if (!p->video)
				p->ready = TRUE;
			break;
		default:
			break;
		}
		g_mutex_unlock(&p->lock);
		if (e->event_id != MPV_EVENT_NONE)
			wake(p);
	}
	return NULL;
}

/*
 * mpv as a plain embedded decoder: no configuration files, scripts, Lua
 * (whose JIT the memory hardening refuses), OSD, key bindings, external
 * files or references to other files and URLs.
 */
static void set_options(mpv_handle *mpv, guint gpu_vendor)
{
	static const char *const options[][2] = {
		{ "config", "no" },
		{ "load-scripts", "no" },
		{ "osc", "no" },
		{ "ytdl", "no" },
		{ "load-stats-overlay", "no" },
		{ "load-console", "no" },
		{ "load-auto-profiles", "no" },
		{ "load-select", "no" },
		{ "load-commands", "no" },
		{ "load-positioning", "no" },
		{ "load-context-menu", "no" },
		{ "input-default-bindings", "no" },
		{ "input-vo-keyboard", "no" },
		{ "terminal", "no" },
		{ "msg-level", "all=no" },
		{ "osd-level", "0" },
		{ "resume-playback", "no" },
		{ "save-position-on-quit", "no" },
		{ "access-references", "no" },
		{ "load-unsafe-playlists", "no" },
		{ "sub-auto", "no" },
		{ "audio-file-auto", "no" },
		{ "cover-art-auto", "no" },
		{ "vo", "libmpv" },
		{ "keep-open", "yes" },
		{ "keep-open-pause", "no" },
		{ "video-rotate", "no" },
		{ "audio-client-name", "Avernella" },
		{ "title", "Avernella video" },
	};

	for (gsize i = 0; i < G_N_ELEMENTS(options); i++)
		api.set_option_string(mpv, options[i][0], options[i][1]);
	/*
	 * Copy-back decoding: frames come to memory for the renderer. mpv's
	 * auto modes also try FFmpeg's Vulkan decoder, which creates a second
	 * VkDevice inside this process; implicit Vulkan layers (MangoHud) have
	 * crashed in it. Only VA-API and NVDEC are tried, the GPU's own first,
	 * then software. LINE_VIDEO_HWDEC=0 decodes in software; another value
	 * names mpv's decoder list, such as nvdec-copy or vaapi-copy.
	 */
	const char *hwdec = g_getenv("LINE_VIDEO_HWDEC");

	if (!hwdec || !*hwdec)
		hwdec = gpu_vendor == 0x10de ? "nvdec-copy,vaapi-copy" :
					       "vaapi-copy,nvdec-copy";
	else if (!strcmp(hwdec, "0"))
		hwdec = "no";
	/* mpv before 0.36 takes one decoder, not a list. */
	if (api.set_option_string(mpv, "hwdec", hwdec) < 0 &&
	    api.set_option_string(mpv, "hwdec",
				  strchr(hwdec, ',') ? "vaapi-copy" : "no") < 0)
		api.set_option_string(mpv, "hwdec", "no");
	api.set_option_string(mpv, "hwdec-software-fallback", "yes");
	/* Tests play without a sound card. */
	if (g_getenv("LINE_VIDEO_AO"))
		api.set_option_string(mpv, "ao", g_getenv("LINE_VIDEO_AO"));
}

static void watch(mpv_handle *mpv)
{
	api.observe_property(mpv, WATCH_TIME, "time-pos", MPV_FORMAT_DOUBLE);
	api.observe_property(mpv, WATCH_DURATION, "duration",
			     MPV_FORMAT_DOUBLE);
	api.observe_property(mpv, WATCH_PAUSE, "pause", MPV_FORMAT_FLAG);
	api.observe_property(mpv, WATCH_EOF, "eof-reached", MPV_FORMAT_FLAG);
	api.observe_property(mpv, WATCH_PICTURE, "video-out-params",
			     MPV_FORMAT_NODE);
	api.observe_property(mpv, WATCH_HWDEC, "hwdec-current",
			     MPV_FORMAT_STRING);
	api.observe_property(mpv, WATCH_AUDIO, "aid", MPV_FORMAT_STRING);
	api.observe_property(mpv, WATCH_ROTATION,
			     "current-tracks/video/demux-rotation",
			     MPV_FORMAT_INT64);
}

LinePlayer *line_player_open(int fd, guint gpu_vendor,
			     void (*wake_fn)(gpointer), gpointer data,
			     GError **error)
{
	LinePlayer *p;

	if (!line_player_available()) {
		if (fd >= 0)
			close(fd);
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
				    "Could not start the video player.");
		return NULL;
	}
	if (fd < 0 || !playable_fd(fd)) {
		if (fd >= 0)
			close(fd);
		g_set_error_literal(
			error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"Choose a readable attachment up to 64 MiB.");
		return NULL;
	}
	p = g_new0(LinePlayer, 1);
	g_mutex_init(&p->lock);
	g_cond_init(&p->cond);
	p->fd = fd;
	p->wake = wake_fn;
	p->data = data;
	p->decoder = "software";
	p->mpv = api.create();
	if (!p->mpv)
		goto failed;
	set_options(p->mpv, gpu_vendor);
	if (debug_media())
		api.request_log_messages(p->mpv, "warn");
	if (api.initialize(p->mpv) < 0)
		goto failed;
	mpv_render_param params[] = {
		{ MPV_RENDER_PARAM_API_TYPE, MPV_RENDER_API_TYPE_SW },
		{ MPV_RENDER_PARAM_INVALID, NULL },
	};

	if (api.render_context_create(&p->render, p->mpv, params) < 0)
		goto failed;
	api.set_update(p->render, on_update, p);
	watch(p->mpv);
	p->events = line_thread_new("line-player", event_thread, p,
				    LINE_STACK_SMALL, NULL);
	p->renderer = p->events ? line_thread_new("line-player-render",
						  render_thread, p,
						  LINE_STACK_MEDIA, NULL) :
				  NULL;
	if (!p->renderer)
		goto failed;
	g_autofree char *url = g_strdup_printf("fd://%d", fd);
	const char *load[3];

	load[0] = "loadfile";
	load[1] = url;
	load[2] = NULL;

	if (api.command_async(p->mpv, 0, load) < 0)
		goto failed;
	return p;
failed:
	g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
			    "Could not start the video player.");
	line_player_free(p);
	return NULL;
}

void line_player_free(LinePlayer *p)
{
	if (!p)
		return;
	g_mutex_lock(&p->lock);
	p->quit = TRUE;
	g_cond_broadcast(&p->cond);
	g_mutex_unlock(&p->lock);
	if (p->mpv)
		api.wakeup(p->mpv);
	if (p->events)
		g_thread_join(p->events);
	if (p->renderer)
		g_thread_join(p->renderer);
	if (p->render)
		api.render_context_free(p->render);
	if (p->mpv)
		api.terminate_destroy(p->mpv);
	free(p->rgb);
	g_clear_pointer(&p->shown.pixels, g_bytes_unref);
	if (p->fd >= 0)
		close(p->fd);
	g_free(p->error);
	g_mutex_clear(&p->lock);
	g_cond_clear(&p->cond);
	g_free(p);
}

static void seek_to(LinePlayer *p, double seconds)
{
	g_autofree char *at = g_strdup_printf("%.3f", MAX(0, seconds));
	const char *cmd[4];

	cmd[0] = "seek";
	cmd[1] = at;
	cmd[2] = "absolute+exact";
	cmd[3] = NULL;

	api.command_async(p->mpv, 0, cmd);
}

void line_player_set_paused(LinePlayer *p, gboolean paused)
{
	int flag = paused;

	g_mutex_lock(&p->lock);
	gboolean again = p->ended && !paused;

	p->paused = paused;
	if (again) {
		/* Play again from the start. */
		p->ended = FALSE;
		p->position = 0;
		p->seek_until = g_get_monotonic_time() + SEEK_HOLD_US;
	}
	g_mutex_unlock(&p->lock);
	if (again)
		seek_to(p, 0);
	api.set_property_async(p->mpv, 0, "pause", MPV_FORMAT_FLAG, &flag);
	wake(p);
}

void line_player_seek(LinePlayer *p, double seconds)
{
	g_mutex_lock(&p->lock);
	p->position = p->duration > 0 ? CLAMP(seconds, 0, p->duration) :
					MAX(0, seconds);
	p->ended = FALSE;
	p->seek_until = g_get_monotonic_time() + SEEK_HOLD_US;
	g_mutex_unlock(&p->lock);
	seek_to(p, seconds);
	wake(p);
}

void line_player_set_volume(LinePlayer *p, double volume, gboolean muted)
{
	/* mpv's volume is a percentage on a cubic curve, as Telegram's. */
	double percent = CLAMP(volume, 0, 1) * 100;
	int mute = muted;

	api.set_property_async(p->mpv, 0, "volume", MPV_FORMAT_DOUBLE,
			       &percent);
	api.set_property_async(p->mpv, 0, "mute", MPV_FORMAT_FLAG, &mute);
}

void line_player_status(LinePlayer *p, struct line_player_status *out)
{
	g_mutex_lock(&p->lock);
	*out = (struct line_player_status){
		.position = p->position,
		.duration = p->duration,
		.paused = p->paused,
		.ended = p->ended,
		.video = p->video,
		.audio = p->audio,
		.ready = p->ready,
		.decoder = p->decoder,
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
