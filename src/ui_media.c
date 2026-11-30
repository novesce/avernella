// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui_private.h"
#include "ui_theme.h"
#include "ui_gpu.h"
#include "ui_sounds.h"
#include "ui_profile.h"
#include "camera.h"
#include "ui_chat_lists.h"
#include "ui_emoji.h"
#include "ui_friends.h"
#include "ui_find.h"
#include "ui_chat_tools.h"
#include "ui_shared_content.h"
#include "ui_groups.h"
#include "ui_openchat.h"
#include "flex_asset.h"
#include <dlfcn.h>
#include <stdbool.h>
#include "qr_scan.h"
#include "ui_apng.h"
#include "ui_motion.h"
#include "ui_image_view.h"
#include "ui_pixels.h"
#include "screenshot.h"
#include "file_chooser.h"
#include "ui_window.h"
#include "clipboard_paste.h"
#include <gio/gio.h>
#include <glib/gstdio.h>
#include "media.h"
#include "media_io.h"
#include "video_play.h"
#include "video_poster.h"
#include "media_player_config.h"
#if LINE_MEDIA_PLAYER
#include "media_player.h"
#endif
#include <math.h>
#include "video_record.h"
#include <SDL_syswm.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <png.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <turbojpeg.h>
#include <unistd.h>
#include <webp/decode.h>

enum {
	THUMB_EDGE = 320,
	AVATAR_EDGE = 80,
	/*
	 * Flex and rich art: 640 logical px on the longest side, in device
	 * pixels, so cards stay sharp on scaled displays.
	 */
	FLEX_VIEW = 640,
	FLEX_MAX_EDGE = 2048,
	STICKER_EDGE = 144,
	EMOJI_EDGE = 64,
	CACHE_TARGET = 12 * 1024 * 1024,
	CACHE_BYTES = 32 * 1024 * 1024
};

enum media_mode {
	CLOSED,
	PICK,
	PREVIEW,
	VIEW,
	PLAY_VIDEO,
	MENU,
	REACT,
	UNSEND,
	REPLACE,
	CONFIRM_CALL,
	DIAL,
	CALL,
	CAMERA,
	RECORDING,
	EMOJI_PICKER
};

enum decode_role {
	THUMBNAIL,
	ORIGINAL,
	LOCAL,
	AVATAR,
	EMOJI,
	FLEX_IMAGE,
	FRIEND_QR,
	CLIPBOARD
};

struct file_item {
	char *name;
	gboolean dir;
};

enum thumbnail_state {
	THUMB_LOADING,
	THUMB_LOADING_AT_REFRESH,
	THUMB_SETTLED,
	THUMB_DOWNLOAD_FAILED,
};

struct media_thumbnail {
	cairo_surface_t *image;
	char *reason, *version;
	gsize bytes;
	guint serial, used, seen;
	gboolean sticker;
	enum thumbnail_state state;
};

struct decode_job {
	int fd;
	enum decode_role role;
	gboolean animate;
	int edge; /* longest side to keep, or 0 for the role's default */
	guint epoch, serial;
	GBytes *png;
	char *id, *reason;
	cairo_surface_t *image;
};

/* A decoder surface can be recycled once both the window and GPU retire it. */
struct dmabuf_lease {
	gatomicrefcount refs;
	int release_fd;
	struct gpu_dmabuf gpu;
};

static void hold_surface(void *data)
{
	struct dmabuf_lease *surface = data;

	g_atomic_ref_count_inc(&surface->refs);
}

static void drop_surface(void *data)
{
	struct dmabuf_lease *surface = data;

	if (g_atomic_ref_count_dec(&surface->refs)) {
		close(surface->gpu.fd);
		close(surface->release_fd);
		g_free(surface);
	}
}

struct call_picture {
	struct dmabuf_lease *dmabuf;
	void *pixels;
	gint64 decoded_at;
	uint64_t generation;
	size_t size;
	struct line_camera_frame frame;
	SDL_Texture *texture;
	cairo_surface_t *surface;
	SDL_FRect view;
	gboolean upload, convert, texture_failed, screen;
};

enum stage_tile {
	TILE_NONE,
	TILE_PEER,
	TILE_SELF,
	TILE_OWN_SCREEN,
	TILE_PEER_SCREEN,
};

enum image_control {
	IMAGE_NOTHING,
	IMAGE_ZOOM_OUT,
	IMAGE_ZOOM_IN,
	IMAGE_RESET,
	IMAGE_ROTATE,
	IMAGE_SAVE,
	IMAGE_PREVIOUS,
	IMAGE_NEXT,
	IMAGE_CLOSE,
	IMAGE_CONTROLS
};

static struct {
	enum media_mode mode;
	guint epoch, serial, call_serial, decode_event, record_event;
	guint screenshot_event, poster_event;
	GThread *screenshot_thread, *poster_thread;
	GCancellable *poster_cancel;
	GCancellable *screenshot_cancel;
	char *screenshot_chat;
	gint64 screenshot_after;
	LineVideoPlayback *playback;
	GSubprocess *audio_clip;
	guint play_event, play_serial, play_overlay;
	gboolean play_review;
#if LINE_MEDIA_PLAYER
	LinePlayer *player;
	struct call_picture player_frame;
	GBytes *player_pixels;
	uint64_t player_seen;
	guint player_event;
	gint player_posted;
	int player_drag, player_tick; /* drag: 1 seek bar, 2 volume */
	double player_quiet, player_scrub; /* quiet: 1 - volume */
	gboolean player_muted;
	gint64 player_seeked;
	Rect player_play, player_bar, player_mute, player_volume, player_close,
		player_save, player_video, player_full;
	gboolean player_fullscreen; /* the player made the window fill it */
#endif
	char *recorded, *call_error, *call_note;
	enum line_media_reception reception;
	GHashTable *uploads;
	/* A pasted picture's staged file, and those being sent. */
	char *paste;
	GHashTable *paste_sent;
	char *chat, *id, *path, *title, *note, *directory, *call_chat,
		*call_name, *call_state, *call_video_peer, *reply_text;
	gboolean avatar_pick, save_replace;
	/* Saving through the desktop's SaveFile dialog, not the picker. */
	gboolean desktop_save;
	gboolean friend_qr, save, photo, as_file, working, thumb_busy, muted,
		can_mute, copying, sticker;
	Editor edit;
	GPtrArray *entries;
	int offset, cursor, menu_x, menu_y;
	Rect dialog, path_entry, items, up, primary, secondary, third,
		file_option;
	GHashTable *thumbs, *avatars, *emoji, *flex_images;
	gsize cache_bytes;
	gboolean emoji_busy;
	guint use_seq, frame, last_full_frame, previous_full_frame;
	gboolean avatar_busy, flex_busy, flex_invalid_reported;
	guint session, avatar_seq, flex_serial;
	GThreadPool *pool;
	cairo_surface_t *image;
	struct ui_image_view viewer;
	Rect view_clip, view_controls[IMAGE_CONTROLS];
	Rect view_bar;
	enum image_control view_press;
	gboolean view_down, view_outside, view_dragged;
	int view_x, view_y, view_last_x, view_last_y;
	char *view_album;
	const char *view_suffix;
	struct call_picture call_frame, self_frame, share_frame;
	gboolean video_call, video_ready, camera_enabled;
	/* Screen sharing: the peer's stream, ours, and the focused tile. */
	gboolean peer_sharing, self_sharing, share_working;
	gboolean share_in_video;
	gboolean call_working, preview_paused, window_hidden;
	gint64 call_frames_since, peer_video_since, share_ended_at;
	int focus, first_click_focus, call_roster_offset, call_roster_rows;
	Rect share_button, call_roster, tile_rect[4], fullscreen_button[4];
	enum stage_tile fullscreen_tile, first_click_tile;
	gboolean window_expanded, saw_fullscreen, ignore_multiclick;
	Rect call_minimize;
	Json *row, *call_participants;
} m;

/* Presenters re-upload a video slot when its generation changes. */
static uint64_t picture_generation;
static void stop_player(void);
#if LINE_MEDIA_PLAYER
static gboolean player_visible(void);
static gboolean play_in_app(int fd, gboolean review);
static gboolean player_input(SDL_Event *e);
static void player_update(void);
static void draw_player(void);
#endif

static gboolean has_picture(const struct call_picture *picture)
{
	return picture && (picture->pixels || picture->dmabuf);
}

static void reject_surface(struct call_picture *picture)
{
	if (picture->dmabuf) {
		(void)send(picture->dmabuf->release_fd, "R", 1,
			   MSG_NOSIGNAL | MSG_DONTWAIT);
		g_clear_pointer(&picture->dmabuf, drop_surface);
	}
}

static void reset_picture(struct call_picture *picture)
{
	g_clear_pointer(&picture->texture, SDL_DestroyTexture);
	picture->view = (SDL_FRect){ 0 };
	picture->upload = TRUE;
	picture->texture_failed = FALSE;
}

void ui_media_reset_renderer(void)
{
	reject_surface(&m.call_frame);
	reject_surface(&m.share_frame);
	reset_picture(&m.call_frame);
	reset_picture(&m.self_frame);
	reset_picture(&m.share_frame);
#if LINE_MEDIA_PLAYER
	reset_picture(&m.player_frame);
#endif
}

static void clear_picture(struct call_picture *picture)
{
	reset_picture(picture);
	g_clear_pointer(&picture->dmabuf, drop_surface);
	g_clear_pointer(&picture->surface, cairo_surface_destroy);
	if (picture->pixels)
		munmap(picture->pixels, picture->size);
	*picture = (struct call_picture){ 0 };
}

gboolean ui_media_fullscreen(void)
{
	return m.fullscreen_tile != 0;
}

void ui_media_leave_fullscreen(void)
{
	if (!ui_media_fullscreen())
		return;
	m.fullscreen_tile = m.first_click_tile = 0;
	m.call_frame.view.w = m.self_frame.view.w = m.share_frame.view.w = 0;
	if (m.window_expanded && SDL_SetWindowFullscreen(ui.window, 0) < 0)
		ui_status(_("Could not restore the window size."));
	m.window_expanded = m.saw_fullscreen = FALSE;
	ui_restore_input();
	ui.dirty = TRUE;
}

static void clear_call_frame(void)
{
	ui_media_leave_fullscreen();
	m.first_click_tile = 0;
	clear_picture(&m.call_frame);
	clear_picture(&m.self_frame);
	clear_picture(&m.share_frame);
	m.peer_sharing = m.self_sharing = m.share_working = FALSE;
	m.share_in_video = FALSE;
	m.call_frames_since = m.share_ended_at = g_get_monotonic_time();
	g_clear_pointer(&m.call_video_peer, g_free);
	m.peer_video_since = 0;
	m.reception = LINE_MEDIA_WAITING;
	m.call_roster_offset = m.call_roster_rows = 0;
	m.call_roster = (Rect){ 0 };
	m.preview_paused = FALSE;
	m.focus = 0;
}

static void set(char **p, const char *s)
{
	char *v = g_strdup(s);

	g_free(*p);
	*p = v;
	ui.dirty = TRUE;
}

static gboolean at(Rect r, int x, int y)
{
	return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

static Json *args(const char *chat, const char *id)
{
	Json *p = json_object_new_object();

	if (chat)
		json_object_object_add(p, "chat", json_object_new_string(chat));
	if (id)
		json_object_object_add(p, "id", json_object_new_string(id));
	return p;
}

static void thumb_free(gpointer p)
{
	struct media_thumbnail *t = p;

	m.cache_bytes -= t->bytes;
	if (t->image)
		cairo_surface_destroy(t->image);
	g_free(t->reason);
	g_free(t->version);
	g_free(t);
}

static void touch(struct media_thumbnail *t)
{
	t->used = ++m.use_seq;
	t->seen = m.frame;
}

static gboolean seen_in_scene(const struct media_thumbnail *t)
{
	/* Partial damage leaves pictures outside the clip on screen. */
	return m.frame - t->seen <= m.frame - m.previous_full_frame;
}

/* A count eviction may also remove failed entries. Byte eviction needs pixels. */
static gboolean evict_thumbnail(GHashTable *table, gboolean cold_only)
{
	GHashTable *caches[] = { m.thumbs, m.avatars, m.emoji, m.flex_images };
	GHashTable *old_table = NULL;
	gpointer old_key = NULL;
	guint oldest = 0;

	for (guint i = 0; i < G_N_ELEMENTS(caches); i++) {
		GHashTable *cache = caches[i];
		GHashTableIter it;
		gpointer key, value;

		if (!cache || (table && cache != table))
			continue;
		g_hash_table_iter_init(&it, cache);
		while (g_hash_table_iter_next(&it, &key, &value)) {
			struct media_thumbnail *item = value;
			guint age = m.use_seq - item->used;

			if (m.frame - item->seen <= 1 ||
			    (cold_only && seen_in_scene(item)) ||
			    (!item->image && (!table || item->bytes)))
				continue;
			if (!old_table || age > oldest) {
				oldest = age;
				old_key = key;
				old_table = cache;
			}
		}
	}
	return old_table && g_hash_table_remove(old_table, old_key);
}

static gboolean cold_pixels(gpointer key, gpointer value, gpointer unused)
{
	struct media_thumbnail *item = value;

	(void)key;
	(void)unused;
	return item->image && !seen_in_scene(item);
}

static void trim_cold_pixels(void)
{
	GHashTable *caches[] = { m.thumbs, m.avatars, m.emoji, m.flex_images };

	for (guint i = 0; i < G_N_ELEMENTS(caches); i++)
		if (caches[i])
			g_hash_table_foreach_remove(caches[i], cold_pixels,
						    NULL);
}

/*
 * Reserve the decoded poster before issuing a download. Keep the surfaces
 * seen in the current or last frame even if they exceed the soft target.
 * Animation frames have their own bound and go away with their poster.
 */
static struct media_thumbnail *reserve_thumbnail(GHashTable *cache,
						 guint entries, guint edge)
{
	gsize bytes = (gsize)edge * edge * 4;

	if (bytes > CACHE_BYTES)
		return NULL;
	if (g_hash_table_size(cache) >= entries &&
	    !evict_thumbnail(cache, FALSE))
		return NULL;
	while (m.cache_bytes + bytes > CACHE_TARGET)
		if (!evict_thumbnail(NULL, TRUE))
			break;
	while (m.cache_bytes + bytes > CACHE_BYTES)
		if (!evict_thumbnail(NULL, FALSE))
			return NULL;
	struct media_thumbnail *t = g_new0(struct media_thumbnail, 1);

	touch(t);
	t->bytes = bytes;
	m.cache_bytes += bytes;
	return t;
}

static void store_thumbnail(struct media_thumbnail *t, cairo_surface_t **image)
{
	gsize bytes = image && *image ?
			      (gsize)cairo_image_surface_get_stride(*image) *
				      cairo_image_surface_get_height(*image) :
			      0;

	m.cache_bytes -= t->bytes;
	t->state = THUMB_SETTLED;
	g_clear_pointer(&t->image, cairo_surface_destroy);
	if (bytes && bytes <= t->bytes)
		t->image = g_steal_pointer(image);
	t->bytes = t->image ? bytes : 0;
	m.cache_bytes += t->bytes;
}

static void thumbnail_unavailable(GHashTable *cache, const char *key,
				  struct media_thumbnail *t, const char *error,
				  const char *fallback)
{
	if (error && t->state == THUMB_LOADING_AT_REFRESH) {
		/* The old request failed after the connection came back. */
		g_hash_table_remove(cache, key);
		ui.dirty = TRUE;
		return;
	}
	store_thumbnail(t, NULL);
	if (error)
		t->state = THUMB_DOWNLOAD_FAILED;
	set(&t->reason, error ? error : fallback);
}

static gboolean refresh_thumbnail(gpointer key, gpointer value, gpointer unused)
{
	struct media_thumbnail *t = value;

	(void)key;
	(void)unused;
	if (t->state == THUMB_LOADING)
		t->state = THUMB_LOADING_AT_REFRESH;
	return t->state == THUMB_DOWNLOAD_FAILED;
}

void ui_media_refresh(void)
{
	GHashTable *caches[] = { m.thumbs, m.avatars, m.emoji, m.flex_images };

	for (guint i = 0; i < G_N_ELEMENTS(caches); i++)
		if (caches[i])
			g_hash_table_foreach_remove(caches[i],
						    refresh_thumbnail, NULL);
	/* Emoji load failures can change a cached message layout. */
	ui_forget_history();
	ui.dirty = TRUE;
}

void ui_media_refresh_flex(void)
{
	if (m.flex_images)
		g_hash_table_remove_all(m.flex_images);
	m.flex_busy = FALSE;
	m.flex_serial = 0;
	m.flex_invalid_reported = FALSE;
	ui_forget_history();
	ui.dirty = TRUE;
}

static void item_free(gpointer p)
{
	struct file_item *f = p;

	g_free(f->name);
	g_free(f);
}

static void decoded_free(struct decode_job *job)
{
	if (job->fd >= 0)
		close(job->fd);
	g_free(job->id);
	g_free(job->reason);
	g_clear_pointer(&job->png, g_bytes_unref);
	if (job->image)
		cairo_surface_destroy(job->image);
	g_free(job);
}

static void sync_call_preview(void);

static void cancel_attachment(void);

static void clear_overlay(enum media_mode next)
{
	if (next != CALL)
		ui_media_leave_fullscreen();
	if (m.mode == RECORDING)
		line_record_cancel();
	if (m.mode == EMOJI_PICKER)
		ui_palette_closed();
	if (m.recorded)
		line_record_discard(g_steal_pointer(&m.recorded));
	m.serial++;
	if (m.poster_cancel)
		g_cancellable_cancel(m.poster_cancel);
	m.mode = next;
	sync_call_preview();
	if (m.desktop_save)
		cancel_attachment();
	stop_player();
	m.friend_qr = m.avatar_pick = m.desktop_save = FALSE;
	if (m.paste)
		g_unlink(m.paste);
	g_clear_pointer(&m.paste, g_free);
	m.copying = m.sticker = FALSE;
	m.as_file = FALSE;
	m.file_option = (Rect){ 0 };
	m.working = FALSE;
	g_clear_pointer(&m.chat, g_free);
	g_clear_pointer(&m.id, g_free);
	g_clear_pointer(&m.path, g_free);
	g_clear_pointer(&m.title, g_free);
	g_clear_pointer(&m.note, g_free);
	g_clear_pointer(&m.image, cairo_surface_destroy);
	g_clear_pointer(&m.view_album, g_free);
	m.view_suffix = NULL;
	m.viewer = (struct ui_image_view){ 0 };
	memset(m.view_controls, 0, sizeof(m.view_controls));
	m.view_bar = m.view_clip = (Rect){ 0 };
	m.view_down = m.view_dragged = m.view_outside = FALSE;
	m.view_press = IMAGE_NOTHING;
	g_clear_pointer(&m.entries, g_ptr_array_unref);
	if (m.row) {
		json_object_put(m.row);
		m.row = NULL;
	}
	ui.dirty = TRUE;
}

static void close_overlay(void)
{
	clear_overlay(CLOSED);
	ui_restore_input();
}

static void begin(enum media_mode mode, const char *chat, const char *id,
		  const char *title)
{
	g_autofree char *ch = g_strdup(chat), *mid = g_strdup(id),
			*name = g_strdup(title);
	clear_overlay(mode);
	set(&m.chat, ch);
	set(&m.id, mid);
	set(&m.title, name);
	/* The call stage leaves the composer usable. */
	if (mode == CALL || mode == DIAL)
		ui_restore_input();
	else
		SDL_StopTextInput();
}

void ui_media_album_photo(const char *album, const char *id)
{
	if (!ui.selected || !album || !id)
		return;
	begin(VIEW, ui.selected, id, _("Album photo"));
	set(&m.view_album, album);
	m.working = TRUE;
	Json *p = args(ui.selected, id);

	json_object_object_add(p, "album", json_object_new_string(album));
	ui_rpc("sharedPhoto", p, m.serial);
	ui.dirty = TRUE;
}

static gboolean photo_kind(Json *row)
{
	const char *t = ui_string(row, "type", "");

	return !strcmp(t, "photo") || !strcmp(t, "sticker");
}

gboolean ui_is_photo(Json *row)
{
	return ui.photos && photo_kind(row);
}

gboolean ui_is_video(Json *row)
{
	return ui.files && !strcmp(ui_string(row, "type", ""), "video");
}

static gboolean file_kind(Json *row)
{
	const char *t = ui_string(row, "type", "");

	return !strcmp(t, "video") || !strcmp(t, "audio") || !strcmp(t, "file");
}

static int open_regular(const char *path, gsize bound)
{
	if (!path || !g_path_is_absolute(path))
		return -1;
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	struct stat st;

	if (fd >= 0 && (fstat(fd, &st) || !S_ISREG(st.st_mode) ||
			st.st_size <= 0 || (guint64)st.st_size > bound)) {
		close(fd);
		return -1;
	}
	return fd;
}

/*
 * The memory behind a worker media lease: the descriptor the reply carried
 * (see read_worker() in ui.c), or a file path from a test fixture.
 */
static int lease_fd(Json *result, gsize bound)
{
	Json *passed = ui_field(result, "fd");

	if (!json_object_is_type(passed, json_type_int))
		return open_regular(ui_string(result, "path", NULL), bound);
	int fd = json_object_get_int(passed);
	struct stat st;

	json_object_object_del(result, "fd");
	if (fd < 0)
		return -1;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
	    (guint64)st.st_size > bound || lseek(fd, 0, SEEK_SET)) {
		close(fd);
		return -1;
	}
	return fd;
}

static const char *image_suffix(int fd)
{
	guint8 header[12];
	ssize_t n = pread(fd, header, sizeof(header), 0);

	if (n < 12)
		return "jpg";
	if (!png_sig_cmp(header, 0, 8))
		return "png";
	if (!memcmp(header, "GIF8", 4))
		return "gif";
	if (!memcmp(header, "RIFF", 4) && !memcmp(header + 8, "WEBP", 4))
		return "webp";
	return "jpg";
}

static gboolean image_shape(int w, int h)
{
	return w > 0 && h > 0 && w <= 32768 && h <= 32768 &&
	       (guint64)w * h <= 32 * 1000 * 1000;
}

static void fit(int w, int h, int limit, int *ow, int *oh)
{
	double scale = MIN(1., (double)limit / MAX(w, h));
	*ow = MAX(1, (int)(w * scale));
	*oh = MAX(1, (int)(h * scale));
}

static void media_debug(const char *stage)
{
	if (!g_strcmp0(g_getenv("LINE_DEBUG_MEDIA"), "1"))
		g_printerr("line-media image %s\n", stage);
}

struct picture_pixels {
	void *data;
	size_t size;
};

static const cairo_user_data_key_t picture_pixels_key;

static void free_picture_pixels(void *p)
{
	struct picture_pixels *pixels = p;

	line_vm_free(pixels->data, pixels->size);
	g_free(pixels);
}

/*
 * Large pictures get pages of their own: freeing one unmaps it at once,
 * and where the system runs Kernel Samepage Merging, identical pictures
 * (the same sticker or avatar decoded twice) can share their pages.
 */
static cairo_surface_t *new_image(int w, int h)
{
	int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, w);
	struct picture_pixels *pixels;
	cairo_surface_t *s;

	if (stride > 0 && h > 0 && (size_t)stride * h >= 64 * 1024 &&
	    (size_t)stride * h / h == (size_t)stride) {
		pixels = g_new(struct picture_pixels, 1);
		pixels->size = (size_t)stride * h;
		pixels->data = line_vm_alloc(pixels->size);
		if (!pixels->data) {
			g_free(pixels);
			return NULL;
		}
		line_vm_mergeable(pixels->data, pixels->size);
		s = cairo_image_surface_create_for_data(
			pixels->data, CAIRO_FORMAT_ARGB32, w, h, stride);
		if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS ||
		    cairo_surface_set_user_data(s, &picture_pixels_key, pixels,
						free_picture_pixels)) {
			cairo_surface_destroy(s);
			free_picture_pixels(pixels);
			return NULL;
		}
		return s;
	}
	s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
	if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
		cairo_surface_destroy(s);
		return NULL;
	}
	return s;
}

static cairo_surface_t *downsample(cairo_surface_t *s, int limit)
{
	int w = cairo_image_surface_get_width(s),
	    h = cairo_image_surface_get_height(s), nw, nh;
	fit(w, h, limit, &nw, &nh);
	if (w == nw && h == nh)
		return s;
	cairo_surface_t *small = new_image(nw, nh);

	if (small) {
		cairo_t *c = cairo_create(small);

		cairo_scale(c, (double)nw / w, (double)nh / h);
		cairo_set_source_surface(c, s, 0, 0);
		/* Area-averaged: bilinear aliases text when shrinking 2x+. */
		cairo_pattern_set_filter(cairo_get_source(c),
					 CAIRO_FILTER_GOOD);
		cairo_paint(c);
		cairo_destroy(c);
	}
	cairo_surface_destroy(s);
	return small;
}

/* Read just the TIFF orientation entry from JPEG APP1, without retaining metadata. */
static guint read16(const guint8 *b, gboolean little)
{
	return little ? (b[0] | b[1] << 8) : (b[0] << 8 | b[1]);
}

static guint32 read32(const guint8 *b, gboolean little)
{
	return little ? (read16(b, TRUE) |
			 ((guint32)read16(b + 2, TRUE) << 16)) :
			(((guint32)read16(b, FALSE) << 16) |
			 read16(b + 2, FALSE));
}

/*
 * The TIFF Orientation tag (0x112, one SHORT) inside an APP1 Exif block,
 * or 0 when the block has none.
 */
static int exif_orientation(const guint8 *t, gsize len)
{
	gboolean le = !memcmp(t, "II", 2);

	if ((!le && memcmp(t, "MM", 2)) || read16(t + 2, le) != 42)
		return 0;
	guint32 offset = read32(t + 4, le);

	if (offset > len - 2)
		return 0;
	guint entries = read16(t + offset, le);
	gsize at = (gsize)offset + 2;

	for (guint k = 0; k < entries && at + 12 <= len; k++, at += 12) {
		if (read16(t + at, le) == 0x112 &&
		    read16(t + at + 2, le) == 3 &&
		    read32(t + at + 4, le) == 1) {
			int o = read16(t + at + 8, le);

			return o >= 1 && o <= 8 ? o : 1;
		}
	}
	return 0;
}

static int jpeg_orientation(const guint8 *b, gsize size)
{
	for (gsize pos = 2; pos + 4 <= size;) {
		if (b[pos++] != 0xff)
			break;
		while (pos < size && b[pos] == 0xff)
			pos++;
		if (pos + 3 > size)
			break;
		guint marker = b[pos++];

		if (marker == 0xda || marker == 0xd9)
			break;
		guint n = read16(b + pos, FALSE);

		if (n < 2 || n > size - pos)
			break;
		int o = marker == 0xe1 && n >= 16 &&
					!memcmp(b + pos + 2, "Exif\0\0", 6) ?
				exif_orientation(b + pos + 8, n - 8) :
				0;

		if (o)
			return o;
		pos += n;
	}
	return 1;
}

static cairo_surface_t *orient(cairo_surface_t *image, int o)
{
	if (!image || o == 1)
		return image;
	int w = cairo_image_surface_get_width(image),
	    h = cairo_image_surface_get_height(image);
	cairo_matrix_t m[] = { { 0 },
			       { 1, 0, 0, 1, 0, 0 },
			       { -1, 0, 0, 1, w, 0 },
			       { -1, 0, 0, -1, w, h },
			       { 1, 0, 0, -1, 0, h },
			       { 0, 1, 1, 0, 0, 0 },
			       { 0, 1, -1, 0, h, 0 },
			       { 0, -1, -1, 0, h, w },
			       { 0, -1, 1, 0, 0, w } };
	cairo_surface_t *out = new_image(o < 5 ? w : h, o < 5 ? h : w);

	if (out) {
		cairo_t *c = cairo_create(out);

		cairo_transform(c, &m[o]);
		cairo_set_source_surface(c, image, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(c),
					 CAIRO_FILTER_NEAREST);
		cairo_paint(c);
		cairo_destroy(c);
	}
	cairo_surface_destroy(image);
	return out;
}

static cairo_surface_t *decode_image(guint8 *data, gsize size, int limit,
				     int max_edge)
{
	if (size < 12)
		return NULL;
	int w = 0, h = 0, outw, outh;
	cairo_surface_t *s = NULL;

	if (data[0] == 0xff && data[1] == 0xd8) {
		tjhandle decoder = tjInitDecompress();
		int subsamp, cs, nscale;

		if (!decoder)
			return NULL;
		/* DCT scaling decodes big JPEGs small: bound the output. */
		static const tjscalingfactor eighth = { 1, 8 };

		if (!tjDecompressHeader3(decoder, data, size, &w, &h, &subsamp,
					 &cs) &&
		    image_shape(w, h) &&
		    MAX(TJSCALED(w, eighth), TJSCALED(h, eighth)) <= max_edge) {
			tjscalingfactor *factors = tjGetScalingFactors(&nscale);
			int chosen = MAX(w, h) + 1;

			outw = w;
			outh = h;
			for (int i = 0; i < nscale; i++) {
				int x = TJSCALED(w, factors[i]),
				    y = TJSCALED(h, factors[i]);
				if (MAX(x, y) >= MIN(MAX(w, h), limit) &&
				    MAX(x, y) < chosen) {
					outw = x;
					outh = y;
					chosen = MAX(x, y);
				}
			}
			s = MAX(outw, outh) <= max_edge ?
				    new_image(outw, outh) :
				    NULL;
			if (s &&
			    tjDecompress2(
				    decoder, data, size,
				    cairo_image_surface_get_data(s), outw,
				    cairo_image_surface_get_stride(s), outh,
				    UI_LITTLE_ENDIAN ? TJPF_BGRA : TJPF_ARGB,
				    0) < 0) {
				cairo_surface_destroy(s);
				s = NULL;
			}
		}
		tjDestroy(decoder);
	} else if (!png_sig_cmp(data, 0, 8)) {
		png_image im = { .version = PNG_IMAGE_VERSION };

		if (png_image_begin_read_from_memory(&im, data, size) &&
		    image_shape(im.width, im.height) &&
		    MAX(im.width, im.height) <= (guint)max_edge) {
			gboolean alpha = (im.format & PNG_FORMAT_FLAG_ALPHA) !=
					 0;
			im.format = UI_LITTLE_ENDIAN ? PNG_FORMAT_BGRA :
						       PNG_FORMAT_ARGB;
			s = new_image(im.width, im.height);
			if (s &&
			    !png_image_finish_read(
				    &im, NULL, cairo_image_surface_get_data(s),
				    cairo_image_surface_get_stride(s), NULL)) {
				cairo_surface_destroy(s);
				s = NULL;
			}
			if (s && alpha)
				ui_premultiply_argb(
					(guint32 *)cairo_image_surface_get_data(
						s),
					(gsize)im.width * im.height);
		}
		png_image_free(&im);
	} else if (!memcmp(data, "RIFF", 4) && !memcmp(data + 8, "WEBP", 4) &&
		   WebPGetInfo(data, size, &w, &h) && image_shape(w, h) &&
		   MAX(w, h) <= max_edge) {
		WebPDecoderConfig c;

		if (!WebPInitDecoderConfig(&c))
			return NULL;
		fit(w, h, limit, &outw, &outh);
		s = new_image(outw, outh);
		if (s) {
			c.options.use_scaling = 1;
			c.options.scaled_width = outw;
			c.options.scaled_height = outh;
			c.output.colorspace = UI_LITTLE_ENDIAN ? MODE_bgrA :
								 MODE_Argb;
			c.output.is_external_memory = 1;
			c.output.u.RGBA.rgba = cairo_image_surface_get_data(s);
			c.output.u.RGBA.stride =
				cairo_image_surface_get_stride(s);
			c.output.u.RGBA.size =
				(gsize)c.output.u.RGBA.stride * outh;
			if (WebPDecode(data, size, &c) != VP8_STATUS_OK) {
				cairo_surface_destroy(s);
				s = NULL;
			}
			WebPFreeDecBuffer(&c.output);
		}
	}
	if (s) {
		cairo_surface_mark_dirty(s);
		s = downsample(s, limit);
		if (data[0] == 0xff && data[1] == 0xd8)
			s = orient(s, jpeg_orientation(data, size));
	}
	return s;
}

#define IMAGE_BOUND ((gsize)64 * 1024 * 1024)

static cairo_surface_t *decode_pixels(guint8 *bytes, gsize n, int limit,
				      int max_edge, gboolean animate)
{
	if (n >= 6 &&
	    (!memcmp(bytes, "GIF89a", 6) || !memcmp(bytes, "GIF87a", 6)))
		return ui_gif_decode(bytes, n, limit, max_edge, animate);
	cairo_surface_t *image = decode_image(bytes, n, limit, max_edge);

	if (animate && image)
		ui_apng_attach(image, bytes, n);
	return image;
}

static cairo_surface_t *read_pixels(int fd, gsize n, int limit, int max_edge,
				    gboolean animate)
{
	int seals = fcntl(fd, F_GET_SEALS);
	int required = F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW;

	if (seals >= 0 && (seals & required) == required) {
		void *p = mmap(NULL, n, PROT_READ, MAP_PRIVATE, fd, 0);

		if (p != MAP_FAILED) {
			cairo_surface_t *image =
				decode_pixels(p, n, limit, max_edge, animate);
			munmap(p, n);
			return image;
		}
	}
	g_autofree guint8 *bytes = g_try_malloc(n);

	if (!bytes)
		return NULL;
	for (gsize at = 0; at < n;) {
		ssize_t got = pread(fd, bytes + at, MIN(n - at, 65536), at);

		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			return NULL;
		at += got;
	}
	return decode_pixels(bytes, n, limit, max_edge, animate);
}

/*
 * sdl2-compat owns an initialized SDL3 video backend. Its public MIME
 * clipboard API can publish PNG data on X11 and Wayland using the current
 * window's display connection. A native SDL2 backend still supports text.
 */
typedef const void *(*ClipboardData)(void *, const char *, size_t *);
typedef bool (*SetClipboardData)(ClipboardData, void (*)(void *), void *,
				 const char *const *, size_t);

static SetClipboardData image_clipboard(void)
{
	static SetClipboardData publish;
	static gboolean checked;

	if (!checked) {
		checked = TRUE;
		const char *driver = SDL_GetCurrentVideoDriver();

		if (g_strcmp0(driver, "x11") && g_strcmp0(driver, "wayland"))
			return NULL;
		void *sdl3 = dlopen("libSDL3.so.0",
				    RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD);
		if (sdl3) {
			guint32 (*initialized)(guint32 flags);
			void *init = dlsym(sdl3, "SDL_WasInit"),
			     *set_data = dlsym(sdl3, "SDL_SetClipboardData");
			memcpy(&initialized, &init, sizeof(initialized));
			if (initialized &&
			    (initialized(SDL_INIT_VIDEO) & SDL_INIT_VIDEO))
				memcpy(&publish, &set_data, sizeof(publish));
			/* The already-active SDL video backend retains its own reference. */
			dlclose(sdl3);
		}
	}
	return publish;
}

/* Reading uses the same SDL3 clipboard: any offered MIME type. */
struct clipboard_reader {
	char **(*types)(size_t *count);
	void *(*get)(const char *mime, size_t *size);
	void (*release)(void *memory);
};

static const struct clipboard_reader *clipboard_reader(void)
{
	static struct clipboard_reader reader;
	static gboolean checked, usable;

	if (checked)
		return usable ? &reader : NULL;
	checked = TRUE;
	const char *driver = SDL_GetCurrentVideoDriver();

	if (g_strcmp0(driver, "x11") && g_strcmp0(driver, "wayland"))
		return NULL;
	void *sdl3 =
		dlopen("libSDL3.so.0", RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD);

	if (!sdl3)
		return NULL;
	guint32 (*initialized)(guint32 flags);
	void *init = dlsym(sdl3, "SDL_WasInit"),
	     *types = dlsym(sdl3, "SDL_GetClipboardMimeTypes"),
	     *get = dlsym(sdl3, "SDL_GetClipboardData"),
	     *release = dlsym(sdl3, "SDL_free");

	memcpy(&initialized, &init, sizeof(initialized));
	if (initialized && types && get && release &&
	    (initialized(SDL_INIT_VIDEO) & SDL_INIT_VIDEO)) {
		memcpy(&reader.types, &types, sizeof(reader.types));
		memcpy(&reader.get, &get, sizeof(reader.get));
		memcpy(&reader.release, &release, sizeof(reader.release));
		usable = TRUE;
	}
	dlclose(sdl3);
	return usable ? &reader : NULL;
}

static const void *clipboard_bytes(void *source, const char *mime,
				   size_t *length)
{
	if (!length)
		return NULL;
	if (!mime || strcmp(mime, "image/png")) {
		*length = 0;
		return NULL;
	}
	return g_bytes_get_data(source, length);
}

static void clipboard_release(void *source)
{
	g_bytes_unref(source);
}

static cairo_status_t write_clipboard_png(void *opaque,
					  const unsigned char *bytes,
					  unsigned int count)
{
	GByteArray *out = opaque;

	if (count > 64u * 1024 * 1024 - out->len)
		return CAIRO_STATUS_WRITE_ERROR;
	g_byte_array_append(out, bytes, count);
	return CAIRO_STATUS_SUCCESS;
}

static void decoder(gpointer ptr, gpointer unused)
{
	(void)unused;
	struct decode_job *job = ptr;
	struct stat st;

	if (!fstat(job->fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 &&
	    (guint64)st.st_size <= IMAGE_BOUND) {
		int limit = job->role == CLIPBOARD || job->role == ORIGINAL ?
				    G_MAXINT :
			    job->role == THUMBNAIL ? THUMB_EDGE :
			    job->role == AVATAR	   ? AVATAR_EDGE :
			    job->edge		   ? job->edge :
			    job->role == EMOJI ?
					(g_str_has_prefix(job->id, "s:") ?
						 STICKER_EDGE :
						 EMOJI_EDGE) :
					1800;
		job->image = read_pixels(job->fd, (gsize)st.st_size, limit,
					 G_MAXINT, job->animate);
	}
	if (job->role == CLIPBOARD && job->image) {
		GByteArray *out = g_byte_array_new();

		if (cairo_surface_write_to_png_stream(
			    job->image, write_clipboard_png, out) ==
		    CAIRO_STATUS_SUCCESS)
			job->png = g_byte_array_free_to_bytes(out);
		else {
			g_byte_array_unref(out);
			job->reason = g_strdup(_(
				"Could not encode this image for the clipboard."));
		}
	}
	if (job->role == FRIEND_QR && job->image) {
		g_autoptr(GError) error = NULL;

		job->id = line_qr_scan(job->image, &error);
		if (!job->id)
			job->reason = g_strdup(
				error ? error->message :
					_("Choose a clear image with one personal LINE QR code."));
	}
	close(job->fd);
	job->fd = -1;
	if (!job->image)
		job->reason = g_strdup(_(
			"Use a JPEG, PNG or WebP image up to 32 MiB and 32 megapixels."));
	SDL_Event e = { 0 };

	e.type = m.decode_event;
	e.user.data1 = job;
	if (SDL_PushEvent(&e) != 1)
		decoded_free(job);
}

static int flex_edge(void)
{
	return CLAMP((int)(FLEX_VIEW * ui_pixel_scale() + .5), FLEX_VIEW,
		     FLEX_MAX_EDGE);
}

static gboolean start_decode(int fd, enum decode_role role, const char *id,
			     guint serial, gboolean animate)
{
	if (fd < 0)
		return FALSE;
	if (!m.pool) {
		m.decode_event = SDL_RegisterEvents(1);
		if (m.decode_event != (Uint32)-1)
			m.pool = g_thread_pool_new(decoder, NULL, 1, FALSE,
						   NULL);
	}
	if (!m.pool) {
		close(fd);
		return FALSE;
	}
	struct decode_job *job = g_new0(struct decode_job, 1);

	job->fd = fd;
	job->epoch = (role == AVATAR || role == EMOJI || role == FLEX_IMAGE) ?
			     m.session :
			     m.epoch;
	job->serial = serial;
	job->role = role;
	job->animate = animate;
	job->edge = role == FLEX_IMAGE ? flex_edge() : 0;
	job->id = g_strdup(id);
	if (!g_thread_pool_push(m.pool, job, NULL)) {
		decoded_free(job);
		return FALSE;
	}
	return TRUE;
}

static void complete_decode(struct decode_job *job)
{
	if (job->role == CLIPBOARD) {
		if (m.copying && m.mode == VIEW && job->serial == m.serial &&
		    job->epoch == m.epoch) {
			const char *const mime[] = { "image/png" };
			SetClipboardData publish = image_clipboard();
			gboolean ok = publish && job->png &&
				      publish(clipboard_bytes,
					      clipboard_release,
					      g_bytes_ref(job->png), mime, 1);
			close_overlay();
			ui_status(ok ? _("Image copied.") :
				  job->reason ?
				       job->reason :
				       _("Could not copy this image."));
		}
		decoded_free(job);
		return;
	}
	if (job->role == FRIEND_QR) {
		if (job->serial == m.serial && m.mode == PICK && m.friend_qr) {
			close_overlay();
			ui_friends_scan_result(job->id, job->reason);
		}
		decoded_free(job);
		ui.dirty = TRUE;
		return;
	}
	if (job->role == FLEX_IMAGE && job->epoch == m.session) {
		struct media_thumbnail *image =
			m.flex_images ?
				g_hash_table_lookup(m.flex_images, job->id) :
				NULL;

		if (image && image->serial == job->serial) {
			if (!job->image)
				media_debug("decode failed");
			store_thumbnail(image, &job->image);
		}
		if (job->serial == m.flex_serial) {
			m.flex_busy = FALSE;
			m.flex_serial = 0;
		}
	} else if ((job->role == AVATAR || job->role == EMOJI) &&
		   job->epoch == m.session) {
		GHashTable *table = job->role == EMOJI ? m.emoji : m.avatars;
		struct media_thumbnail *t =
			table ? g_hash_table_lookup(table, job->id) : NULL;
		if (t && t->serial == job->serial) {
			store_thumbnail(t, &job->image);
			set(&t->reason, job->reason);
		}
		if (job->role == EMOJI) {
			m.emoji_busy = FALSE;
			if (job->reason)
				ui_forget_history();
		} else
			m.avatar_busy = FALSE;
	} else if (job->epoch == m.epoch && job->role == THUMBNAIL) {
		struct media_thumbnail *t =
			m.thumbs ? g_hash_table_lookup(m.thumbs, job->id) :
				   NULL;
		if (t) {
			store_thumbnail(t, &job->image);
			set(&t->reason, job->reason);
		}
		m.thumb_busy = FALSE;
	} else if ((job->role == ORIGINAL || job->role == LOCAL) &&
		   job->epoch == m.epoch && job->serial == m.serial &&
		   (m.mode == PREVIEW || m.mode == VIEW)) {
		m.image = job->image;
		job->image = NULL;
		m.working = FALSE;
		set(&m.note, job->reason);
	}
	decoded_free(job);
	ui.dirty = TRUE;
}

static void cancel_attachment(void);
static void stop_attachment(void);

void ui_media_select_chat(void)
{
	ui_find_reset();
	ui_chat_tools_reset();
	ui_shared_reset();
	cancel_attachment();
	g_clear_pointer(&m.screenshot_chat, g_free);
	m.screenshot_after = 0;
	if (m.screenshot_cancel)
		g_cancellable_cancel(m.screenshot_cancel);
	m.epoch++;
	m.thumb_busy = FALSE;
	if (m.thumbs)
		g_hash_table_remove_all(m.thumbs);
	if (m.mode != CALL && !m.friend_qr)
		clear_overlay(CLOSED);
}

static void stop_audio_clip(void)
{
	if (!m.audio_clip)
		return;
	g_subprocess_force_exit(m.audio_clip);
	g_clear_object(&m.audio_clip);
}

static void play_audio_lease(int fd, gboolean sticker)
{
	stop_audio_clip();
	if (fd < 0)
		return;
	g_autofree char *ffplay = g_find_program_in_path("ffplay");

	if (!ffplay) {
		close(fd);
		ui_status(_("Install ffplay (ffmpeg) to play audio messages."));
		return;
	}
	g_autoptr(GSubprocessLauncher) launcher =
		g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDIN_PIPE |
					  G_SUBPROCESS_FLAGS_STDOUT_SILENCE |
					  G_SUBPROCESS_FLAGS_STDERR_SILENCE);
	g_subprocess_launcher_take_fd(launcher, fd, 3);
	const char *const common[] = {
		ffplay,
		"-nodisp",
		"-autoexit",
		"-vn",
		"-sn",
		"-loglevel",
		"quiet",
		"-protocol_whitelist",
		"file",
		"-format_whitelist",
		sticker ? "mov" :
			  "aac,amr,caf,flac,matroska,webm,mov,mp3,ogg,wav",
	};
	/* Sticker sounds are M4A files. The clip must be self-contained. */
	static const char *const mov[] = {
		"-f", "mov", "-enable_drefs", "0", "-use_absolute_path", "0"
	};
	const char *argv[G_N_ELEMENTS(common) + G_N_ELEMENTS(mov) + 3] = { 0 };
	guint n = G_N_ELEMENTS(common);

	memcpy(argv, common, sizeof(common));
	if (sticker) {
		memcpy(argv + n, mov, sizeof(mov));
		n += G_N_ELEMENTS(mov);
	}
	argv[n++] = "-i";
	argv[n] = "/proc/self/fd/3";

	g_autoptr(GError) err = NULL;

	m.audio_clip = g_subprocess_launcher_spawnv(launcher, argv, &err);
	if (!m.audio_clip)
		ui_status(_("Could not play this audio clip."));
}

void ui_media_reset(void)
{
	ui_media_select_chat();
	clear_overlay(CLOSED);
	ui_profile_reset();
	stop_audio_clip();
	stop_player();
	g_clear_pointer(&m.playback, line_video_play_free);
	if (m.uploads)
		g_hash_table_remove_all(m.uploads);
	m.session++;
	ui_emoji_reset();
	ui_friends_reset();
	ui_groups_reset();
	ui_openchat_reset();
	ui.find_messages = ui.friends = ui.friend_invite = ui.groups =
		ui.openchats = FALSE;
	m.emoji_busy = FALSE;
	ui.emojis = ui.stickers = FALSE;
	if (m.emoji)
		g_hash_table_remove_all(m.emoji);
	m.avatar_busy = FALSE;
	if (m.avatars)
		g_hash_table_remove_all(m.avatars);
	g_clear_pointer(&m.flex_images, g_hash_table_unref);
	m.flex_busy = FALSE;
	m.flex_serial = 0;
	m.flex_invalid_reported = FALSE;
	g_clear_pointer(&m.call_chat, g_free);
	g_clear_pointer(&m.call_name, g_free);
	g_clear_pointer(&m.call_state, g_free);
	g_clear_pointer(&m.call_error, g_free);
	g_clear_pointer(&m.call_note, g_free);
	g_clear_pointer(&m.call_participants, json_object_put);
	m.call_serial++;
	m.call_working = FALSE;
	clear_call_frame();
	m.video_call = m.video_ready = m.camera_enabled = FALSE;
	g_clear_pointer(&ui.self_id, g_free);
	g_clear_pointer(&ui.reply_id, g_free);
	g_clear_pointer(&ui.reply_chat, g_free);
	g_clear_pointer(&m.reply_text, g_free);
	m.muted = FALSE;
	ui.avatars = ui.photos = ui.files = ui.calls = ui.video_calls =
		ui.incoming_calls = ui.mute_calls = FALSE;
	ui.group_voice_calls = ui.group_video_calls = FALSE;
}

struct recording_event {
	char *path, *error;
	guint serial;
};

struct clip_event {
	char *error;
	guint serial;
};

static void free_clip_event(struct clip_event *clip)
{
	g_free(clip->error);
	g_free(clip);
}

static void clip_finished(const char *error, gpointer opaque)
{
	struct clip_event *clip = g_new(struct clip_event, 1);
	SDL_Event event = { 0 };

	clip->error = g_strdup(error);
	clip->serial = GPOINTER_TO_UINT(opaque);
	event.type = m.play_event;
	event.user.data1 = clip;
	if (SDL_PushEvent(&event) != 1)
		free_clip_event(clip);
}

/* The in-app player needs libmpv, which loads on first use. */
static gboolean in_app_player(void)
{
#if LINE_MEDIA_PLAYER
	return line_player_available();
#else
	return FALSE;
#endif
}

/* The player owns fd from this point, including when it fails to start. */
static gboolean play_clip(int fd, gboolean review)
{
#if LINE_MEDIA_PLAYER
	if (in_app_player())
		return play_in_app(fd, review);
#endif
	/* Without libmpv, an ffplay window plays the clip. */
	if (!m.play_event)
		m.play_event = SDL_RegisterEvents(1);
	if (m.play_event == (Uint32)-1) {
		close(fd);
		set(&m.note, _("Could not start the video player monitor."));
		return FALSE;
	}
	g_clear_pointer(&m.playback, line_video_play_free);
	m.play_serial++;
	m.play_overlay = m.serial;
	m.play_review = review;
	g_autoptr(GError) error = NULL;

	const struct line_video_gpu gpu = { ui_gpu_device_name(),
					    ui_gpu_device_vendor() };

	m.playback = line_video_play(
		fd, (ui.renderer || ui_gpu_active()) ? &gpu : NULL,
		clip_finished, GUINT_TO_POINTER(m.play_serial), &error);
	if (!m.playback) {
		set(&m.note, error ? error->message :
				     _("Could not start the video player."));
		return FALSE;
	}
	set(&m.note, NULL);
	return TRUE;
}

struct screenshot_event {
	char *parent, *path, *error;
	GCancellable *cancel;
	guint type, epoch;
};

static void free_screenshot_event(struct screenshot_event *event)
{
	g_clear_object(&event->cancel);
	g_free(event->parent);
	g_free(event->path);
	g_free(event->error);
	g_free(event);
}

static gpointer take_screenshot(gpointer data)
{
	struct screenshot_event *out = data;

	g_autoptr(GError) error = NULL;

	out->path = line_desktop_screenshot(out->parent, out->cancel, &error);
	out->error = g_strdup(error ? error->message : NULL);
	SDL_Event e = { 0 };

	e.type = out->type;
	e.user.data1 = out;
	return SDL_PushEvent(&e) == 1 ? NULL : out;
}

static void start_screenshot(void)
{
	if (!m.screenshot_event)
		m.screenshot_event = SDL_RegisterEvents(1);
	if (m.screenshot_event == (Uint32)-1) {
		ui_status(_("Could not start a screenshot request."));
		return;
	}
	struct screenshot_event *out = g_new0(struct screenshot_event, 1);
	SDL_SysWMinfo window;

	SDL_VERSION(&window.version);
#ifdef SDL_VIDEO_DRIVER_X11
	if (SDL_GetWindowWMInfo(ui.window, &window) &&
	    window.subsystem == SDL_SYSWM_X11)
		out->parent =
			g_strdup_printf("x11:%lx", window.info.x11.window);
#endif
	if (!out->parent)
		out->parent = g_strdup("");
	m.screenshot_cancel = g_cancellable_new();
	out->cancel = g_object_ref(m.screenshot_cancel);
	out->type = m.screenshot_event;
	out->epoch = m.epoch;
	m.screenshot_thread = line_thread_new(
		"line-screenshot", take_screenshot, out, LINE_STACK_DBUS, NULL);
	if (!m.screenshot_thread) {
		free_screenshot_event(out);
		g_clear_object(&m.screenshot_cancel);
		ui_status(_("Could not start a screenshot request."));
	}
}

void ui_media_screenshot(void)
{
	if (!ui.selected || !ui.photos || m.mode != CLOSED)
		return;
	if (m.screenshot_thread || m.screenshot_chat) {
		ui_status(_("A screenshot request is already open."));
		return;
	}
	m.screenshot_chat = g_strdup(ui.selected);
	ui.dirty = TRUE;
}

void ui_media_screenshot_presented(void)
{
	if (!m.screenshot_chat || m.screenshot_after)
		return;
	SDL_DisplayMode mode;
	int display = SDL_GetWindowDisplayIndex(ui.window);
	int hz = 60;

	if (display >= 0 && !SDL_GetCurrentDisplayMode(display, &mode) &&
	    mode.refresh_rate > 0)
		hz = mode.refresh_rate;
	/* Give the compositor time to sample the newly presented surface. */
	m.screenshot_after = g_get_monotonic_time() + 2 * G_USEC_PER_SEC / hz;
}

int ui_media_screenshot_wait(gint64 now)
{
	if (!m.screenshot_chat)
		return -1;
	gboolean ready = ui.connected && ui.photos && !ui_media_layer() &&
			 !g_strcmp0(m.screenshot_chat, ui.selected);

	if (ready && !m.screenshot_after)
		return -1;
	if (ready && now < m.screenshot_after)
		return (m.screenshot_after - now + 999) / 1000;
	g_clear_pointer(&m.screenshot_chat, g_free);
	m.screenshot_after = 0;
	if (ready)
		start_screenshot();
	return -1;
}

static void free_record_event(struct recording_event *event)
{
	line_record_discard(event->path);
	g_free(event->error);
	g_free(event);
}

static void record_finished(char *path, char *error, gpointer state)
{
	struct recording_event *out = g_new0(struct recording_event, 1);

	out->path = path;
	out->error = error;
	out->serial = GPOINTER_TO_UINT(state);
	SDL_Event e = { 0 };

	e.type = m.record_event;
	e.user.data1 = out;
	if (SDL_PushEvent(&e) != 1)
		free_record_event(out);
}

struct poster_event;
static void free_poster_event(struct poster_event *event);

void ui_media_shutdown(void)
{
	ui_media_reset();
	stop_attachment();
	if (m.play_event && m.play_event != (Uint32)-1) {
		SDL_Event event;

		while (SDL_PeepEvents(&event, 1, SDL_GETEVENT, m.play_event,
				      m.play_event) == 1)
			free_clip_event(event.user.data1);
	}
	if (m.poster_thread) {
		SDL_Event event;

		g_cancellable_cancel(m.poster_cancel);
		g_thread_join(m.poster_thread);
		m.poster_thread = NULL;
		while (SDL_PeepEvents(&event, 1, SDL_GETEVENT, m.poster_event,
				      m.poster_event) == 1)
			free_poster_event(event.user.data1);
	}
	g_clear_object(&m.poster_cancel);
	if (m.screenshot_thread) {
		struct screenshot_event *out =
			g_thread_join(m.screenshot_thread);
		SDL_Event event;

		if (out)
			free_screenshot_event(out);
		while (SDL_PeepEvents(&event, 1, SDL_GETEVENT,
				      m.screenshot_event,
				      m.screenshot_event) == 1)
			free_screenshot_event(event.user.data1);
		m.screenshot_thread = NULL;
		g_clear_object(&m.screenshot_cancel);
	}
	line_record_shutdown();
	if (m.record_event) {
		SDL_Event ev;

		while (SDL_PeepEvents(&ev, 1, SDL_GETEVENT, m.record_event,
				      m.record_event) == 1)
			free_record_event(ev.user.data1);
	}
	g_clear_pointer(&m.uploads, g_hash_table_unref);
	g_clear_pointer(&m.paste_sent, g_hash_table_unref);
	if (m.paste)
		g_unlink(m.paste);
	g_clear_pointer(&m.paste, g_free);
	if (m.pool) {
		g_thread_pool_free(m.pool, FALSE, TRUE);
		SDL_Event ev;

		while (SDL_PeepEvents(&ev, 1, SDL_GETEVENT, m.decode_event,
				      m.decode_event) == 1)
			decoded_free(ev.user.data1);
		m.pool = NULL;
	}
	g_clear_pointer(&m.thumbs, g_hash_table_unref);
	g_clear_pointer(&m.avatars, g_hash_table_unref);
	g_clear_pointer(&m.emoji, g_hash_table_unref);
	g_clear_pointer(&m.directory, g_free);
	if (m.edit.value) {
		g_string_free(m.edit.value, TRUE);
		m.edit.value = NULL;
	}
}

void ui_media_login(Json *r)
{
	Json *c = ui_field(r, "capabilities");

	ui.avatars = json_object_get_boolean(ui_field(c, "avatars"));
	ui.emojis = json_object_get_boolean(ui_field(c, "emojis"));
	ui.stickers = json_object_get_boolean(ui_field(c, "stickers"));
	ui.find_messages = json_object_get_boolean(ui_field(c, "findMessages"));
	ui.friends = json_object_get_boolean(ui_field(c, "friends"));
	ui.friend_invite = json_object_get_boolean(ui_field(c, "friendInvite"));
	ui.groups = json_object_get_boolean(ui_field(c, "groups"));
	ui.openchats = json_object_get_boolean(ui_field(c, "openchats"));
	if (!m.emoji)
		m.emoji = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
						thumb_free);
	if (!m.avatars)
		m.avatars = g_hash_table_new_full(g_str_hash, g_str_equal,
						  g_free, thumb_free);
	ui.photos = json_object_get_boolean(ui_field(c, "photos"));
	ui.files = json_object_get_boolean(ui_field(c, "files"));
	ui.video_calls = json_object_get_boolean(ui_field(c, "videoCalls"));
	ui.calls = json_object_get_boolean(ui_field(c, "calls"));
	ui.group_voice_calls =
		json_object_get_boolean(ui_field(c, "groupVoiceCalls"));
	ui.group_video_calls =
		json_object_get_boolean(ui_field(c, "groupVideoCalls"));
	ui.incoming_calls =
		json_object_get_boolean(ui_field(c, "incomingCalls"));
	ui.mute_calls = json_object_get_boolean(ui_field(c, "muteCalls"));
	set(&ui.self_id, ui_string(r, "selfId", ""));
	if (!m.thumbs)
		m.thumbs = g_hash_table_new_full(g_str_hash, g_str_equal,
						 g_free, thumb_free);
}

gboolean ui_media_can_call(gboolean video)
{
	if (!ui.selected)
		return FALSE;
	if (*ui.selected == 'c')
		return video ? ui.group_video_calls : ui.group_voice_calls;
	return ui.calls && (!video || ui.video_calls) && *ui.selected == 'u' &&
	       g_strcmp0(ui.selected, ui.self_id);
}

static gint64 emoji_until, emoji_now;

static cairo_surface_t *animation_frame(cairo_surface_t *poster)
{
	gint64 until = 0;

	if (!poster || ui_reduce_motion())
		return poster;
	cairo_surface_t *frame = ui_apng_frame(poster, emoji_now, &until);

	if (until && (!emoji_until || until < emoji_until))
		emoji_until = until;
	return frame;
}

static struct media_thumbnail *thumbnail(Json *row, const char *method)
{
	const char *id = ui_string(row, "id", "");

	if (!*id || !m.thumbs)
		return NULL;
	struct media_thumbnail *t = g_hash_table_lookup(m.thumbs, id);

	if (!t && !m.thumb_busy) {
		t = reserve_thumbnail(m.thumbs, 48, THUMB_EDGE);
		if (!t)
			return NULL;
		t->sticker = !strcmp(ui_string(row, "type", ""), "sticker");
		g_hash_table_insert(m.thumbs, g_strdup(id), t);
		m.thumb_busy = TRUE;
		ui_rpc(method, args(ui.selected, id), 0);
	}
	if (t)
		touch(t);
	return t;
}

void ui_media_video_poster(Json *row, Rect area)
{
	struct media_thumbnail *poster = thumbnail(row, "videoPoster");

	if (poster && poster->image)
		ui_draw_image(poster->image, area);
}

void ui_media_thumb(Json *row, Rect r)
{
	struct media_thumbnail *t = thumbnail(row, "photo");

	if (t && t->image)
		ui_draw_image(animation_frame(t->image), r);
	else
		ui_draw_label(t && t->reason ? _("Open image to retry") :
					       _("Loading image…"),
			      (Rect){ r.x + 8, r.y + r.h / 2 - 10, r.w - 16,
				      24 },
			      13, 500, UI_SUBTLE, FALSE);
}

cairo_surface_t *ui_avatar(const char *chat, const char *id, const char *key)
{
	if (!ui.avatars || !m.avatars || !chat || !id || !*id)
		return NULL;
	struct media_thumbnail *t = g_hash_table_lookup(m.avatars, id);

	if (t && key && g_strcmp0(key, t->version)) {
		g_hash_table_remove(m.avatars, id);
		t = NULL;
	}
	if (key && !*key)
		return NULL;
	if (!t && !m.avatar_busy) {
		t = reserve_thumbnail(m.avatars, 96, AVATAR_EDGE);
		if (!t)
			return NULL;
		t->serial = ++m.avatar_seq;
		t->version = g_strdup(key);
		g_hash_table_insert(m.avatars, g_strdup(id), t);
		m.avatar_busy = TRUE;
		Json *p = args(chat, id);

		if (key)
			json_object_object_add(p, "avatarKey",
					       json_object_new_string(key));
		ui_rpc("avatar", p, t->serial);
	}
	if (t)
		touch(t);
	return t ? t->image : NULL;
}

cairo_surface_t *ui_flex_image(const char *url)
{
	if (!ui.connected || !url)
		return NULL;
	struct media_thumbnail *entry =
		m.flex_images ? g_hash_table_lookup(m.flex_images, url) : NULL;

	if (!entry) {
		if (!m.flex_busy && !line_flex_image_allowed(url)) {
			/* A rejected source can appear on every repaint. */
			if (!m.flex_invalid_reported) {
				media_debug("skipped unsupported source");
				m.flex_invalid_reported = TRUE;
			}
			return NULL;
		}
		if (m.flex_busy)
			return NULL;
		if (!m.flex_images)
			m.flex_images = g_hash_table_new_full(
				g_str_hash, g_str_equal, g_free, thumb_free);
		entry = reserve_thumbnail(m.flex_images, 32, flex_edge());
		if (!entry)
			return NULL;
		entry->serial = ++m.avatar_seq;
		g_hash_table_insert(m.flex_images, g_strdup(url), entry);
		m.flex_busy = TRUE;
		m.flex_serial = entry->serial;
		Json *params = json_object_new_object();

		json_object_object_add(params, "url",
				       json_object_new_string(url));
		ui_rpc("flexImage", params, entry->serial);
	}
	touch(entry);
	return entry->image;
}

gboolean ui_flex_image_failed(const char *url)
{
	struct media_thumbnail *entry =
		m.flex_images && url ? g_hash_table_lookup(m.flex_images, url) :
				       NULL;

	return entry && !entry->image &&
	       (entry->state == THUMB_SETTLED ||
		entry->state == THUMB_DOWNLOAD_FAILED);
}

void ui_emoji_frame_start(gint64 now, gboolean full)
{
	emoji_now = now;
	emoji_until = 0;
	m.frame++;
	if (full) {
		m.previous_full_frame = m.last_full_frame;
		m.last_full_frame = m.frame;
	}
}

gint64 ui_emoji_deadline(void)
{
	return emoji_until;
}

static gboolean decimal_id(const char *s)
{
	size_t n = strlen(s);

	return n && n <= 19 && s[0] != '0' && strspn(s, "0123456789") == n;
}

static gboolean palette_key(Json *meta, char key[96])
{
	const char *type = ui_string(meta, "resourceType", "STATIC");
	int version = json_object_get_int(ui_field(meta, "version"));
	const char *p, *id;

	if (ui_field(meta, "stickerId")) {
		p = ui_string(meta, "packageId", "");
		id = ui_string(meta, "stickerId", "");
		if (!ui.stickers || !decimal_id(p) || !decimal_id(id) ||
		    strlen(type) > 16)
			return FALSE;
		g_snprintf(key, 96, "s:%s/%s/%d/%s", p, id, version, type);
	} else {
		p = ui_string(meta, "productId", "");
		id = ui_string(meta, "emojiId", "");
		if (!ui.emojis || strlen(p) != 24 || strlen(id) != 3)
			return FALSE;
		g_snprintf(key, 96, "%s/%s/%d/%c", p, id, version,
			   !strcmp(type, "ANIMATION") ? 'A' : 'S');
	}
	return TRUE;
}

cairo_surface_t *ui_emoji_image(Json *meta, gboolean load, gboolean *failed)
{
	char key[96];

	if (!m.emoji || !palette_key(meta, key))
		return NULL;
	struct media_thumbnail *t = g_hash_table_lookup(m.emoji, key);

	if (!t && load && !m.emoji_busy) {
		t = reserve_thumbnail(m.emoji, 128,
				      g_str_has_prefix(key, "s:") ?
					      STICKER_EDGE :
					      EMOJI_EDGE);
		if (!t)
			return NULL;
		t->serial = ++m.avatar_seq;
		g_hash_table_insert(m.emoji, g_strdup(key), t);
		m.emoji_busy = TRUE;
		Json *p = json_object_new_object();
		const char *const f[] = {
			"productId", "emojiId", "packageId",
			"stickerId", "version", "resourceType"
		};
		for (guint i = 0; i < G_N_ELEMENTS(f); i++)
			if (ui_field(meta, f[i]))
				json_object_object_add(
					p, f[i],
					json_object_get(ui_field(meta, f[i])));
		ui_rpc(ui_field(meta, "stickerId") ? "sticker" : "emoji", p,
		       t->serial);
	}
	if (!t)
		return NULL;
	if (load)
		touch(t);
	if (failed)
		*failed = t->reason != NULL;
	return load ? animation_frame(t->image) : t->image;
}

static gboolean failed_emoji(gpointer k, gpointer v, gpointer data)
{
	(void)k;
	(void)data;
	return ((struct media_thumbnail *)v)->reason != NULL;
}

static void show_emoji(void)
{
	if (m.emoji && g_hash_table_foreach_remove(m.emoji, failed_emoji, NULL))
		ui_forget_history();
	begin(EMOJI_PICKER, ui.selected, NULL, _("LINE emoji"));
	ui_emoji_open();
}

void ui_emoji_pick_close(void)
{
	close_overlay();
	ui.focus = F_MESSAGE;
	ui_restore_input();
}

void ui_media_reply_sent(const char *chat)
{
	if (!g_strcmp0(chat, ui.reply_chat)) {
		g_clear_pointer(&ui.reply_id, g_free);
		g_clear_pointer(&ui.reply_chat, g_free);
		g_clear_pointer(&m.reply_text, g_free);
		ui.dirty = TRUE;
	}
}

void ui_media_message_unsent(const char *chat, const char *id)
{
	if (m.thumbs)
		g_hash_table_remove(m.thumbs, id);
	if (!g_strcmp0(chat, m.chat) && !g_strcmp0(id, m.id))
		close_overlay();
	if (!g_strcmp0(id, ui.reply_id))
		ui_media_reply_sent(chat);
}

static void picture(Json *row)
{
	const char *id = ui_string(row, "id", "");
	gboolean sticker = !strcmp(ui_string(row, "type", ""), "sticker");

	begin(VIEW, ui.selected, id, sticker ? _("Sticker") : _("Photo"));
	m.sticker = sticker;
	m.working = TRUE;
	ui_rpc("photo", args(ui.selected, m.id), m.serial);
}

static void request_video_clip(void)
{
	m.working = TRUE;
	set(&m.note, _("Downloading video…"));
	ui_rpc("openVideo", args(m.chat, m.id), m.serial);
}

static void open_video(Json *row)
{
	Json *video = json_object_get(row);
	const char *id = ui_string(video, "id", "");

	begin(PLAY_VIDEO, ui.selected, id, _("Play video"));
	m.row = video;
	request_video_clip();
}

static gboolean is_image_path(const char *path)
{
	g_autofree char *lower = g_ascii_strdown(path, -1);

	return g_str_has_suffix(lower, ".jpeg") ||
	       g_str_has_suffix(lower, ".jpg") ||
	       g_str_has_suffix(lower, ".png") ||
	       g_str_has_suffix(lower, ".gif") ||
	       g_str_has_suffix(lower, ".webp");
}

static void prepare_attachment(const char *path)
{
	if (!ui.selected)
		return;
	g_autofree char *copy = g_canonicalize_filename(path, m.directory);
	gboolean picture_file = ui.photos && is_image_path(copy);

	if (!picture_file && !ui.files) {
		set(&m.note, _("Choose a JPEG, PNG or WebP photo."));
		return;
	}
	int fd = open_regular(copy,
			      picture_file ? IMAGE_BOUND : LINE_MEDIA_LIMIT);

	if (fd < 0) {
		if (m.mode == CLOSED)
			ui_status(_("Could not open this attachment."));
		else
			set(&m.note,
			    _("Could not open this attachment, or it exceeds the size limit."));
		return;
	}
	g_autofree char *name = g_path_get_basename(copy);

	begin(PREVIEW, ui.selected, NULL,
	      picture_file ? _("Send photo") : _("Send file"));
	set(&m.path, copy);
	set(&m.title, name);
	m.photo = picture_file;
	if (picture_file) {
		m.working = start_decode(fd, LOCAL, NULL, m.serial, TRUE);
		if (!m.working)
			set(&m.note, _("Could not read this image."));
	} else
		close(fd);
}

struct attachment_choice {
	char *parent, *title, *images, *name, *path;
	GCancellable *cancel;
	guint event, epoch, serial;
	gboolean save, failed;
};

static struct {
	struct ui_window_export *parent;
	GThread *thread;
	GCancellable *cancel;
	guint event;
} chooser;

static void free_attachment_choice(struct attachment_choice *choice)
{
	g_object_unref(choice->cancel);
	g_free(choice->parent);
	g_free(choice->title);
	g_free(choice->images);
	g_free(choice->name);
	g_free(choice->path);
	g_free(choice);
}

static gpointer choose_attachment(gpointer data)
{
	struct attachment_choice *choice = data;

	g_autoptr(GError) error = NULL;

	if (choice->save)
		choice->path = line_choose_save_file(choice->parent,
						     choice->title,
						     choice->name,
						     choice->cancel, &error);
	else
		choice->path = line_choose_file(choice->parent, choice->title,
						choice->images, choice->cancel,
						&error);
	choice->failed =
		!choice->path &&
		!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);

	SDL_Event e = { 0 };

	e.type = choice->event;
	e.user.data1 = choice;

	return SDL_PushEvent(&e) == 1 ? NULL : choice;
}

/* save_name selects SaveFile with that proposed name, else OpenFile. */
static gboolean start_chooser(const char *save_name)
{
	if (chooser.thread)
		return FALSE;
	if (!chooser.event)
		chooser.event = SDL_RegisterEvents(1);
	if (chooser.event == (Uint32)-1)
		return FALSE;
	struct attachment_choice *choice = g_new0(struct attachment_choice, 1);

	choice->cancel = g_cancellable_new();
	choice->event = chooser.event;
	choice->epoch = m.epoch;
	choice->serial = m.serial;
	choice->save = save_name != NULL;
	choice->name = g_strdup(save_name);
	choice->title = g_strdup(save_name ? _("Save attachment") :
					     _("Choose an attachment"));
	if (!save_name && !ui.files)
		choice->images = g_strdup(_("Photo"));
	chooser.parent = ui_window_export(ui.window, &choice->parent);
	chooser.cancel = g_object_ref(choice->cancel);
	chooser.thread = line_thread_new("line-file-chooser", choose_attachment,
					 choice, LINE_STACK_DBUS, NULL);
	if (!chooser.thread) {
		g_clear_pointer(&chooser.parent, ui_window_unexport);
		g_clear_object(&chooser.cancel);
		free_attachment_choice(choice);
		return FALSE;
	}
	return TRUE;
}

static void open_attachment(void)
{
	if (chooser.thread || !ui.selected)
		return;
	if (!start_chooser(NULL))
		ui_status(_("Could not open this attachment."));
}

static void join_attachment(void)
{
	if (!chooser.thread)
		return;
	struct attachment_choice *undelivered = g_thread_join(chooser.thread);

	if (undelivered)
		free_attachment_choice(undelivered);
	chooser.thread = NULL;
	g_clear_object(&chooser.cancel);
	g_clear_pointer(&chooser.parent, ui_window_unexport);
}

static void cancel_attachment(void)
{
	if (chooser.cancel)
		g_cancellable_cancel(chooser.cancel);
}

static void stop_attachment(void)
{
	cancel_attachment();
	join_attachment();
	if (chooser.event && chooser.event != (Uint32)-1) {
		SDL_Event e;

		while (SDL_PeepEvents(&e, 1, SDL_GETEVENT, chooser.event,
				      chooser.event) == 1)
			free_attachment_choice(e.user.data1);
	}
}

static void open_directory_picker(void);
static void save_to(gboolean overwrite);

static void desktop_saved(struct attachment_choice *choice)
{
	if (!m.desktop_save || m.mode != PICK || !m.save ||
	    choice->epoch != m.epoch || choice->serial != m.serial)
		return;
	if (choice->path) {
		set(&m.path, choice->path);
		/* The desktop dialog already asked before replacing a file. */
		save_to(TRUE);
	} else if (choice->failed) {
		/* No usable portal: fall back to Avernella's own dialog. */
		m.desktop_save = FALSE;
		open_directory_picker();
		set(&m.note, _("The desktop save dialog is not available."));
	} else {
		close_overlay();
	}
	ui.dirty = TRUE;
}

static gboolean attachment_event(const SDL_Event *e)
{
	if (!chooser.event || e->type != chooser.event)
		return FALSE;
	struct attachment_choice *choice = e->user.data1;

	join_attachment();
	if (choice->save)
		desktop_saved(choice);
	else if (ui.connected && ui.selected && choice->epoch == m.epoch &&
		 (ui.photos || ui.files) && !ui_media_layer()) {
		if (choice->path)
			prepare_attachment(choice->path);
		else if (choice->failed)
			ui_status(
				_("Could not open the desktop file chooser."));
	}
	free_attachment_choice(choice);
	return TRUE;
}

static void unlink_path(gpointer path)
{
	g_unlink(path);
	g_free(path);
}

/*
 * Ctrl+V in the message bar: a copied picture opens the photo preview, as
 * in Discord, and a file copied in a file manager opens as an attachment.
 * FALSE leaves the paste to ordinary text.
 */
gboolean ui_media_paste(void)
{
	const struct clipboard_reader *c = clipboard_reader();

	if (!c || !ui.selected || m.mode != CLOSED || (!ui.photos && !ui.files))
		return FALSE;
	size_t count = 0;
	char **types = c->types(&count);

	if (!types)
		return FALSE;
	const char *extension = NULL,
		   *offered = ui.photos ? line_paste_image_type(
						  (const char *const *)types,
						  count, &extension) :
					  NULL;
	g_autofree char *mime = g_strdup(offered);
	gboolean files = FALSE;

	for (size_t i = 0; i < count; i++)
		files |= types[i] &&
			 !g_ascii_strcasecmp(types[i], "text/uri-list");
	c->release(types);
	if (mime) {
		g_autoptr(GError) error = NULL;
		size_t n = 0;
		void *data = c->get(mime, &n);

		g_autofree char *path =
			data ? line_paste_save(data, n, mime, &error) : NULL;

		if (data)
			c->release(data);
		if (!path) {
			ui_status(
				error ? error->message :
					_("Could not read the pasted picture."));
			return TRUE;
		}
		prepare_attachment(path);
		if (m.mode == PREVIEW && !g_strcmp0(m.path, path)) {
			m.paste = g_steal_pointer(&path);
			set(&m.title, _("Pasted image"));
		} else {
			g_unlink(path);
		}
		return TRUE;
	}
	if (!files)
		return FALSE;
	size_t n = 0;
	void *data = c->get("text/uri-list", &n);
	g_autofree char *file = data ? line_paste_file(data, n) : NULL;

	if (data)
		c->release(data);
	if (!file)
		return FALSE;
	prepare_attachment(file);
	return TRUE;
}

static gint compare_item(gconstpointer a, gconstpointer b)
{
	struct file_item *x = *(struct file_item **)a,
			 *y = *(struct file_item **)b;
	if (x->dir != y->dir)
		return x->dir ? -1 : 1;
	return g_utf8_collate(x->name, y->name);
}

static void edit_path(const char *path)
{
	if (!m.edit.value)
		m.edit.value = g_string_new("");
	g_string_assign(m.edit.value, path);
	m.edit.cursor = m.edit.anchor = (int)m.edit.value->len;
	m.edit.scroll = 0;
}

static void directory(const char *folder)
{
	g_autofree char *path = g_canonicalize_filename(folder, NULL);

	g_autoptr(GError) e = NULL;
	GDir *dir = g_dir_open(path, 0, &e);

	if (!dir) {
		set(&m.note, e->message);
		return;
	}
	g_clear_pointer(&m.entries, g_ptr_array_unref);
	m.entries = g_ptr_array_new_with_free_func(item_free);
	set(&m.directory, path);
	const char *name;

	while (m.entries->len < 8192 && (name = g_dir_read_name(dir))) {
		if (*name == '.' || !g_utf8_validate(name, -1, NULL))
			continue;
		g_autofree char *full = g_build_filename(path, name, NULL);
		gboolean isdir = g_file_test(full, G_FILE_TEST_IS_DIR);

		if (!isdir && (m.friend_qr || m.avatar_pick || !ui.files) &&
		    !is_image_path(name))
			continue;
		struct file_item *item = g_new0(struct file_item, 1);

		item->name = g_strdup(name);
		item->dir = isdir;
		g_ptr_array_add(m.entries, item);
	}
	g_dir_close(dir);
	g_ptr_array_sort(m.entries, compare_item);
	m.cursor = -1;
	m.offset = 0;
	set(&m.note,
	    m.entries->len == 8192 ?
		    _("Showing the first 8,192 entries. Enter a path to open another.") :
		    NULL);
	if (m.save) {
		g_autofree char *full = g_build_filename(path, m.title, NULL);

		edit_path(full);
	} else
		edit_path(path);
}

static void open_picker(gboolean save, Json *row, gboolean friend_qr)
{
	const char *downloads =
		save ? g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD) : NULL;
	const char *fallback =
		downloads && g_file_test(downloads, G_FILE_TEST_IS_DIR) ?
			downloads :
			g_get_home_dir();
	g_autofree char *dir = g_strdup(m.directory ? m.directory : fallback);
	const char *name = save ? ui_string(row, "filename", "attachment") :
				  _("Choose an attachment");
	g_autofree char *base = g_path_get_basename(name);
	g_autofree char *id = g_strdup(ui_string(row, "id", ""));

	begin(PICK, ui.selected, id, base);
	m.save = save;
	m.friend_qr = friend_qr;
	set(&m.directory, dir);
	/*
	 * Saving asks the desktop through xdg-desktop-portal, which also works
	 * inside Flatpak. Avernella's own dialog is the fallback.
	 */
	if (save && g_strcmp0(g_getenv("LINE_SAVE_DIALOG"), "builtin") &&
	    start_chooser(base)) {
		m.desktop_save = TRUE;
		set(&m.note, _("Choose where to save in the desktop dialog."));
		return;
	}
	open_directory_picker();
}

static void open_directory_picker(void)
{
	g_autofree char *dir = g_strdup(m.directory);

	directory(dir);
	SDL_StartTextInput();
}

void ui_friend_pick_qr(void)
{
	open_picker(FALSE, NULL, TRUE);
}

void ui_media_pick_avatar(void)
{
	open_picker(FALSE, NULL, FALSE);
	m.avatar_pick = TRUE;
	set(&m.title, _("Choose a profile picture"));
	directory(m.directory ? m.directory : g_get_home_dir());
}

void ui_friend_scan_file(const char *path)
{
	if (m.working)
		return;
	if (m.mode != PICK || !m.friend_qr) {
		begin(PICK, NULL, NULL, _("Read QR image"));
		m.friend_qr = TRUE;
	}
	int fd = open_regular(path, IMAGE_BOUND);

	if (fd < 0 || !start_decode(fd, FRIEND_QR, NULL, m.serial, FALSE)) {
		close_overlay();
		ui_friends_scan_result(NULL,
				       _("Could not open this QR image."));
		return;
	}
	m.working = TRUE;
	set(&m.note, _("Reading QR code…"));
}

static void save_to(gboolean overwrite)
{
	Json *p = args(m.chat, m.id);

	if (m.view_album)
		json_object_object_add(p, "album",
				       json_object_new_string(m.view_album));
	m.save_replace = overwrite;
	m.working = TRUE;
	set(&m.note, _("Saving…"));
	ui_rpc("saveFile", p, m.serial);
}

static void choose_path(void)
{
	if (!m.edit.value)
		return;
	g_autofree char *input = g_strdup(m.edit.value->str), *path = NULL;

	if (!strcmp(input, "~") || g_str_has_prefix(input, "~/"))
		path = g_build_filename(g_get_home_dir(), input + 1, NULL);
	else
		path = g_canonicalize_filename(input, m.directory);
	if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
		directory(path);
		return;
	}
	if (m.friend_qr) {
		ui_friend_scan_file(path);
		return;
	}
	if (m.avatar_pick) {
		g_autofree char *chosen = g_strdup(path);

		clear_overlay(CLOSED);
		if (ui_openchat_active())
			ui_openchat_avatar_picked(chosen);
		else if (ui_groups_active())
			ui_groups_avatar_picked(chosen);
		else
			ui_profile_picture_chosen(chosen);
		return;
	}
	if (!m.save) {
		prepare_attachment(path);
		return;
	}
	set(&m.path, path);
	if (g_file_test(path, G_FILE_TEST_EXISTS)) {
		m.mode = REPLACE;
		set(&m.note, _("Replace the existing file?"));
		SDL_StopTextInput();
	} else
		save_to(FALSE);
}

static void choose_item(int pos, gboolean open)
{
	if (!m.entries || pos < 0 || (guint)pos >= m.entries->len)
		return;
	struct file_item *f = g_ptr_array_index(m.entries, pos);

	m.cursor = pos;
	g_autofree char *path = g_build_filename(m.directory, f->name, NULL);

	edit_path(path);
	if (open)
		choose_path();
	ui.dirty = TRUE;
}

enum message_action {
	A_REPLY,
	A_COPY,
	A_REACT,
	A_VIEW,
	A_SAVE,
	A_UNSEND,
	A_COPY_IMAGE,
	A_FORWARD,
	A_ANNOUNCE,
	A_MENTION,
	A_PLAY_VIDEO,
	A_PLAY_SOUND,
	A_DESTROY,
	A_REPORT,
	A_THREAD
};

static gboolean openchat_can_destroy(void)
{
	if (!ui.selected || ui.selected[0] != 'm')
		return FALSE;
	Json *chat = ui_selected_chat();
	const char *role = ui_string(chat, "myRole", "");

	return !strcmp(role, "admin") || !strcmp(role, "coadmin");
}

static int actions(enum message_action *out)
{
	if (ui_is_chat_event(m.row)) {
		out[0] = A_COPY;
		return 1;
	}
	int n = 0;

	out[n++] = A_REPLY;
	const char *kind = ui_string(m.row, "type", "text");

	if (!json_object_get_boolean(ui_field(m.row, "unreadable")) &&
	    (!strcmp(kind, "text") || !strcmp(kind, "link") ||
	     !strcmp(kind, "location") || !strcmp(kind, "contact")) &&
	    *ui_string(m.row, "text", ""))
		out[n++] = A_COPY;
	out[n++] = A_REACT;
	if (ui_is_photo(m.row)) {
		out[n++] = A_VIEW;
		if (image_clipboard())
			out[n++] = A_COPY_IMAGE;
	}
	if (ui_is_video(m.row))
		out[n++] = A_PLAY_VIDEO;
	if (!strcmp(kind, "audio") ||
	    (!strcmp(kind, "sticker") &&
	     json_object_get_boolean(ui_field(m.row, "hasSound"))))
		out[n++] = A_PLAY_SOUND;
	if (ui.files && (file_kind(m.row) || photo_kind(m.row)))
		out[n++] = A_SAVE;
	gboolean text =
		!strcmp(kind, "text") &&
		!json_object_get_boolean(ui_field(m.row, "unreadable")) &&
		*ui_string(m.row, "text", "");

	if (text || !strcmp(kind, "photo") || !strcmp(kind, "sticker") ||
	    !strcmp(kind, "location") || !strcmp(kind, "contact") ||
	    file_kind(m.row))
		out[n++] = A_FORWARD;
	if (text)
		out[n++] = A_ANNOUNCE;
	if (ui.selected && !json_object_get_boolean(ui_field(m.row, "own")) &&
	    ((ui.selected[0] == 'c' &&
	      ui_string(m.row, "senderId", "")[0] == 'u') ||
	     (ui.selected[0] == 'm' &&
	      ui_string(m.row, "senderId", "")[0] == 'p')))
		out[n++] = A_MENTION;
	if (json_object_get_boolean(ui_field(m.row, "own")))
		out[n++] = A_UNSEND;
	else if (openchat_can_destroy())
		out[n++] = A_DESTROY;
	if (!json_object_get_boolean(ui_field(m.row, "own")) && ui.selected &&
	    ui.selected[0] == 'm')
		out[n++] = A_REPORT;
	if (ui.selected && ui.selected[0] == 'm' &&
	    g_strcmp0(ui_string(m.row, "type", ""), "chat_event"))
		out[n++] = A_THREAD;
	return n;
}

static const char *const reaction_names[] = { "nice", "love", "fun", "amazing",
					      "sad",  "omg",  "none" };
static const char *const reaction_labels[] = {
	N_("Like"), N_("Love"),	     N_("Laugh"),	   N_("Amazing"),
	N_("Sad"),  N_("Surprised"), N_("Remove reaction")
};

static void menu_action(enum message_action a)
{
	switch (a) {
	case A_REPLY:
		set(&ui.reply_chat, m.chat);
		set(&ui.reply_id, m.id);
		set(&m.reply_text, ui_string(m.row, "from", "message"));
		close_overlay();
		break;
	case A_COPY: {
		g_autofree char *selected = ui_history_selection_text(m.row);
		gboolean ok =
			SDL_SetClipboardText(
				selected ? selected :
					   ui_string(m.row, "text", "")) == 0;
		close_overlay();
		ui_status(ok ? _("Text copied.") :
			       _("Could not copy this message."));
		break;
	}
	case A_COPY_IMAGE:
		picture(m.row);
		m.copying = TRUE;
		set(&m.title, _("Copy image"));
		set(&m.note, _("Preparing image…"));
		break;
	case A_REACT:
		m.mode = REACT;
		m.cursor = 0;
		break;
	case A_VIEW:
		picture(m.row);
		break;
	case A_PLAY_VIDEO:
		open_video(m.row);
		break;
	case A_PLAY_SOUND: {
		gboolean sticker =
			!strcmp(ui_string(m.row, "type", ""), "sticker");
		Json *p = args(m.chat, m.id);

		close_overlay();
		ui_rpc(sticker ? "stickerSound" : "openAudio", p, 0);
		break;
	}
	case A_SAVE:
		open_picker(TRUE, m.row, FALSE);
		break;
	case A_FORWARD:
	case A_ANNOUNCE: {
		Json *row = json_object_get(m.row);

		close_overlay();
		if (a == A_FORWARD)
			ui_chat_tools_forward(row);
		else
			ui_chat_tools_announce(row);
		json_object_put(row);
		break;
	}
	case A_MENTION: {
		g_autofree char *id =
			g_strdup(ui_string(m.row, "senderId", ""));
		g_autofree char *name =
			g_strdup(ui_string(m.row, "from", "LINE"));

		close_overlay();
		ui_mention_member(id, name);
		break;
	}
	case A_UNSEND:
		m.mode = UNSEND;
		set(&m.note, _("Remove this message from the conversation?"));
		break;
	case A_DESTROY: {
		Json *p = args(m.chat, m.id);

		close_overlay();
		ui_rpc("squareDestroyMessage", p, 0);
		break;
	}
	case A_REPORT: {
		g_autofree char *chat = g_strdup(m.chat);
		g_autofree char *id = g_strdup(m.id);

		close_overlay();
		ui_openchat_report_message(chat, id);
		break;
	}
	case A_THREAD: {
		g_autofree char *chat = g_strdup(m.chat);
		g_autofree char *id = g_strdup(m.id);
		g_autofree char *thread =
			g_strdup(ui_string(m.row, "threadMid", NULL));

		close_overlay();
		ui_openchat_open_thread(chat, id, thread);
		break;
	}
	}
	ui.dirty = TRUE;
}

static void menu_row(Json *row)
{
	if (!row || !*ui_string(row, "id", ""))
		return;
	Json *owned = json_object_get(row);

	begin(MENU, ui.selected, ui_string(row, "id", ""), "Message actions");
	m.row = owned;
	m.cursor = 0;
}

static gboolean call_active(void)
{
	return m.call_chat && m.call_state && strcmp(m.call_state, "ended");
}

static gboolean call_docked(void)
{
	return call_active() && m.mode != CALL && m.mode != DIAL &&
	       g_strcmp0(m.call_state, "incoming");
}

enum {
	CALL_DOCK_HEIGHT = 56
};

/*
 * A connected or dialing call shows as a stage at the top of its chat, and
 * the messages and composer stay usable underneath.
 */
static gboolean call_stage_inline(void)
{
	return (m.mode == CALL || m.mode == DIAL) &&
	       g_strcmp0(m.call_state, "incoming");
}

/*
 * A call, a dial or a playing clip presents through the GPU, so the
 * renderer must keep its device while the window is hidden.
 */
gboolean ui_media_holds_gpu(void)
{
	return m.mode == CALL || m.mode == DIAL ||
#if LINE_MEDIA_PLAYER
	       m.player ||
#endif
	       m.playback;
}

int ui_media_stage_height(void)
{
	if (!call_stage_inline())
		return 0;
	int avail = ui_media_content_height() - UI_HEADER_H - 1 - 80;
	gboolean video = m.mode == CALL &&
			 (m.video_call || m.peer_sharing || m.self_sharing);
	int h = video ? avail * 3 / 5 : 236;

	return CLAMP(h, 180, MAX(180, avail - 140));
}

int ui_media_content_height(void)
{
	return ui.height - (call_docked() ? CALL_DOCK_HEIGHT : 0);
}

static gboolean call_connected(void);

static gboolean group_call(void)
{
	const char *chat = m.mode == DIAL ? m.chat : m.call_chat;

	return chat && *chat == 'c';
}

static void sync_call_preview(void)
{
	gboolean paused = m.window_hidden || m.mode != CALL;

	if (!m.call_chat || !call_connected() || m.preview_paused == paused)
		return;
	m.preview_paused = paused;
	if (!paused)
		m.call_frames_since = g_get_monotonic_time();
	Json *p = args(m.call_chat, NULL);

	json_object_object_add(p, "visible", json_object_new_boolean(!paused));
	ui_rpc("callPreview", p, m.call_serial);
}

void ui_media_window_visibility(gboolean visible)
{
	if (!visible && !m.window_hidden)
		trim_cold_pixels();
	m.window_hidden = !visible;
	if (!visible)
		ui_media_leave_fullscreen();
	sync_call_preview();
}

static void request_self_frame(const char *chat);
static void request_share_frame(const char *chat);

static void show_call(void)
{
	if (m.mode == CALL)
		return;
	begin(CALL, m.call_chat, NULL, m.call_name);
	if (m.window_hidden)
		return;
	if (m.peer_sharing)
		request_share_frame(m.call_chat);
	if (group_call() && !m.video_ready)
		return;
	ui_rpc("callFrame", args(m.call_chat, NULL), m.serial);
	request_self_frame(m.call_chat);
}

static void minimize_call(void)
{
	if (!call_active() || !g_strcmp0(m.call_state, "incoming"))
		return;
	close_overlay();
}

void ui_media_chat_shown(void)
{
	if (!call_active() || !g_strcmp0(m.call_state, "incoming"))
		return;
	if (!g_strcmp0(ui.selected, m.call_chat)) {
		if (m.mode == CLOSED)
			show_call();
	} else if (m.mode == CALL || m.mode == DIAL) {
		minimize_call();
	}
}

static gboolean request_video;
static void call_rpc(const char *method);

static gboolean call_connected(void)
{
	return !g_strcmp0(m.call_state, "connected") ||
	       !g_strcmp0(m.call_state, "active");
}

/* Screen sharing needs a connected call; the backend checks the rest. */
static gboolean call_share_available(void)
{
	return m.mode == CALL && call_connected() &&
	       (!group_call() || m.video_ready || m.self_sharing);
}

/* Either side may turn its camera on once the call negotiated video. */
static gboolean call_camera_available(void)
{
	return m.mode == CALL && m.video_ready && call_connected() &&
	       !m.share_in_video;
}

static void confirm_call(gboolean video)
{
	if (call_active()) {
		show_call();
		return;
	}
	if (!ui_media_can_call(video))
		return;
	const char *peer = ui_string(ui_selected_chat(), "name", ui.selected);

	request_video = video;
	begin(CONFIRM_CALL, ui.selected, NULL, peer);
}

static void dial(void)
{
	if (call_active()) {
		show_call();
		return;
	}
	if (g_strcmp0(ui.selected, m.chat) ||
	    !ui_media_can_call(request_video)) {
		close_overlay();
		return;
	}
	m.call_serial++;
	begin(DIAL, m.chat, NULL, m.title);
	if (request_video)
		set(&m.call_note,
		    _("Your camera and microphone start when the call connects."));
	else
		set(&m.call_note, NULL);
	call_rpc("callStart");
}

static void call_rpc(const char *method)
{
	if (m.call_working)
		return;
	Json *p = args(m.mode == DIAL ? m.chat : m.call_chat, NULL);

	if (!strcmp(method, "callMute"))
		json_object_object_add(p, "muted",
				       json_object_new_boolean(!m.muted));
	if (!strcmp(method, "callStart"))
		json_object_object_add(p, "video",
				       json_object_new_boolean(request_video));
	if (!strcmp(method, "callCamera"))
		json_object_object_add(
			p, "enabled",
			json_object_new_boolean(!m.camera_enabled));
	if (!strcmp(method, "callShare")) {
		json_object_object_add(
			p, "enabled", json_object_new_boolean(!m.self_sharing));
		m.share_working = TRUE;
	}
	ui_rpc(method, p, m.call_serial);
	m.call_working = TRUE;
	ui.dirty = TRUE;
}

static void request_share_frame(const char *chat)
{
	Json *share = args(chat, NULL);

	json_object_object_add(share, "share", json_object_new_boolean(TRUE));
	ui_rpc("callFrame", share, m.call_serial);
}

static void stop_picture(struct call_picture *picture, enum stage_tile tile)
{
	if (m.fullscreen_tile == tile)
		ui_media_leave_fullscreen();
	clear_picture(picture);
}

static void request_self_frame(const char *chat)
{
	if (!m.camera_enabled || m.share_in_video) {
		if (has_picture(&m.self_frame)) {
			stop_picture(&m.self_frame, TILE_SELF);
			ui.dirty = TRUE;
		}
		return;
	}
	Json *self = args(chat, NULL);

	json_object_object_add(self, "self", json_object_new_boolean(TRUE));
	ui_rpc("callFrame", self, m.serial);
}

static gboolean call_member_id(const char *id)
{
	return id[0] == 'u' && strlen(id) == 33 &&
	       strspn(id + 1, "0123456789abcdefABCDEF") == 32;
}

static void update_call_participants(Json *members)
{
	if (!json_object_is_type(members, json_type_array))
		return;
	size_t count = MIN(json_object_array_length(members), 500);

	g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
	Json *roster = json_object_new_array_ext((int)count);

	for (size_t i = 0; i < count; i++) {
		Json *member = json_object_array_get_idx(members, i);
		const char *id = ui_string(member, "id", "");
		const char *name = ui_string(member, "name", "");

		if (!call_member_id(id) || !g_utf8_validate(name, -1, NULL) ||
		    g_hash_table_contains(seen, id))
			continue;
		g_hash_table_add(seen, (gpointer)id);
		json_object_array_add(roster, json_object_get(member));
	}
	g_clear_pointer(&m.call_participants, json_object_put);
	m.call_participants = roster;
	ui.dirty = TRUE;
}

void ui_media_call_event(Json *p)
{
	const char *event = ui_string(p, "event", "");
	const char *chat = ui_string(p, "chat", "");

	if (!strcmp(event, "call_reception")) {
		int stage = json_object_get_int(ui_field(p, "stage"));

		if (call_active() && chat[0] == 'c' &&
		    !g_strcmp0(m.call_chat, chat) && stage > (int)m.reception &&
		    stage <= LINE_MEDIA_PLAYABLE) {
			m.reception = stage;
			ui.dirty = TRUE;
		}
		return;
	}
	if (!strcmp(event, "call_participants")) {
		if (call_active() && chat[0] == 'c' &&
		    !g_strcmp0(chat, m.call_chat))
			update_call_participants(ui_field(p, "participants"));
		return;
	}
	if (!strcmp(event, "call_video_peer")) {
		if (!call_active() || chat[0] != 'c' ||
		    g_strcmp0(chat, m.call_chat))
			return;
		const char *id = ui_string(p, "id", "");
		const char *peer = *id ? id : NULL;
		gint64 changed =
			json_object_get_int64(ui_field(p, "changedAt"));

		if ((peer && !call_member_id(peer)) ||
		    changed <= m.peer_video_since)
			return;
		set(&m.call_video_peer, peer);
		m.peer_video_since = changed;
		/* Invalidate pictures and replies still queued for the old source. */
		m.serial++;
		if (m.call_frame.decoded_at < changed)
			stop_picture(&m.call_frame, TILE_PEER);
		ui.dirty = TRUE;
		return;
	}
	if (!strcmp(event, "call_frame") || !strcmp(event, "call_self_frame")) {
		if (m.mode == CALL && *chat && !g_strcmp0(chat, m.call_chat)) {
			if (!strcmp(event, "call_frame"))
				ui_rpc("callFrame", args(chat, NULL), m.serial);
			else
				request_self_frame(chat);
		}
		return;
	}
	if (!strcmp(event, "call_share_frame")) {
		if (m.mode == CALL && *chat && !g_strcmp0(chat, m.call_chat))
			request_share_frame(chat);
		return;
	}
	if (!strcmp(event, "call_share")) {
		if (!*chat || g_strcmp0(chat, m.call_chat))
			return;
		Json *peer = ui_field(p, "peerSharing"),
		     *self = ui_field(p, "selfSharing");

		if (peer) {
			gboolean was = m.peer_sharing;
			gboolean sharing = json_object_get_boolean(peer);

			if (!sharing) {
				gint64 stop = json_object_get_int64(
					ui_field(p, "changedAt"));

				m.share_ended_at =
					stop ? stop : g_get_monotonic_time();
				/* A newer share can arrive on the frame socket first. */
				sharing = m.share_frame.decoded_at >
					  m.share_ended_at;
			}
			m.peer_sharing = sharing;
			if (m.peer_sharing != was)
				ui_sound_play(m.peer_sharing ?
						      CHIP_SHARE_START :
						      CHIP_SHARE_STOP);
			if (m.peer_sharing) {
				/* Like Discord, a new stream takes the stage. */
				if (!was)
					m.focus = TILE_PEER_SCREEN;
			} else {
				stop_picture(&m.share_frame, TILE_PEER_SCREEN);
				if (m.focus == TILE_PEER_SCREEN)
					m.focus = 0;
			}
		}
		if (self) {
			gboolean was = m.self_sharing;

			m.self_sharing = json_object_get_boolean(self);
			if (m.self_sharing != was)
				ui_sound_play(m.self_sharing ?
						      CHIP_SHARE_START :
						      CHIP_SHARE_STOP);
			m.share_in_video = json_object_get_boolean(
				ui_field(p, "shareInVideo"));
			m.share_working = FALSE;
			if (m.share_in_video)
				stop_picture(&m.self_frame, TILE_SELF);
			if ((!m.self_sharing && m.focus == 3) ||
			    (m.share_in_video && m.focus == 2))
				m.focus = 0;
		}
		if (ui_field(p, "message"))
			set(&m.call_note, _(ui_string(p, "message", NULL)));
		ui.dirty = TRUE;
		return;
	}
	if (!strcmp(event, "call_camera_error")) {
		if (!call_active() || (*chat && g_strcmp0(chat, m.call_chat)) ||
		    !m.video_ready)
			return;
		m.camera_enabled = FALSE;
		stop_picture(&m.self_frame, TILE_SELF);
		set(&m.call_note,
		    ui_string(p, "message", "The camera stopped."));
		ui.dirty = TRUE;
		return;
	}
	const char *state = ui_string(p, "state",
				      !strcmp(ui_string(p, "event", ""),
					      "call_incoming") ?
					      "incoming" :
					      ""),
		   *who = ui_string(p, "name", chat);
	if (!strcmp(ui_string(p, "event", ""), "call_error")) {
		set(&m.call_error,
		    _(ui_string(p, "message",
				ui_string(p, "error", "Call failed."))));
		set(&m.call_note, m.call_error);
		m.call_working = FALSE;
		ui_status(m.call_note);
		return;
	}
	if (!strcmp(state, "ended") || !strcmp(state, "failed") ||
	    !strcmp(state, "idle")) {
		ui_sound_stop_loop();
		if (m.call_chat)
			ui_sound_play(CHIP_HANGUP);
		if (m.mode == CALL || m.mode == DIAL)
			close_overlay();
		set(&m.call_state, NULL);
		set(&m.call_chat, NULL);
		set(&m.call_note, NULL);
		g_clear_pointer(&m.call_participants, json_object_put);
		m.call_working = FALSE;
		m.call_serial++;
		clear_call_frame();
		ui_status(m.call_error ?
				  m.call_error :
				  ui_string(p, "message", "Call ended."));
		g_clear_pointer(&m.call_error, g_free);
		return;
	}
	if (!*chat || (!strcmp(state, "incoming") && !ui.incoming_calls))
		return;
	gboolean new_call = g_strcmp0(chat, m.call_chat) != 0 || !call_active();
	gboolean connected = !strcmp(state, "connected") ||
			     !strcmp(state, "active");
	gboolean newly_connected = connected && g_strcmp0(m.call_state, state);
	Json *video = ui_field(p, "video");
	Json *camera = ui_field(p, "cameraEnabled");
	gboolean video_ready = json_object_get_boolean(video);
	gboolean video_changed = FALSE;

	if (!new_call &&
	    (!g_strcmp0(m.call_state, "active") ||
	     !g_strcmp0(m.call_state, "connected")) &&
	    strcmp(state, "active") && strcmp(state, "connected"))
		return;
	if (new_call) {
		if (m.mode != DIAL)
			m.call_serial++;
		g_clear_pointer(&m.call_error, g_free);
		clear_call_frame();
		g_clear_pointer(&m.call_participants, json_object_put);
		m.video_call = video_ready;
		m.video_ready = FALSE;
		m.camera_enabled = m.video_call;
	}
	if (connected && video) {
		gboolean show_video = video_ready &&
				      (m.video_call || !camera ||
				       json_object_get_boolean(camera));

		video_changed = m.video_ready != video_ready;
		m.video_ready = video_ready;
		if (!video_ready && (m.fullscreen_tile == TILE_PEER ||
				     m.fullscreen_tile == TILE_SELF))
			ui_media_leave_fullscreen();
		m.video_call = show_video || has_picture(&m.call_frame);
		if (camera)
			m.camera_enabled = json_object_get_boolean(camera);
		else if (video_changed)
			m.camera_enabled = video_ready;
		if (!m.camera_enabled && has_picture(&m.self_frame))
			stop_picture(&m.self_frame, TILE_SELF);
	}
	if (!ui_field(p, "name")) {
		for (size_t i = 0;
		     ui.chats && i < json_object_array_length(ui.chats); i++) {
			Json *c = json_object_array_get_idx(ui.chats, i);

			if (!g_strcmp0(ui_string(c, "id", ""), chat)) {
				who = ui_string(c, "name", chat);
				break;
			}
		}
	}
	set(&m.call_name, who);
	set(&m.call_chat, chat);
	set(&m.call_state, state);
	if (chat[0] == 'c')
		update_call_participants(ui_field(p, "participants"));
	if (ui_field(p, "muted"))
		m.muted = json_object_get_boolean(ui_field(p, "muted"));
	else if (new_call)
		m.muted = FALSE;
	m.can_mute = ui.mute_calls &&
		     (!ui_field(p, "canMute") ||
		      json_object_get_boolean(ui_field(p, "canMute")));
	if (new_call || m.mode == DIAL)
		begin(CALL, chat, NULL, who);
	if (newly_connected)
		sync_call_preview();
	if (newly_connected || video_changed)
		set(&m.call_note, ui_string(p, "message", NULL));
	if (m.mode == CALL && !m.window_hidden && m.video_ready &&
	    (newly_connected || video_changed)) {
		ui_rpc("callFrame", args(chat, NULL), m.serial);
		request_self_frame(chat);
	}
	if (new_call && m.video_call && !strcmp(state, "incoming"))
		set(&m.call_note,
		    _("Accepting starts your camera and microphone."));
	/* The ringtone and ringback last only while the call rings. */
	if (strcmp(state, "incoming") && strcmp(state, "ringing"))
		ui_sound_stop_loop();
	if (newly_connected)
		ui_sound_play(CHIP_CONNECTED);
	else if (!strcmp(state, "incoming"))
		ui_sound_loop(CHIP_RINGTONE);
	else if (!strcmp(state, "ringing"))
		ui_sound_loop(CHIP_RINGBACK);
	m.call_working = FALSE;
	ui.dirty = TRUE;
}

static void update_call_picture(int fd, int width, int height, int rotation,
				gboolean self, gboolean share,
				gboolean camera_enabled, gboolean screen,
				gint64 decoded_at, struct dmabuf_lease *surface)
{
	if (share && (decoded_at < m.call_frames_since ||
		      decoded_at <= m.share_ended_at ||
		      decoded_at < m.share_frame.decoded_at))
		return;
	if (!self && !share && decoded_at &&
	    (decoded_at < m.call_frames_since ||
	     decoded_at < m.peer_video_since ||
	     decoded_at < m.call_frame.decoded_at))
		return;
	if (m.window_hidden)
		return;
	if (rotation < 0 || rotation >= 360 || rotation % 90)
		rotation = 0;

	if (!line_preview_size_valid(width, height, share))
		return;
	size_t size = line_camera_i420_size(width, height);
	void *pixels = NULL;

	if (!surface) {
		struct stat st;
		int required = F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK;
		int seals = fcntl(fd, F_GET_SEALS);

		pixels = MAP_FAILED;

		if (seals >= 0 && (seals & required) == required &&
		    !fstat(fd, &st) && (size_t)st.st_size == size)
			pixels =
				mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
		if (pixels == MAP_FAILED)
			return;
	}
	struct call_picture *picture = share ? &m.share_frame :
				       self  ? &m.self_frame :
					       &m.call_frame;
	gboolean first = !has_picture(picture);
	gboolean source_changed = picture->screen != screen;

	if (picture->frame.width != (unsigned int)width ||
	    picture->frame.height != (unsigned int)height)
		clear_picture(picture);
	else if (picture->pixels)
		munmap(picture->pixels, picture->size);
	if (picture->frame.rotation != (unsigned int)rotation)
		picture->view.w = 0;
	g_clear_pointer(&picture->dmabuf, drop_surface);
	if (surface) {
		hold_surface(surface);
		picture->dmabuf = surface;
	}
	picture->pixels = pixels;
	picture->screen = screen;
	picture->decoded_at = decoded_at;
	picture->generation = ++picture_generation;
	picture->size = size;
	if (surface)
		picture->frame = (struct line_camera_frame){ .width = width,
							     .height = height };
	else
		line_camera_i420_frame(&picture->frame, pixels, width, height);
	picture->frame.rotation = rotation;
	picture->upload = picture->convert = TRUE;
	enum stage_tile tile = share ? TILE_PEER_SCREEN :
			       self  ? TILE_SELF :
				       TILE_PEER;
	gboolean visible = !m.fullscreen_tile || m.fullscreen_tile == tile;

	if (share) {
		if (first && !g_strcmp0(g_getenv("LINE_GROUP_CALL_STATS"), "1"))
			g_printerr(
				"group-stats share-window width=%d height=%d visible=%d\n",
				width, height, visible);
		if (!m.peer_sharing)
			m.focus = TILE_PEER_SCREEN;
		m.peer_sharing = TRUE;
		if (!visible)
			return;
		if ((ui.renderer || ui_gpu_active()) && picture->view.w > 0 &&
		    !first)
			ui.video_dirty = TRUE;
		else
			ui.dirty = TRUE;
		return;
	}
	if (self)
		m.video_call = TRUE;
	else if (!m.video_call) {
		m.video_call = TRUE;
		m.video_ready = TRUE;
		m.camera_enabled = camera_enabled;
		set(&m.call_note, NULL);
	}
	if (!visible)
		return;
	if (first && !g_strcmp0(g_getenv("LINE_CALL_DEBUG"), "1"))
		g_printerr("line-call video first frame reached window\n");
	if (!source_changed && (ui.renderer || ui_gpu_active()) &&
	    picture->view.w > 0)
		ui.video_dirty = TRUE;
	else
		ui.dirty = TRUE;
}

static void preview_frame(const struct line_preview_frame *frame, int fd,
			  struct dmabuf_lease *surface)
{
	gboolean self = frame->source == LINE_PREVIEW_SELF;
	gboolean share = frame->source == LINE_PREVIEW_SCREEN;

	if (m.mode != CALL || g_strcmp0(frame->chat, m.call_chat) ||
	    frame->decoded_at < m.call_frames_since ||
	    (self && (!m.camera_enabled || m.share_in_video)))
		return;
	update_call_picture(fd, frame->width, frame->height, frame->rotation,
			    self, share, frame->camera_enabled,
			    frame->screen && group_call() && !self && !share,
			    frame->decoded_at, surface);
}

void ui_media_preview_frame(const struct line_preview_frame *frame, int fd)
{
	preview_frame(frame, fd, NULL);
}

void ui_media_dmabuf_frame(const struct line_preview_frame *frame, int fd,
			   int release_fd)
{
	const struct line_dmabuf_layout *d = &frame->layout;
	struct dmabuf_lease *surface = g_new0(struct dmabuf_lease, 1);

	g_atomic_ref_count_init(&surface->refs);
	surface->release_fd = release_fd;
	surface->gpu = (struct gpu_dmabuf){
		.fd = fd,
		.width = d->width,
		.height = d->height,
		.offset = { d->offset[0], d->offset[1] },
		.stride = { d->stride[0], d->stride[1] },
		.crop_x = d->crop_x,
		.crop_y = d->crop_y,
		.modifier = d->modifier,
		.full_range = d->full_range,
		.lease = surface,
		.retain = hold_surface,
		.release = drop_surface,
	};
	if (ui_gpu_dmabuf_supported())
		preview_frame(frame, -1, surface);
	else
		(void)send(release_fd, "R", 1, MSG_NOSIGNAL | MSG_DONTWAIT);
	drop_surface(surface);
}

static void video_frame(Json *result, gboolean self, gboolean share)
{
	int width = json_object_get_int(ui_field(result, "width"));
	int height = json_object_get_int(ui_field(result, "height"));

	if (!line_preview_size_valid(width, height, share) ||
	    strcmp(ui_string(result, "format", ""), "i420"))
		return;
	int fd = lease_fd(result, line_camera_i420_size(width, height));

	if (fd < 0)
		return;
	update_call_picture(
		fd, width, height,
		json_object_get_int(ui_field(result, "rotation")), self, share,
		json_object_get_boolean(ui_field(result, "cameraEnabled")),
		!self && !share && group_call() &&
			json_object_get_boolean(ui_field(result, "screen")),
		json_object_get_int64(ui_field(result, "decodedAt")), NULL);
	close(fd);
}

static gboolean upload_call_frame(struct call_picture *picture)
{
	const struct line_camera_frame *frame = &picture->frame;

	if (!ui.renderer || picture->texture_failed)
		return FALSE;
	if (!picture->texture) {
		/* Match the software path's limited-range VP8 colors. */
		SDL_SetYUVConversionMode(SDL_YUV_CONVERSION_BT601);
		picture->texture =
			SDL_CreateTexture(ui.renderer, SDL_PIXELFORMAT_IYUV,
					  SDL_TEXTUREACCESS_STREAMING,
					  frame->width, frame->height);
		if (!picture->texture)
			goto failed;
		SDL_SetTextureScaleMode(picture->texture, SDL_ScaleModeLinear);
	}
	if (picture->upload &&
	    SDL_UpdateYUVTexture(picture->texture, NULL, frame->plane[0],
				 frame->stride[0], frame->plane[1],
				 frame->stride[1], frame->plane[2],
				 frame->stride[2]) < 0)
		goto failed;
	picture->upload = FALSE;
	return TRUE;
failed:
	g_clear_pointer(&picture->texture, SDL_DestroyTexture);
	picture->texture_failed = TRUE;
	return FALSE;
}

static gboolean draw_call_frame(struct call_picture *picture, Rect box)
{
	const struct line_camera_frame *frame = &picture->frame;

	if (!has_picture(picture) || box.w <= 0 || box.h <= 0)
		return FALSE;
	if (picture->dmabuf && !ui_gpu_active())
		return FALSE;
	if (ui_gpu_active() || upload_call_frame(picture)) {
		gboolean sideways = frame->rotation == 90 ||
				    frame->rotation == 270;
		float scale = MIN((float)box.w / (sideways ? frame->height :
							     frame->width),
				  (float)box.h / (sideways ? frame->width :
							     frame->height));
		float w = frame->width * scale, h = frame->height * scale;

		picture->view = (SDL_FRect){ box.x + (box.w - w) / 2,
					     box.y + (box.h - h) / 2, w, h };
		return TRUE;
	}
	if (!picture->surface) {
		picture->surface = cairo_image_surface_create(
			CAIRO_FORMAT_RGB24, frame->width, frame->height);
		if (cairo_surface_status(picture->surface) !=
		    CAIRO_STATUS_SUCCESS) {
			g_clear_pointer(&picture->surface,
					cairo_surface_destroy);
			return FALSE;
		}
	}
	if (picture->convert) {
		cairo_surface_flush(picture->surface);
		line_camera_xrgb(frame, (guint32 *)cairo_image_surface_get_data(
						picture->surface));
		cairo_surface_mark_dirty(picture->surface);
		picture->convert = FALSE;
	}
	ui_draw_rotated_image(picture->surface, box, frame->rotation);
	return TRUE;
}

enum {
	FULLSCREEN_BAR_H = 40
};

/* Stage tile numbers match the existing focus selection. */
static struct call_picture *tile_picture(enum stage_tile tile)
{
	switch (tile) {
	case TILE_PEER:
		return &m.call_frame;
	case TILE_SELF:
		return m.camera_enabled && !m.share_in_video ? &m.self_frame :
							       NULL;
	case TILE_PEER_SCREEN:
		return m.peer_sharing ? &m.share_frame : NULL;
	default:
		return NULL;
	}
}

static gboolean enter_fullscreen(enum stage_tile tile)
{
	struct call_picture *picture = tile_picture(tile);

	if (m.mode != CALL || !call_connected() || !has_picture(picture))
		return FALSE;
	if (!(SDL_GetWindowFlags(ui.window) & SDL_WINDOW_FULLSCREEN)) {
		if (SDL_SetWindowFullscreen(
			    ui.window, SDL_WINDOW_FULLSCREEN_DESKTOP) < 0) {
			ui_status(_(
				"Full screen is unavailable on this display."));
			return FALSE;
		}
		m.window_expanded = TRUE;
	}
	m.saw_fullscreen =
		(SDL_GetWindowFlags(ui.window) & SDL_WINDOW_FULLSCREEN) != 0;
	m.fullscreen_tile = tile;
	m.call_frame.view.w = m.self_frame.view.w = m.share_frame.view.w = 0;
	memset(m.fullscreen_button, 0, sizeof(m.fullscreen_button));
	SDL_StopTextInput();
	ui.dirty = TRUE;
	return TRUE;
}

static Rect fullscreen_exit(void)
{
	int w = MIN(144, MAX(1, ui.width - 12));

	return (Rect){ ui.width - w - 6, 4, w, FULLSCREEN_BAR_H - 8 };
}

static const char *video_peer_name(char **label)
{
	if (!group_call())
		return m.call_name;
	size_t count = m.call_participants ?
			       json_object_array_length(m.call_participants) :
			       0;

	for (size_t i = 0; m.call_video_peer && i < count; i++) {
		Json *member =
			json_object_array_get_idx(m.call_participants, i);
		const char *id = ui_string(member, "id", "");
		const char *name = ui_string(member, "name", "");

		if (!strcmp(id, m.call_video_peer) && *name) {
			if (!m.call_frame.screen)
				return name;
			*label = g_strdup_printf(_("%s's screen"), name);
			return *label;
		}
	}
	if (m.call_frame.screen)
		return _("Shared screen");
	return has_picture(&m.call_frame) ? _("Video call") :
					    _("Waiting for video…");
}

void ui_media_draw_fullscreen(void)
{
	struct call_picture *picture = tile_picture(m.fullscreen_tile);
	Rect exit = fullscreen_exit();
	Rect area = { 0, FULLSCREEN_BAR_H, ui.width,
		      MAX(0, ui.height - FULLSCREEN_BAR_H) };
	g_autofree char *label = NULL;
	const char *name = m.fullscreen_tile == TILE_SELF ?
				   (ui.name ? ui.name : _("You")) :
			   m.fullscreen_tile == TILE_PEER_SCREEN ?
				   _("Shared screen") :
				   video_peer_name(&label);

	m.call_frame.view.w = m.self_frame.view.w = m.share_frame.view.w = 0;
	ui_draw_box((Rect){ 0, 0, ui.width, ui.height }, 0);
	if (!picture || !draw_call_frame(picture, area))
		ui_draw_centered(_("Waiting for video…"), area, 15, 500,
				 UI_BODY);
	ui_draw_box((Rect){ 0, 0, ui.width, FULLSCREEN_BAR_H }, UI_RAIL);
	if (exit.x > 20)
		ui_draw_label(name ? name : _("Video call"),
			      (Rect){ 12, 10, exit.x - 18, 24 }, 15, 600,
			      UI_HEADING, FALSE);
	ui_draw_button(exit, _("Exit full screen"), FALSE);
}

static const char *call_state_label(void)
{
	if (m.mode == DIAL)
		return m.call_working ? _("Calling…") : "";
	if (call_connected()) {
		if (group_call() && ui.self_id && *ui.self_id &&
		    m.call_participants &&
		    json_object_array_length(m.call_participants)) {
			if (json_object_array_length(m.call_participants) ==
			    1) {
				Json *member = json_object_array_get_idx(
					m.call_participants, 0);
				if (!strcmp(ui_string(member, "id", ""),
					    ui.self_id))
					return _("Waiting for others to join");
			}
			if (m.reception == LINE_MEDIA_WAITING)
				return _("Waiting for incoming media…");
			if (m.reception == LINE_MEDIA_RECEIVING)
				return _("Waiting for playback…");
		}
		return _("Connected");
	}
	if (!g_strcmp0(m.call_state, "incoming"))
		return m.video_call ? _("Incoming Video Call…") :
				      _("Incoming Call…");
	if (!g_strcmp0(m.call_state, "outgoing") ||
	    !g_strcmp0(m.call_state, "ringing"))
		return _("Ringing…");
	return _("Connecting…");
}

static Rect dock_button(int position)
{
	return (Rect){ ui.width - 12 - position * 44, ui.height - 46, 36, 36 };
}

static Rect dock_open(void)
{
	return (Rect){ 10, ui.height - 46,
		       ui.width - (m.can_mute && call_connected() ? 110 : 64),
		       36 };
}

int ui_media_dock_hover(int x, int y)
{
	if (!call_docked() || ui_media_layer())
		return 0;
	if (at(dock_button(1), x, y))
		return -201;
	if (m.can_mute && call_connected() && at(dock_button(2), x, y))
		return -202;
	return at(dock_open(), x, y) ? -203 : 0;
}

void ui_media_draw_call_dock(void)
{
	if (!call_docked())
		return;
	Rect dock = { 0, ui.height - CALL_DOCK_HEIGHT, ui.width,
		      CALL_DOCK_HEIGHT };
	Rect open = dock_open();
	int x = open.x + 44, width = open.w - 52;

	ui_draw_box(dock, UI_SIDEBAR);
	ui_draw_box((Rect){ 0, dock.y, dock.w, 1 }, UI_LINE);
	if (at(open, ui.hover_x, ui.hover_y))
		ui_draw_rounded(open, 8, UI_HOVER);
	ui_draw_avatar(m.call_name, m.call_chat,
		       (Rect){ open.x + 5, open.y + 2, 32, 32 });
	ui_draw_label(m.call_name, (Rect){ x, open.y + 1, width, 16 }, 13, 700,
		      UI_HEADING, FALSE);
	ui_draw_label(m.self_sharing ? _("Sharing screen · Return to call") :
				       _("Return to call"),
		      (Rect){ x, open.y + 18, width, 17 }, 12, 500,
		      call_connected() ? 0x86d8b0 : UI_MUTED, FALSE);
	if (m.can_mute && call_connected())
		ui_draw_round_button(dock_button(2),
				     m.muted ? UI_GLYPH_MIC_OFF : UI_GLYPH_MIC,
				     m.muted ? UI_ACCENT : UI_RAISED,
				     m.muted ? UI_ON_ACCENT : UI_HEADING,
				     m.muted ? _("Unmute (Alt+M)") :
					       _("Mute (Alt+M)"));
	ui_draw_round_button(dock_button(1), UI_GLYPH_HANG_UP, 0xa52c35,
			     0xffffff, _("Disconnect"));
}

/* Discord marks a tile that is streaming a screen with a red LIVE pill. */
static void live_badge(int x, int y)
{
	Rect pill = { x, y, 40, 20 };

	ui_draw_rounded(pill, 4, 0xda373c);
	ui_draw_centered("LIVE", (Rect){ pill.x, pill.y + 1, pill.w, pill.h },
			 11, 800, 0xffffff);
}

/* One participant: live video when present, otherwise their avatar. */
static void draw_expand_button(Rect r)
{
	gboolean hover = at(r, ui.hover_x, ui.hover_y);

	ui_draw_rounded(r, 4, hover ? UI_SELECTED : UI_INPUT);
	if (r.w >= 68) {
		ui_draw_centered(_("Full screen"), r, 11, 600, UI_HEADING);
	} else {
		int x = r.x + r.w / 2 - 6, y = r.y + r.h / 2 - 5;

		for (int n = 0; n < 4; n++) {
			int right = n & 1, bottom = n >> 1;

			ui_draw_box((Rect){ x + (right ? 8 : 0), y + bottom * 9,
					    5, 2 },
				    UI_HEADING);
			ui_draw_box((Rect){ x + right * 11,
					    y + (bottom ? 6 : 0), 2, 5 },
				    UI_HEADING);
		}
	}
	if (hover)
		ui_draw_tooltip(r, _("Full screen (F11)"));
}

static void call_tile(int index, struct call_picture *picture, const char *name,
		      const char *seed, gboolean live, gboolean streaming)
{
	Rect tile = m.tile_rect[index];
	gboolean group_screen = streaming && group_call();

	ui_draw_rounded(tile, 8, UI_SIDEBAR);
	gboolean shown = live && draw_call_frame(picture, tile);

	if (!shown) {
		int side = MIN(80, MIN(tile.w, tile.h) - 16);

		picture->view = (SDL_FRect){ 0 };
		if (side > 8)
			ui_draw_avatar(name, seed,
				       (Rect){ tile.x + (tile.w - side) / 2,
					       tile.y + (tile.h - side) / 2,
					       side, side });
	}
	if (streaming && !group_screen)
		live_badge(tile.x + 10, tile.y + 10);
	int label_w = tile.w;

	if (shown && tile.w >= (group_screen ? 48 : 24)) {
		int w = tile.w >= (group_screen ? 160 : 128) ? 72 : 24;
		Rect r = { tile.x + tile.w - w, tile.y + tile.h + 2, w, 22 };

		m.fullscreen_button[index] = r;
		draw_expand_button(r);
		label_w -= w + 4;
	}
	if (group_screen) {
		/* SDL and Vulkan present the video over the stage texture. */
		int right = tile.x + label_w;
		int top = tile.y + tile.h + 3;

		if (label_w >= 72) {
			live_badge(right - 40, top);
			label_w -= 44;
		} else if (label_w >= 6) {
			ui_draw_rounded((Rect){ right - 6, top + 7, 6, 6 }, 3,
					0xda373c);
			label_w -= 10;
		}
	}
	if (label_w > 0)
		ui_draw_label(name,
			      (Rect){ tile.x, tile.y + tile.h + 6, label_w,
				      20 },
			      13, 600, UI_BODY, FALSE);
}

/* Incoming calls ring as a small card with green and red buttons. */
static void draw_incoming_card(Rect area)
{
	Rect card = { area.x + (area.w - 260) / 2,
		      area.y + MAX(16, (area.h - 300) / 2), 260, 300 };

	ui_draw_rounded((Rect){ card.x - 1, card.y - 1, card.w + 2,
				card.h + 2 },
			13, UI_LINE);
	ui_draw_rounded(card, 12, UI_RAIL);
	ui_draw_avatar(m.call_name ? m.call_name : "", m.call_chat,
		       (Rect){ card.x + 90, card.y + 32, 80, 80 });
	ui_draw_centered(m.call_name,
			 (Rect){ card.x + 16, card.y + 124, card.w - 32, 30 },
			 20, 700, UI_HEADING);
	ui_draw_centered(call_state_label(),
			 (Rect){ card.x + 16, card.y + 156, card.w - 32, 22 },
			 14, 500, UI_SUBTLE);
	m.secondary = (Rect){ card.x + 54, card.y + 212, 56, 56 };
	m.primary = (Rect){ card.x + card.w - 110, card.y + 212, 56, 56 };
	ui_draw_round_button(m.secondary, UI_GLYPH_HANG_UP, 0xda373c, 0xffffff,
			     _("Decline (Alt+D)"));
	ui_draw_round_button(m.primary,
			     m.video_call ? UI_GLYPH_CAMERA : UI_GLYPH_ACCEPT,
			     0x248046, 0xffffff, _("Accept (Alt+A)"));
}

static void draw_group_call(Rect stage, int controls_y)
{
	int count = m.call_participants ?
			    json_object_array_length(m.call_participants) :
			    0;
	Rect status = { stage.x + 12, controls_y - 24, stage.w - 24, 20 };
	int top = stage.y + (m.call_note && *m.call_note ? 38 : 12);
	int height = MAX(1, status.y - top);
	int center = stage.x + stage.w / 2;

	if (!count) {
		const char *name = m.mode == DIAL ? m.title : m.call_name;
		const char *chat = m.mode == DIAL ? m.chat : m.call_chat;
		int side = CLAMP(height - 24, 0, 54);
		int y = top + (height - side - 20) / 2;

		if (side >= 18)
			ui_draw_avatar(name, chat,
				       (Rect){ center - side / 2, y, side,
					       side });
		ui_draw_centered(name,
				 (Rect){ status.x, y + side + 2, status.w, 18 },
				 14, 600, UI_HEADING);
		ui_draw_centered(call_state_label(), status, 14, 500,
				 UI_SUBTLE);
		return;
	}
	int columns = MIN(count, CLAMP((stage.w - 24) / 74, 1, 6));
	int cells = MIN(count, columns * (height >= 106 ? 2 : 1));
	gboolean overflow = cells > 1 && count > cells;
	int shown = cells - overflow;
	int rows = (cells + columns - 1) / columns;
	int cell = MIN(104, MAX(1, stage.w - 24) / columns);
	int row_h = height / rows;
	int side = MAX(0, MIN(56, MIN(cell - 8, row_h - 22)));

	for (int i = 0; i < cells; i++) {
		int row = i / columns;
		int cols_in_row = MIN(columns, cells - row * columns);
		int x = center - cols_in_row * cell / 2 + i % columns * cell;
		int y = top + row * row_h + MAX(0, (row_h - side - 20) / 2);
		Rect face = { x + (cell - side) / 2, y, side, side };

		if (i == shown) {
			char more[16];

			g_snprintf(more, sizeof(more), "+%d", count - shown);
			ui_draw_rounded(face, side / 2, UI_RAISED);
			ui_draw_centered(more, face, 13, 600, UI_HEADING);
			break;
		}
		Json *member =
			json_object_array_get_idx(m.call_participants, i);
		const char *name = ui_string(member, "name", "LINE");

		if (side >= 18)
			ui_draw_profile(member, face);
		ui_draw_centered(*name ? name : "LINE",
				 (Rect){ x, y + side + 2, cell, 18 }, 12, 500,
				 UI_HEADING);
	}
	g_autofree char *label =
		g_strdup_printf("%s · %d", call_state_label(), count);

	ui_draw_centered(label, status, 14, 500, UI_SUBTLE);
}

enum {
	CALL_ROSTER_ROW = 32
};

static int call_roster_count(void)
{
	return m.call_participants ?
		       (int)json_object_array_length(m.call_participants) :
		       0;
}

static void draw_group_video_roster(Rect panel)
{
	int count = call_roster_count();
	int rows = MIN(count, panel.h / CALL_ROSTER_ROW);

	if (rows <= 0)
		return;
	m.call_roster_offset = MIN(m.call_roster_offset, count - rows);
	m.call_roster_rows = rows;
	m.call_roster =
		(Rect){ panel.x, panel.y, panel.w, rows * CALL_ROSTER_ROW };
	ui_draw_rounded(m.call_roster, 6, UI_SIDEBAR);

	for (int i = 0; i < rows; i++) {
		Json *member = json_object_array_get_idx(
			m.call_participants, m.call_roster_offset + i);
		const char *id = ui_string(member, "id", "");
		const char *name = ui_string(member, "name", "");
		gboolean focused = !g_strcmp0(id, m.call_video_peer);
		Rect row = { panel.x, panel.y + i * CALL_ROSTER_ROW,
			     panel.w - 5, CALL_ROSTER_ROW };

		if (focused || at(row, ui.hover_x, ui.hover_y))
			ui_draw_rounded(row, 5, UI_SELECTED);
		ui_draw_profile(member, (Rect){ row.x + 4, row.y + 4, 24, 24 });
		ui_draw_label(*name ? name : "LINE",
			      (Rect){ row.x + 34, row.y, row.w - 36, row.h },
			      12, focused ? 700 : 500, UI_HEADING, FALSE);
	}
	if (rows < count) {
		int h = m.call_roster.h;
		int thumb_h = MAX(6, h * rows / count);
		int y = panel.y +
			(h - thumb_h) * m.call_roster_offset / (count - rows);

		ui_draw_rounded((Rect){ panel.x + panel.w - 4, y, 3, thumb_h },
				2, UI_MUTED);
	}
}

static void draw_own_screen(Rect tile)
{
	ui_draw_rounded(tile, 8, UI_SIDEBAR);
	ui_draw_centered(_("You are sharing your screen"),
			 (Rect){ tile.x + 8, tile.y + tile.h / 2 - 11,
				 tile.w - 16, 22 },
			 tile.h > 80 ? 15 : 11, 600, UI_HEADING);
	live_badge(tile.x + 10, tile.y + 10);
	ui_draw_label(_("Your screen"),
		      (Rect){ tile.x, tile.y + tile.h + 6, tile.w, 20 }, 13,
		      600, UI_BODY, FALSE);
}

static void draw_group_video(Rect stage, int controls_y, const char *self)
{
	int gap = 12, top = stage.y + 44;
	int width = stage.w - 2 * gap;
	int roster_w = call_roster_count() ? CLAMP(width / 3, 96, 210) : 0;
	int local = m.self_sharing ? TILE_OWN_SCREEN : TILE_SELF;
	int tiles[] = { TILE_PEER_SCREEN, TILE_PEER, local };
	int first = m.peer_sharing ? 0 : 1;
	int end = m.peer_sharing && !m.video_call && !m.self_sharing ? 1 : 3;
	int count = end - first;
	int tiles_w =
		width - roster_w - (roster_w ? gap : 0) - gap * (count - 1);
	int height = MAX(0, controls_y - top - 28);
	int left = stage.x + gap;
	int weights = count;

	m.call_frame.view.w = m.self_frame.view.w = m.share_frame.view.w = 0;
	for (int i = first; i < end; i++)
		if (tiles[i] == m.focus)
			weights += 2;
	for (int i = first; i < end && tiles_w > 0 && height > 0; i++) {
		int tile = tiles[i];
		int weight = tile == m.focus ? 3 : 1;
		int w = tiles_w * weight / weights;

		m.tile_rect[tile - 1] = (Rect){ left, top, w, height };
		left += w + gap;
		tiles_w -= w;
		weights -= weight;
		if (tile == TILE_PEER_SCREEN) {
			call_tile(tile - 1, &m.share_frame, _("Shared screen"),
				  m.call_chat, has_picture(&m.share_frame),
				  TRUE);
		} else if (tile == TILE_PEER) {
			g_autofree char *label = NULL;

			call_tile(0, &m.call_frame, video_peer_name(&label),
				  m.call_video_peer, has_picture(&m.call_frame),
				  m.call_frame.screen);
		} else if (tile == TILE_OWN_SCREEN) {
			draw_own_screen(m.tile_rect[tile - 1]);
		} else {
			call_tile(1, &m.self_frame, self, ui.self_id,
				  has_picture(&m.self_frame), FALSE);
		}
	}
	if (roster_w)
		draw_group_video_roster(
			(Rect){ stage.x + stage.w - gap - roster_w, top,
				roster_w, MAX(0, controls_y - top - 6) });
}

/*
 * Discord shows a direct-message call as a black stage above the chat:
 * a tile per participant and a row of round controls underneath.
 */
static void draw_call_stage(void)
{
	int left = ui.conversation.x, top = UI_HEADER_H + 1;
	Rect area = { left, top, ui.width - left,
		      MAX(120, ui.composer.y - top - 12) };

	m.primary = m.secondary = m.third = (Rect){ 0 };
	m.call_minimize = (Rect){ 0 };
	m.call_roster = (Rect){ 0 };
	m.call_roster_rows = 0;
	m.items = m.up = (Rect){ 0 };
	if (m.mode == CALL && !g_strcmp0(m.call_state, "incoming")) {
		m.dialog = area;
		draw_incoming_card(area);
		return;
	}
	gboolean video = m.mode == CALL &&
			 (m.video_call || m.peer_sharing || m.self_sharing);
	Rect stage = { area.x, area.y, area.w,
		       ui.stage_h > 0 ? ui.stage_h :
					MAX(120, ui_media_stage_height()) };

	m.dialog = stage;
	ui_draw_box(stage, 0x000000);
	/* Fill in the tiles and controls once the stage finished growing. */
	if (ui.stage_h > 0 && ui.stage_h + 2 < ui_media_stage_height())
		return;
	const char *status = m.call_note;

	if ((!status || !*status) && group_call() && video)
		status = call_state_label();
	if (status && *status)
		ui_draw_centered(status,
				 (Rect){ stage.x + 16, stage.y + 10,
					 stage.w - 104, 24 },
				 13, 500, UI_SUBTLE);
	if (call_active()) {
		m.call_minimize =
			(Rect){ stage.x + stage.w - 48, stage.y + 10, 36, 36 };
		ui_draw_round_button(m.call_minimize, UI_GLYPH_MINIMIZE,
				     UI_RAISED, UI_HEADING,
				     _("Minimize call (Esc)"));
	}
	int controls_y = stage.y + stage.h - 76;
	const char *self = ui.name ? ui.name : _("You");

	memset(m.tile_rect, 0, sizeof(m.tile_rect));
	memset(m.fullscreen_button, 0, sizeof(m.fullscreen_button));
	if (group_call() && video) {
		draw_group_video(stage, controls_y, self);
	} else if (group_call()) {
		draw_group_call(stage, controls_y);
	} else if (video) {
		/*
		 * Tiles: 0 the peer, 1 you, 2 your screen, 3 the peer's screen.
		 * Without a focus they share a grid; a focused tile fills the
		 * stage and the rest sit in a strip beneath it, as in Discord.
		 */
		int order[4], n = 0;
		g_autofree char *peer_screen = g_strdup_printf(
			_("%s's screen"),
			m.call_name ? m.call_name : _("Screen"));

		order[n++] = 0;
		if (!m.share_in_video)
			order[n++] = 1;
		if (m.self_sharing)
			order[n++] = 2;
		if (m.peer_sharing)
			order[n++] = 3;
		int gap = 16, top = stage.y + 44, bottom = controls_y - 26 - 8;
		int focus = m.focus ? m.focus - 1 : -1;

		if (focus >= 0) {
			int strip = n > 1 ? MIN(120, (bottom - top) / 4) : 0;
			Rect big = { stage.x + gap, top, stage.w - 2 * gap,
				     bottom - top -
					     (strip ? strip + 26 + 8 : 0) };
			int sw = strip * 16 / 9, k = 0,
			    sx = stage.x +
				 (stage.w - (n - 1) * (sw + gap) + gap) / 2;

			m.tile_rect[focus] = big;
			for (int i = 0; i < n; i++)
				if (order[i] != focus)
					m.tile_rect[order[i]] =
						(Rect){ sx + k++ * (sw + gap),
							big.y + big.h + 26 + 8,
							sw, strip };
		} else {
			int cols = n > 2 ? 2 : n, rows = (n + 1) / 2;
			int tw = (stage.w - (cols + 1) * gap) / cols;
			int th = MIN(tw * 9 / 16,
				     (bottom - top - (rows - 1) * (26 + 8)) /
						     rows -
					     26);

			th = MAX(th, 60);
			tw = MIN(tw, th * 16 / 9);
			int x0 = stage.x +
				 (stage.w - cols * tw - (cols - 1) * gap) / 2,
			    y0 = top +
				 (bottom - top - rows * (th + 26 + 8)) / 2;

			for (int i = 0; i < n; i++)
				m.tile_rect[order[i]] =
					(Rect){ x0 + (i % cols) * (tw + gap),
						y0 + (i / cols) * (th + 26 + 8),
						tw, th };
		}
		call_tile(0, &m.call_frame, m.call_name, m.call_chat,
			  has_picture(&m.call_frame), FALSE);
		if (!m.share_in_video)
			call_tile(1, &m.self_frame, self, ui.self_id,
				  has_picture(&m.self_frame), FALSE);
		if (m.self_sharing)
			draw_own_screen(m.tile_rect[TILE_OWN_SCREEN - 1]);
		if (m.peer_sharing)
			call_tile(3, &m.share_frame, peer_screen, m.call_chat,
				  has_picture(&m.share_frame), TRUE);
		else
			m.share_frame.view = (SDL_FRect){ 0 };
	} else {
		int cy = stage.y + (controls_y - stage.y - 80) / 2;
		int cx = stage.x + stage.w / 2;

		ui_draw_avatar(m.call_name ? m.call_name : "", m.call_chat,
			       (Rect){ cx - 92, cy, 80, 80 });
		ui_draw_avatar(self, ui.self_id, (Rect){ cx + 12, cy, 80, 80 });
		ui_draw_centered(call_state_label(),
				 (Rect){ stage.x + 16, cy + 94, stage.w - 32,
					 22 },
				 14, 500, UI_SUBTLE);
	}
	/* Controls: camera, screen, microphone, then the disconnect button. */
	Rect buttons[4];
	int count = 0;

	m.share_button = (Rect){ 0 };
	if (call_camera_available())
		buttons[count++] = (Rect){ 0 };
	if (call_share_available())
		buttons[count++] = (Rect){ 0 };
	if (m.mode == CALL && m.can_mute)
		buttons[count++] = (Rect){ 0 };
	if (m.mode == CALL || !m.call_working)
		buttons[count++] = (Rect){ 0 };
	if (m.mode == DIAL && !m.call_working)
		buttons[count++] = (Rect){ 0 };
	int bx = stage.x + (stage.w - count * 56 - (count - 1) * 16) / 2;

	for (int i = 0; i < count; i++)
		buttons[i] = (Rect){ bx + i * 72, controls_y, 56, 56 };
	int i = 0;

	if (call_camera_available()) {
		m.third = buttons[i++];
		ui_draw_round_button(
			m.third,
			m.camera_enabled ? UI_GLYPH_CAMERA :
					   UI_GLYPH_CAMERA_OFF,
			m.camera_enabled ? UI_ACCENT : UI_INPUT,
			m.camera_enabled ? UI_ON_ACCENT : UI_HEADING,
			m.camera_enabled ? _("Turn Off Camera (Alt+V)") :
					   _("Turn On Camera (Alt+V)"));
	}
	if (call_share_available()) {
		m.share_button = buttons[i++];
		ui_draw_round_button(
			m.share_button,
			m.self_sharing ? UI_GLYPH_SCREEN_STOP : UI_GLYPH_SCREEN,
			m.self_sharing ? UI_ACCENT : UI_INPUT,
			m.self_sharing ? UI_ON_ACCENT : UI_HEADING,
			m.self_sharing ? _("Stop Streaming (Alt+S)") :
					 _("Share Your Screen (Alt+S)"));
	}
	if (m.mode == CALL && m.can_mute) {
		m.secondary = buttons[i++];
		const char *action = m.muted ? _("Unmute") : _("Mute");

		ui_draw_round_button(
			m.secondary, m.muted ? UI_GLYPH_MIC_OFF : UI_GLYPH_MIC,
			m.muted ? UI_ACCENT : UI_INPUT,
			m.muted ? UI_ON_ACCENT : UI_HEADING,
			m.muted ? _("Unmute (Alt+M)") : _("Mute (Alt+M)"));
		/* The label may be wider than its button. */
		ui_draw_centered(action,
				 (Rect){ m.secondary.x - 12, m.secondary.y + 58,
					 m.secondary.w + 24, 18 },
				 12, 600, UI_HEADING);
		m.secondary.h += 20;
	}
	if (m.mode == CALL) {
		m.primary = buttons[i++];
		ui_draw_round_button(m.primary, UI_GLYPH_HANG_UP, 0xda373c,
				     0xffffff, _("Disconnect"));
	} else if (!m.call_working) {
		/* A failed dial can be retried or dismissed. */
		m.secondary = buttons[i++];
		ui_draw_round_button(m.secondary, UI_GLYPH_CLOSE, UI_INPUT,
				     UI_HEADING, _("Cancel"));
		m.primary = buttons[i++];
		ui_draw_round_button(m.primary, UI_GLYPH_ACCEPT, 0x248046,
				     0xffffff, _("Call Again"));
	}
}

static void present_picture(struct call_picture *picture, double y_offset)
{
	SDL_FRect view = picture->view;

	if (!picture->pixels || view.w <= 0)
		return;
	view.y += y_offset;
	if (upload_call_frame(picture) &&
	    !SDL_RenderCopyExF(ui.renderer, picture->texture, NULL, &view,
			       picture->frame.rotation, NULL, SDL_FLIP_NONE))
		return;
	g_clear_pointer(&picture->texture, SDL_DestroyTexture);
	picture->texture_failed = TRUE;
	picture->view = (SDL_FRect){ 0 };
	ui.dirty = TRUE;
}

void ui_media_present_video(double y_offset)
{
#if LINE_MEDIA_PLAYER
	if (player_visible()) {
		present_picture(&m.player_frame, y_offset);
		return;
	}
#endif
	if (m.mode != CALL ||
	    !(m.video_call || m.peer_sharing || m.self_sharing))
		return;
	present_picture(&m.call_frame, y_offset);
	present_picture(&m.self_frame, y_offset);
	present_picture(&m.share_frame, y_offset);
}

void ui_media_gpu_video(struct gpu_scene *scene, double y_offset)
{
#if LINE_MEDIA_PLAYER
	if (player_visible()) {
		const struct call_picture *pic = &m.player_frame;
		const struct line_camera_frame *f = &pic->frame;
		SDL_FRect r = pic->view;
		float sx = (float)scene->width / ui.width,
		      sy = (float)scene->height / ui.height;
		gboolean side = f->rotation == 90 || f->rotation == 270;
		float w = side ? r.h : r.w, h = side ? r.w : r.h;

		if (!has_picture(pic) || r.w <= 0 || r.h <= 0)
			return;
		scene->video[0] = (struct gpu_video){
			.width = f->width,
			.height = f->height,
			.rotation = f->rotation,
			.generation = pic->generation,
			.x = (r.x + (r.w - w) / 2) * sx,
			.y = (r.y + (r.h - h) / 2 + y_offset) * sy,
			.w = w * sx,
			.h = h * sy,
		};
		memcpy(scene->video[0].plane, f->plane, sizeof(f->plane));
		memcpy(scene->video[0].stride, f->stride, sizeof(f->stride));
		return;
	}
#endif
	if (m.mode != CALL ||
	    !(m.video_call || m.peer_sharing || m.self_sharing))
		return;
	const struct call_picture *pics[] = { &m.call_frame, &m.self_frame,
					      &m.share_frame };
	float sx = (float)scene->width / ui.width,
	      sy = (float)scene->height / ui.height;

	for (size_t i = 0; i < G_N_ELEMENTS(pics); i++) {
		const struct call_picture *pic = pics[i];
		const struct line_camera_frame *f = &pic->frame;
		SDL_FRect r = pic->view;

		if (!has_picture(pic) || r.w <= 0 || r.h <= 0)
			continue;
		gboolean side = f->rotation == 90 || f->rotation == 270;
		float w = side ? r.h : r.w, h = side ? r.w : r.h;

		scene->video[i] = (struct gpu_video){
			.width = f->width,
			.height = f->height,
			.rotation = f->rotation,
			.generation = pic->generation,
			.x = (r.x + (r.w - w) / 2) * sx,
			.y = (r.y + (r.h - h) / 2 + y_offset) * sy,
			.w = w * sx,
			.h = h * sy,
		};
		memcpy(scene->video[i].plane, f->plane, sizeof(f->plane));
		memcpy(scene->video[i].stride, f->stride, sizeof(f->stride));
	}
}

int ui_media_draw_scene(const struct gpu_scene *scene)
{
	struct call_picture *pics[] = { &m.call_frame, &m.self_frame,
					&m.share_frame };
	const struct gpu_dmabuf *frames[G_N_ELEMENTS(pics)] = { 0 };
	unsigned int rejected = 0;
	gboolean any = FALSE;

	for (size_t i = 0; i < G_N_ELEMENTS(pics); i++) {
		if (!scene->video[i].width || !pics[i]->dmabuf)
			continue;
		frames[i] = &pics[i]->dmabuf->gpu;
		any = TRUE;
	}
	if (!any)
		return ui_gpu_draw(scene);
	int result = ui_gpu_draw_dmabuf(scene, frames, &rejected);

	for (size_t i = 0; i < G_N_ELEMENTS(pics); i++) {
		if (rejected & (1u << i)) {
			reject_surface(pics[i]);
			ui.dirty = TRUE;
		}
	}
	return result;
}

void ui_media_reply(const char *method, Json *p, guint tag, Json *result,
		    const char *error)
{
	if (ui_chat_tools_reply(method, tag, result, error) ||
	    ui_shared_reply(method, tag, result, error))
		return;
	if (!strcmp(method, "flexImage")) {
		const char *url = ui_string(p, "url", "");
		struct media_thumbnail *entry =
			m.flex_images ?
				g_hash_table_lookup(m.flex_images, url) :
				NULL;
		gboolean current = entry && entry->serial == tag;
		int fd = current && !error ?
				 lease_fd(result, LINE_FLEX_ASSET_LIMIT) :
				 -1;
		Json *lease = ui_field(result, "lease");

		if (lease) {
			Json *params = json_object_new_object();

			json_object_object_add(params, "lease",
					       json_object_get(lease));
			ui_rpc("releaseMedia", params, 0);
		}
		if (current && error)
			media_debug("download failed");
		if (current && !start_decode(fd, FLEX_IMAGE, url, tag, FALSE)) {
			thumbnail_unavailable(m.flex_images, url, entry, error,
					      NULL);
			if (tag == m.flex_serial) {
				m.flex_busy = FALSE;
				m.flex_serial = 0;
			}
			ui.dirty = TRUE;
		} else if (!current && tag == m.flex_serial) {
			m.flex_busy = FALSE;
			m.flex_serial = 0;
			ui.dirty = TRUE;
		}
		return;
	}
	if (!strcmp(method, "callFrame")) {
		gboolean share = json_object_get_boolean(ui_field(p, "share"));

		if (!error && m.mode == CALL &&
		    tag == (share ? m.call_serial : m.serial) &&
		    !g_strcmp0(ui_string(p, "chat", NULL), m.call_chat))
			video_frame(
				result,
				json_object_get_boolean(ui_field(p, "self")),
				share);
		Json *lease = ui_field(result, "lease");

		if (lease) {
			Json *params = json_object_new_object();

			json_object_object_add(params, "lease",
					       json_object_get(lease));
			ui_rpc("releaseMedia", params, 0);
		}
		return;
	}
	const char *chat = ui_string(p, "chat", ""),
		   *id = ui_string(p, "id", "");
	if (!strcmp(method, "openVideo")) {
		gboolean current = m.mode == PLAY_VIDEO && tag == m.serial &&
				   !g_strcmp0(chat, m.chat) &&
				   !g_strcmp0(id, m.id);
		int fd = current && !error ?
				 lease_fd(result, LINE_MEDIA_LIMIT) :
				 -1;
		Json *lease = ui_field(result, "lease");

		if (lease) {
			Json *a = args(NULL, NULL);

			json_object_object_add(a, "lease",
					       json_object_get(lease));
			ui_rpc("releaseMedia", a, 0);
		}
		if (current) {
			m.working = FALSE;
			if (fd < 0)
				set(&m.note,
				    error ? error :
					    _("Could not open the downloaded video."));
			else if (play_clip(fd, FALSE) && !in_app_player())
				close_overlay();
		}
		return;
	}
	if (!strcmp(method, "sendFile") && !error && result &&
	    json_object_get_boolean(ui_field(result, "sentAsFile")))
		ui_status(_(
			"LINE would not play this video, so it went as a file."));
	if ((!strcmp(method, "sendPhoto") || !strcmp(method, "sendFile")) &&
	    m.paste_sent) {
		const char *path = ui_string(p, "path", "");
		gpointer key = NULL;

		if (g_hash_table_lookup_extended(m.paste_sent, path, &key,
						 NULL)) {
			/* A failed send keeps the preview: allow a retry. */
			if (error && m.serial == tag && m.mode == PREVIEW &&
			    !m.paste) {
				g_hash_table_steal(m.paste_sent, path);
				m.paste = key;
			} else
				g_hash_table_remove(m.paste_sent, path);
		}
	}
	if (!strcmp(method, "sendFile") && m.uploads) {
		const char *path = ui_string(p, "path", "");
		gpointer key = NULL;

		if (g_hash_table_lookup_extended(m.uploads, path, &key, NULL)) {
			if (error && m.serial == tag && m.mode == PREVIEW) {
				g_hash_table_steal(m.uploads, path);
				m.recorded = key;
			} else
				g_hash_table_remove(m.uploads, path);
		}
	}
	if (!strcmp(method, "releaseMedia"))
		return;
	gboolean sticker_sound = !strcmp(method, "stickerSound");

	if (sticker_sound || !strcmp(method, "openAudio")) {
		Json *lease = ui_field(result, "lease");
		int fd = !error ? lease_fd(result, LINE_MEDIA_LIMIT) : -1;

		if (lease) {
			Json *a = args(NULL, NULL);

			json_object_object_add(a, "lease",
					       json_object_get(lease));
			ui_rpc("releaseMedia", a, 0);
		}
		if (fd >= 0)
			play_audio_lease(fd, sticker_sound);
		else if (error)
			ui_status(error);
		return;
	}
	if (!strcmp(method, "emojiCatalog") ||
	    !strcmp(method, "stickerCatalog")) {
		ui_emoji_catalog(tag, result, error);
		return;
	}
	if (!strcmp(method, "sendSticker")) {
		if (!error && !*ui_string(result, "id", ""))
			error = _("Sticker delivery was not confirmed.");
		if (!error && !g_strcmp0(chat, ui.reply_chat) &&
		    !g_strcmp0(ui.reply_id, ui_string(p, "replyTo", NULL)))
			ui_media_reply_sent(chat);
		ui_sticker_sent(tag, error);
		if (!error && !g_strcmp0(chat, ui.selected))
			ui_show_latest();
		return;
	}
	if (!strcmp(method, "emoji") || !strcmp(method, "sticker")) {
		char key[96];
		struct media_thumbnail *owner =
			palette_key(p, key) && m.emoji ?
				g_hash_table_lookup(m.emoji, key) :
				NULL;
		gboolean current = owner && owner->serial == tag;
		gsize limit = !strcmp(method, "sticker") ? 8 * 1024 * 1024 :
							   4 * 1024 * 1024;
		int fd = current && !error ? lease_fd(result, limit) : -1;
		Json *lease = ui_field(result, "lease");

		if (lease) {
			Json *a = json_object_new_object();

			json_object_object_add(a, "lease",
					       json_object_get(lease));
			ui_rpc("releaseMedia", a, 0);
		}
		if (!current)
			return;
		if (fd >= 0 && start_decode(fd, EMOJI, key, tag, TRUE))
			return;
		thumbnail_unavailable(m.emoji, key, owner, error,
				      _("Could not load this image."));
		m.emoji_busy = FALSE;
		ui_forget_history();
		return;
	}
	if (!strcmp(method, "photo") || !strcmp(method, "avatar") ||
	    !strcmp(method, "sharedPhoto") || !strcmp(method, "videoPoster")) {
		gboolean avatar = !strcmp(method, "avatar");
		struct media_thumbnail *owner =
			avatar && m.avatars ?
				g_hash_table_lookup(m.avatars, id) :
				NULL;
		Json *lease = ui_field(result, "lease");
		gboolean current = !g_strcmp0(chat, ui.selected);
		gboolean display =
			avatar ? (owner && owner->serial == tag) :
				 (tag ? (m.mode == VIEW && m.serial == tag) :
					current);
		int fd = display ? lease_fd(result, IMAGE_BOUND) : -1;

		if (lease) {
			Json *a = args(NULL, NULL);

			json_object_object_add(a, "lease",
					       json_object_get(lease));
			ui_rpc("releaseMedia", a, 0);
		}
		if (!display) {
			if (avatar)
				m.avatar_busy = FALSE;
			return;
		}
		enum decode_role role =
			avatar ? AVATAR :
			tag    ? (m.copying ? CLIPBOARD : ORIGINAL) :
				 THUMBNAIL;
		struct media_thumbnail *thumb =
			!avatar && !tag && m.thumbs ?
				g_hash_table_lookup(m.thumbs, id) :
				NULL;
		gboolean animate = role == ORIGINAL || role == THUMBNAIL;

		if (role == ORIGINAL && fd >= 0 && !error)
			m.view_suffix = image_suffix(fd);
		if (!error && fd >= 0 &&
		    start_decode(fd, role, id, tag, animate))
			return;
		if (error && fd >= 0)
			close(fd);
		const char *fallback = _("Could not open this image.");

		if (avatar) {
			m.avatar_busy = FALSE;
			thumbnail_unavailable(m.avatars, id, owner, error,
					      fallback);
		} else if (tag) {
			m.working = FALSE;
			set(&m.note, error ? error : fallback);
		} else {
			m.thumb_busy = FALSE;
			if (thumb)
				thumbnail_unavailable(m.thumbs, id, thumb,
						      error, fallback);
		}
		return;
	}
	if (g_str_has_prefix(method, "call")) {
		/* The worker can publish a newer call state before its command reply. */
		if (!strcmp(method, "callPreview") || tag != m.call_serial)
			return;
		if (!strcmp(method, "callVideoFocus")) {
			if (error)
				ui_status(error);
			return;
		}
		if (error) {
			m.call_working = FALSE;
			if (!strcmp(method, "callShare"))
				m.share_working = FALSE;
			if (m.mode == CALL || m.mode == DIAL)
				set(&m.call_note, error);
			else
				ui_status(error);
			return;
		}
		if (!strcmp(method, "callMute") && ui_field(result, "muted")) {
			gboolean was = m.muted;

			m.muted = json_object_get_boolean(
				ui_field(result, "muted"));
			if (m.muted != was)
				ui_sound_play(m.muted ? CHIP_MUTE :
							CHIP_UNMUTE);
		}
		if (!strcmp(method, "callCamera") &&
		    ui_field(result, "cameraEnabled")) {
			gboolean was = m.camera_enabled;

			m.camera_enabled = json_object_get_boolean(
				ui_field(result, "cameraEnabled"));
			if (m.camera_enabled != was)
				ui_sound_play(m.camera_enabled ?
						      CHIP_CAMERA_ON :
						      CHIP_CAMERA_OFF);
			m.video_call |= m.camera_enabled;
			if (!m.camera_enabled)
				stop_picture(&m.self_frame, TILE_SELF);
		}
		/* Sharing reports back through call_share once capture starts. */
		if (!strcmp(method, "callShare") &&
		    ui_field(result, "selfSharing")) {
			if (!json_object_get_boolean(
				    ui_field(result, "pending")))
				m.share_working = FALSE;
		}
		if (ui_field(result, "state"))
			ui_media_call_event(result);
		m.call_working = FALSE;
		ui.dirty = TRUE;
		return;
	}
	if (error) {
		if (m.mode != CLOSED && m.serial == tag) {
			m.working = FALSE;
			set(&m.note, error);
		} else
			ui_status(error);
		return;
	}
	if (!strcmp(method, "saveFile")) {
		Json *lease = ui_field(result, "lease");

		if (lease) {
			Json *rel = obj();

			json_object_object_add(rel, "lease",
					       json_object_get(lease));
			ui_rpc("releaseMedia", rel, 0);
		}
		if (m.serial != tag || !m.working || !m.path)
			return;

		int fd = lease_fd(result, LINE_MEDIA_LIMIT);

		g_autoptr(GError) save_err = NULL;
		g_autoptr(GBytes) bytes = NULL;
		struct stat st;

		if (fd >= 0) {
			if (!fstat(fd, &st) && st.st_size > 0 &&
			    st.st_size <= LINE_MEDIA_LIMIT) {
				gsize total = st.st_size, used = 0;
				g_autofree guint8 *buf = g_malloc(total);

				while (used < total) {
					ssize_t got = read(fd, buf + used,
							   total - used);

					if (got < 0 && errno == EINTR)
						continue;
					if (got <= 0)
						break;
					used += got;
				}
				if (used == total)
					bytes = g_bytes_new_take(
						g_steal_pointer(&buf), total);
			}
			close(fd);
		}
		if (!bytes || !line_save_media(m.path, bytes, m.save_replace,
					       &save_err)) {
			m.working = FALSE;
			set(&m.note, save_err ? save_err->message :
						_("Could not save the file."));
			ui.dirty = TRUE;
			return;
		}
		close_overlay();
		ui_status(_("File saved."));
		return;
	}
	if (tag && tag == m.serial && m.mode != CLOSED)
		close_overlay();
	{
		ui.stick_bottom = TRUE;
		ui_refresh();
	}
}

/*
 * The route a picked file takes unless "Send as file" is on. Only MP4 goes
 * as a video message: the worker checks it holds H.264 and sends it as a
 * file otherwise. QuickTime and Matroska keep their original bytes as files.
 */
static const char *natural_type(const char *path)
{
	g_autofree char *lower = g_ascii_strdown(path ? path : "", -1);

	static const char *const videos[] = {
		".mp4",	 ".m4v", ".mov", ".mkv",  ".webm", ".avi", ".wmv",
		".flv",	 ".3gp", ".3g2", ".mpg",  ".mpeg", ".ts",  ".mts",
		".m2ts", ".ogv", ".vob", ".divx", ".asf",  ".f4v",
	};

	for (gsize i = 0; i < G_N_ELEMENTS(videos); i++)
		if (g_str_has_suffix(lower, videos[i]))
			return "video";
	if (g_str_has_suffix(lower, ".m4a") ||
	    g_str_has_suffix(lower, ".mp3") ||
	    g_str_has_suffix(lower, ".wav") || g_str_has_suffix(lower, ".ogg"))
		return "audio";
	return "file";
}

static const char *attachment_type(const char *path)
{
	return m.as_file ? "file" : natural_type(path);
}

/* Clips sent as files can still be played before sending. */
static gboolean attachment_playable(const char *path)
{
	g_autofree char *lower = g_ascii_strdown(path ? path : "", -1);

	if (m.photo || !path)
		return FALSE;
	return strcmp(natural_type(path), "file") ||
	       g_str_has_suffix(lower, ".mov") ||
	       g_str_has_suffix(lower, ".mkv");
}

static void play_review(void)
{
	int fd = open_regular(m.path, LINE_MEDIA_LIMIT);

	/*
	 * A recording with an empty track plays from a repaired copy. It is
	 * unlinked at once: the open descriptor keeps it readable.
	 */
	if (fd >= 0 && !strcmp(natural_type(m.path), "video")) {
		g_autofree char *dir = line_paste_dir(NULL);
		g_autofree char *copy = dir ? line_video_repair(fd, dir) : NULL;
		int fixed = copy ? open(copy, O_RDONLY | O_CLOEXEC) : -1;

		if (copy)
			g_unlink(copy);
		if (fixed >= 0) {
			close(fd);
			fd = fixed;
		}
	}
	if (fd < 0)
		set(&m.note, _("Choose a readable clip up to 64 MiB."));
	else
		play_clip(fd, TRUE);
}

static void record_now(void)
{
	if (!m.record_event)
		m.record_event = SDL_RegisterEvents(1);
	if (m.record_event == (Uint32)-1) {
		set(&m.note, _("Could not start the recording monitor."));
		return;
	}
	g_autoptr(GError) e = NULL;
	if (!line_record_start(ui_gpu_device_vendor(), ui_gpu_render_minor(),
			       record_finished, GUINT_TO_POINTER(m.serial),
			       &e)) {
		set(&m.note, e ? e->message : _("Could not open the camera."));
		return;
	}
	m.mode = RECORDING;
	set(&m.note, _("The camera and microphone are recording."));
}

/*
 * Sends the previewed file. poster is the JPEG of a video message, and
 * converted (taken) the MP4 made from the clip, deleted once sent; a video
 * that could not be prepared goes as a file.
 */
static void send_preview(GBytes *poster, char *converted, gboolean as_video)
{
	Json *p = args(m.chat, NULL);
	const char *type = attachment_type(m.path);

	if (!strcmp(type, "video") && !as_video)
		type = "file";
	json_object_object_add(p, "path",
			       json_object_new_string(converted ? converted :
								  m.path));
	if (!m.photo)
		json_object_object_add(p, "type", json_object_new_string(type));
	if (converted) {
		if (!m.paste_sent)
			m.paste_sent = g_hash_table_new_full(
				g_str_hash, g_str_equal, unlink_path, NULL);
		g_hash_table_add(m.paste_sent, converted);
	}
	if (poster) {
		g_autofree char *encoded =
			g_base64_encode(g_bytes_get_data(poster, NULL),
					g_bytes_get_size(poster));

		json_object_object_add(p, "poster",
				       json_object_new_string(encoded));
	}
	if (m.recorded) {
		if (!m.uploads)
			m.uploads = g_hash_table_new_full(
				g_str_hash, g_str_equal,
				(GDestroyNotify)line_record_discard, NULL);
		g_hash_table_add(m.uploads, g_steal_pointer(&m.recorded));
	}
	if (m.paste && !g_strcmp0(m.paste, m.path)) {
		/* The worker reads the staged file after this. */
		if (!m.paste_sent)
			m.paste_sent = g_hash_table_new_full(
				g_str_hash, g_str_equal, unlink_path, NULL);
		g_hash_table_add(m.paste_sent, g_steal_pointer(&m.paste));
	}
	m.working = TRUE;
	set(&m.note, _("Sending…"));
	ui_rpc(m.photo ? "sendPhoto" : "sendFile", p, m.serial);
}

struct poster_event {
	GBytes *poster;
	char *converted;
	guint serial;
	int percent;
	gboolean progress, as_video;
};

struct poster_job {
	int fd;
	guint serial;
	GCancellable *cancel;
	char *name;
};

static void free_poster_event(struct poster_event *event)
{
	if (!event)
		return;
	g_clear_pointer(&event->poster, g_bytes_unref);
	if (event->converted)
		g_unlink(event->converted);
	g_free(event->converted);
	g_free(event);
}

static void push_poster_event(struct poster_event *out)
{
	SDL_Event e = { 0 };

	e.type = m.poster_event;
	e.user.data1 = out;
	if (SDL_PushEvent(&e) != 1)
		free_poster_event(out);
}

static void poster_progress(int percent, gpointer data)
{
	const struct poster_job *job = data;
	struct poster_event *out = g_new0(struct poster_event, 1);

	out->serial = job->serial;
	out->progress = TRUE;
	out->percent = percent;
	push_poster_event(out);
}

/*
 * Converts the clip when LINE's apps would not play it as it is, then
 * makes the poster frame from what will be sent.
 */
static gpointer make_poster(gpointer data)
{
	struct poster_job *job = data;
	struct poster_event *out = g_new0(struct poster_event, 1);
	g_autofree char *staging = line_paste_dir(NULL);

	out->serial = job->serial;
	if (staging &&
	    line_video_prepare(job->fd, job->name, staging, job->cancel,
			       poster_progress, job, &out->converted, NULL)) {
		int fd = out->converted ?
				 open(out->converted, O_RDONLY | O_CLOEXEC) :
				 dup(job->fd);

		if (fd >= 0)
			out->poster = line_video_poster(fd, job->cancel, NULL);
		out->as_video = out->poster != NULL;
	}
	close(job->fd);
	g_object_unref(job->cancel);
	g_free(job->name);
	g_free(job);
	push_poster_event(out);
	return NULL;
}

/* Returns FALSE when no poster job could start; the caller sends as is. */
static gboolean start_poster(void)
{
	int fd = open_regular(m.path, LINE_MEDIA_LIMIT);
	struct poster_job *job;

	if (!m.poster_event)
		m.poster_event = SDL_RegisterEvents(1);
	if (fd < 0 || m.poster_event == (Uint32)-1 || m.poster_thread) {
		if (fd >= 0)
			close(fd);
		return FALSE;
	}
	g_clear_object(&m.poster_cancel);
	m.poster_cancel = g_cancellable_new();
	job = g_new(struct poster_job, 1);
	*job = (struct poster_job){ fd, m.serial, g_object_ref(m.poster_cancel),
				    g_path_get_basename(m.path) };
	m.poster_thread = line_thread_new("line-poster", make_poster, job,
					  LINE_STACK_DBUS, NULL);
	if (!m.poster_thread) {
		close(fd);
		g_object_unref(job->cancel);
		g_free(job->name);
		g_free(job);
		return FALSE;
	}
	m.working = TRUE;
	set(&m.note, _("Preparing the video…"));
	return TRUE;
}

static void primary(void)
{
	if (m.working && m.mode != VIEW)
		return;
	switch (m.mode) {
	case PICK:
		if (!m.desktop_save)
			choose_path();
		break;
	case PREVIEW:
		if (m.photo && !m.image)
			return;
		/* A video message first needs its poster frame. */
		if (!m.photo && !strcmp(attachment_type(m.path), "video") &&
		    start_poster())
			return;
		send_preview(NULL, NULL, FALSE);
		break;
	case CAMERA:
		record_now();
		break;

	case RECORDING:
		line_record_stop();
		m.working = TRUE;
		set(&m.note, _("Finishing the recording…"));
		break;
	case REPLACE:
		save_to(TRUE);
		break;
	case UNSEND:
		m.working = TRUE;
		ui_rpc("unsend", args(m.chat, m.id), m.serial);
		break;
	case CONFIRM_CALL:
		dial();
		break;
	case CALL:
		if (!g_strcmp0(m.call_state, "incoming"))
			call_rpc("callAccept");
		else
			call_rpc("callEnd");
		break;
	case VIEW:
		close_overlay();
		break;
	case PLAY_VIDEO:
		request_video_clip();
		break;
	default:
		break;
	}
}

static void second(void)
{
	if (m.mode == CALL) {
		if (m.call_working)
			return;
		if (!g_strcmp0(m.call_state, "incoming"))
			call_rpc("callDecline");
		else if (m.can_mute)
			call_rpc("callMute");
	} else if (!m.working || m.mode == VIEW || m.mode == PLAY_VIDEO)
		close_overlay();
}

gboolean ui_media_image_viewer(void)
{
	return m.mode == VIEW;
}

gint64 ui_media_image_deadline(void)
{
	return m.mode == VIEW ? m.viewer.zoom_end : 0;
}

/* History is in display order. Find the nearest photo in this direction. */
static Json *view_neighbor(int direction)
{
	if (m.sticker || m.copying || m.view_album || !ui.history || !m.id ||
	    g_strcmp0(m.chat, ui.selected))
		return NULL;
	gboolean found = FALSE;
	int count = json_object_array_length(ui.history);

	for (int i = direction > 0 ? 0 : count - 1; i >= 0 && i < count;
	     i += direction) {
		Json *row = json_object_array_get_idx(ui.history, i);
		const char *id = ui_string(row, "id", "");

		if (found && *id &&
		    !strcmp(ui_string(row, "type", ""), "photo"))
			return row;
		if (!strcmp(id, m.id))
			found = TRUE;
	}
	return NULL;
}

static void view_save(void)
{
	Json *row = json_object_new_object();
	g_autofree char *album = g_strdup(m.view_album);
	g_autofree char *name = g_strdup_printf(
		"LINE-%s.%s", m.id, m.view_suffix ? m.view_suffix : "jpg");

	json_object_object_add(row, "id", json_object_new_string(m.id));
	json_object_object_add(row, "filename", json_object_new_string(name));
	open_picker(TRUE, row, FALSE);
	json_object_put(row);
	set(&m.view_album, album);
}

static void view_action(enum image_control action)
{
	struct ui_image_view *v = &m.viewer;
	gint64 now = g_get_monotonic_time();
	Json *row;

	switch (action) {
	case IMAGE_ZOOM_OUT:
	case IMAGE_ZOOM_IN: {
		double x = v->viewport.x + v->viewport.w / 2.;
		double y = v->viewport.y + v->viewport.h / 2.;

		ui_image_view_zoom(v, action == IMAGE_ZOOM_IN ? 1. : -1., x, y,
				   now, !ui_reduce_motion());
		break;
	}
	case IMAGE_RESET:
		if (m.image)
			ui_image_view_reset(v);
		break;
	case IMAGE_ROTATE:
		if (m.image) {
			ui_image_view_sample(v, now);
			ui_image_view_rotate(v);
		}
		break;
	case IMAGE_SAVE:
		if (m.image && m.id)
			view_save();
		break;
	case IMAGE_PREVIOUS:
	case IMAGE_NEXT:
		row = view_neighbor(action == IMAGE_PREVIOUS ? -1 : 1);
		if (row)
			picture(row);
		break;
	case IMAGE_CLOSE:
		close_overlay();
		break;
	default:
		break;
	}
	ui.dirty = TRUE;
}

static enum image_control control_at(int x, int y)
{
	for (guint i = IMAGE_ZOOM_OUT; i < IMAGE_CONTROLS; i++)
		if (at(m.view_controls[i], x, y))
			return i;
	return IMAGE_NOTHING;
}

static gboolean view_at(int x, int y)
{
	struct ui_image_rect r = ui_image_view_rect(&m.viewer);

	return m.image && at(m.view_clip, x, y) && x >= r.x && y >= r.y &&
	       x < r.x + r.w && y < r.y + r.h;
}

static gboolean view_key(const SDL_KeyboardEvent *event)
{
	enum image_control action;

	switch (event->keysym.sym) {
	case SDLK_ESCAPE:
		action = IMAGE_CLOSE;
		break;
	case SDLK_LEFT:
		action = IMAGE_PREVIOUS;
		break;
	case SDLK_RIGHT:
		action = IMAGE_NEXT;
		break;
	case SDLK_PLUS:
	case SDLK_EQUALS:
	case SDLK_KP_PLUS:
		action = IMAGE_ZOOM_IN;
		break;
	case SDLK_MINUS:
	case SDLK_KP_MINUS:
		action = IMAGE_ZOOM_OUT;
		break;
	case SDLK_0:
	case SDLK_KP_0:
		action = IMAGE_RESET;
		break;
	case SDLK_r:
		action = IMAGE_ROTATE;
		break;
	case SDLK_s:
		if (!(event->keysym.mod & KMOD_CTRL))
			return TRUE;
		action = IMAGE_SAVE;
		break;
	default:
		return TRUE;
	}
	if (!event->repeat)
		view_action(action);
	return TRUE;
}

static gboolean view_event(SDL_Event *event)
{
	switch (event->type) {
	case SDL_KEYDOWN:
		return view_key(&event->key);
	case SDL_MOUSEBUTTONDOWN: {
		int x = event->button.x, y = event->button.y;

		if (event->button.button != SDL_BUTTON_LEFT)
			return TRUE;
		m.view_down = TRUE;
		m.view_dragged = FALSE;
		m.view_press = control_at(x, y);
		m.view_outside = !view_at(x, y) && !at(m.view_bar, x, y);
		ui.hover_x = m.view_x = m.view_last_x = x;
		ui.hover_y = m.view_y = m.view_last_y = y;
		ui.dirty = TRUE;
		return TRUE;
	}
	case SDL_MOUSEBUTTONUP: {
		int x = event->button.x, y = event->button.y;
		enum image_control pressed = m.view_press;

		if (event->button.button != SDL_BUTTON_LEFT || !m.view_down)
			return TRUE;
		m.view_down = FALSE;
		m.view_press = IMAGE_NOTHING;
		if (!m.view_dragged && pressed && pressed == control_at(x, y))
			view_action(pressed);
		else if (!m.view_dragged && !pressed && m.view_outside &&
			 !view_at(x, y) && !at(m.view_bar, x, y))
			view_action(IMAGE_CLOSE);
		ui.dirty = TRUE;
		return TRUE;
	}
	case SDL_MOUSEMOTION: {
		int x = event->motion.x, y = event->motion.y;
		enum image_control hover = control_at(x, y);

		if (hover != control_at(ui.hover_x, ui.hover_y))
			ui.dirty = TRUE;
		ui.hover_x = x;
		ui.hover_y = y;
		if (!(event->motion.state & SDL_BUTTON_LMASK))
			m.view_down = FALSE;
		if (m.view_down && !m.view_press) {
			m.view_dragged |=
				abs(x - m.view_x) + abs(y - m.view_y) >= 5;
			if (m.view_dragged && !m.view_outside && m.image) {
				ui_image_view_sample(&m.viewer,
						     g_get_monotonic_time());
				ui_image_view_pan(&m.viewer, x - m.view_last_x,
						  y - m.view_last_y);
				m.view_last_x = x;
				m.view_last_y = y;
				ui.dirty = TRUE;
			}
		}
		return TRUE;
	}
	case SDL_MOUSEWHEEL: {
		int x, y;

#if SDL_VERSION_ATLEAST(2, 26, 0)
		x = event->wheel.mouseX;
		y = event->wheel.mouseY;
#else
		SDL_GetMouseState(&x, &y);
#endif
		ui_image_view_zoom(&m.viewer, ui_wheel_y(&event->wheel), x, y,
				   g_get_monotonic_time(), !ui_reduce_motion());
		ui.dirty = TRUE;
		return TRUE;
	}
	case SDL_DROPFILE:
		SDL_free(event->drop.file);
		return TRUE;
	case SDL_TEXTINPUT:
	case SDL_TEXTEDITING:
		return TRUE;
	case SDL_WINDOWEVENT:
		if (event->window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
			m.view_down = FALSE;
			m.view_press = IMAGE_NOTHING;
		}
		break;
	default:
		break;
	}
	return FALSE;
}

static void draw_view_control(enum image_control key, const char *glyph,
			      const char *label, Rect at_box, int size)
{
	m.view_controls[key] = at_box;
	double hover = ui_draw_hover(at_box);

	if (hover > 0. || m.view_press == key) {
		guint fill = m.view_press == key ?
				     UI_ACCENT :
				     ui_blend(UI_RAISED, UI_SELECTED, hover);

		ui_draw_rounded(at_box, at_box.h / 2, fill);
	}
	ui_draw_centered(glyph, at_box, size, 700,
			 m.view_press == key ? UI_ON_ACCENT : UI_HEADING);
	if (label && at(at_box, ui.hover_x, ui.hover_y))
		ui_draw_tooltip(at_box, label);
}

void ui_media_draw_image_viewer(gint64 now_us)
{
	struct ui_image_view *v = &m.viewer;
	const int size = 40, step = 46;
	const int count = IMAGE_SAVE - IMAGE_ZOOM_OUT + 1;
	const int width = count * step + 10;
	const int left = (ui.width - width) / 2;

	ui_draw_viewer_backdrop();
	memset(m.view_controls, 0, sizeof(m.view_controls));
	m.view_clip = (Rect){ 10, 52, ui.width - 20, ui.height - 128 };
	m.view_bar = (Rect){ 0 };
	if (m.image) {
		struct ui_image_rect clip = { m.view_clip.x, m.view_clip.y,
					      m.view_clip.w, m.view_clip.h };

		ui_image_view_layout(v, clip,
				     cairo_image_surface_get_width(m.image),
				     cairo_image_surface_get_height(m.image),
				     ui_pixel_scale());
		ui_image_view_sample(v, ui_reduce_motion() && v->zoom_end ?
						v->zoom_end :
						now_us);
		struct ui_image_rect bounds = ui_image_view_rect(v);

		ui_draw_viewed_image(animation_frame(m.image), &bounds,
				     m.view_clip, v->rotation);
		m.view_bar = (Rect){ left, ui.height - 61, width, size + 10 };
		ui_draw_rounded(m.view_bar, (size + 10) / 2, UI_RAISED);
		const int y = m.view_bar.y + 5;
		const char *const glyphs[] = { "−", "+",
					       v->fitted ? "1:1" : "⊡", "↻",
					       "↓" };
		const char *const tips[] = {
			_("Zoom out"),
			_("Zoom in"),
			v->fitted ? _("Actual size") : _("Fit to window"),
			_("Rotate clockwise"),
			_("Save attachment…"),
		};

		for (int i = 0; i < count; i++)
			draw_view_control(
				IMAGE_ZOOM_OUT + i, glyphs[i], tips[i],
				(Rect){ left + 8 + step * i, y, size, size },
				i == 2 ? 15 : 23);
	} else {
		const char *notice = m.note ? m.note : _("Loading…");

		ui_draw_label(notice,
			      (Rect){ 20, ui.height / 2 - 18, ui.width - 40,
				      68 },
			      15, 550, UI_HEADING, TRUE);
	}
	Rect title = { 20, 14, ui.width - 84, size };

	ui_draw_label(m.title, title, 18, 650, UI_HEADING, FALSE);
	draw_view_control(IMAGE_CLOSE, "×", _("Close"),
			  (Rect){ ui.width - 54, 10, size, size }, 24);
	if (view_neighbor(-1))
		draw_view_control(
			IMAGE_PREVIOUS, "‹", _("Previous image"),
			(Rect){ 12, ui.height / 2 - size / 2, size, size }, 30);
	if (view_neighbor(1))
		draw_view_control(IMAGE_NEXT, "›", _("Next image"),
				  (Rect){ ui.width - size - 12,
					  ui.height / 2 - size / 2, size,
					  size },
				  30);
}

static int visible_rows(void)
{
	return MAX(1, m.items.h / 34);
}

static void menu_select(int pos)
{
	if (m.mode == MENU) {
		enum message_action rows[16];
		int n = actions(rows);

		if (pos >= 0 && pos < n)
			menu_action(rows[pos]);
	} else if (m.mode == REACT && pos >= 0 &&
		   pos < (int)G_N_ELEMENTS(reaction_names) && !m.working) {
		Json *p = args(m.chat, m.id);

		json_object_object_add(
			p, "reaction",
			json_object_new_string(reaction_names[pos]));
		m.working = TRUE;
		ui_rpc("react", p, m.serial);
	}
}

static gboolean handle_key(SDL_KeyboardEvent k)
{
	SDL_Keycode code = k.keysym.sym;

	if (m.mode == CALL && code == SDLK_F11) {
		const enum stage_tile tiles[] = {
			m.focus,
			TILE_PEER,
			TILE_PEER_SCREEN,
			TILE_SELF,
		};
		for (guint i = 0; !k.repeat && i < G_N_ELEMENTS(tiles); i++) {
			const struct call_picture *picture =
				tile_picture(tiles[i]);

			if (has_picture(picture)) {
				enter_fullscreen(tiles[i]);
				break;
			}
		}
		return TRUE;
	}
	gboolean ctrl = (k.keysym.mod & KMOD_CTRL) != 0;

	if (call_docked() && !k.repeat && (k.keysym.mod & KMOD_ALT)) {
		if (code == SDLK_c && !ui_media_layer()) {
			show_call();
			return TRUE;
		}
		if (code == SDLK_m && m.can_mute && call_connected()) {
			call_rpc("callMute");
			return TRUE;
		}
	}
	if (m.mode == CLOSED) {
		if (ctrl && (k.keysym.mod & KMOD_ALT) && code == SDLK_s &&
		    !k.repeat && ui.selected && ui.photos) {
			ui_media_screenshot();
			return TRUE;
		}
		if (ctrl && (k.keysym.mod & KMOD_ALT) && code == SDLK_f &&
		    !k.repeat && ui.connected && ui.find_messages) {
			ui_find_open_all();
			return TRUE;
		}
		if ((k.keysym.mod & KMOD_SHIFT) && ctrl && code == SDLK_t &&
		    !k.repeat && ui_chat_visible() && ui.selected) {
			ui_chat_tools_open();
			return TRUE;
		}
		if (ctrl && code == SDLK_e && (ui.emojis || ui.stickers) &&
		    ui.selected && ui_chat_visible()) {
			show_emoji();
			return TRUE;
		}
		if (ctrl && code == SDLK_o && !k.repeat && ui_chat_visible() &&
		    ui.selected && (ui.files || ui.photos)) {
			open_attachment();
			return TRUE;
		}
		if (code == SDLK_ESCAPE && ui.reply_id &&
		    !g_strcmp0(ui.reply_chat, ui.selected)) {
			ui_media_reply_sent(ui.selected);
			return TRUE;
		}
		return FALSE;
	}
	if (code == SDLK_ESCAPE) {
		if (k.repeat)
			return TRUE;
		if (m.mode == CALL && call_active()) {
			minimize_call();
			return TRUE;
		}
		if (m.mode == DIAL && m.call_working)
			return TRUE;
		if (!m.working || m.mode == VIEW || m.mode == PLAY_VIDEO)
			close_overlay();
		return TRUE;
	}
	if (m.mode == CALL && !g_strcmp0(m.call_state, "incoming")) {
		if (!k.repeat && (k.keysym.mod & KMOD_ALT) && code == SDLK_a)
			primary();
		if (!k.repeat && (k.keysym.mod & KMOD_ALT) && code == SDLK_d)
			second();
		return TRUE;
	}
	if (m.mode == CALL && (k.keysym.mod & KMOD_ALT) && code == SDLK_m &&
	    !k.repeat) {
		second();
		return TRUE;
	}
	if (call_share_available() && (k.keysym.mod & KMOD_ALT) &&
	    code == SDLK_s && !k.repeat) {
		if (!m.share_working)
			call_rpc("callShare");
		return TRUE;
	}
	if (call_camera_available() && (k.keysym.mod & KMOD_ALT) &&
	    code == SDLK_v && !k.repeat) {
		if (!m.call_working)
			call_rpc("callCamera");
		return TRUE;
	}
	/* Other keys reach the composer and chat list. */
	if (call_stage_inline())
		return FALSE;
	if (m.mode == PICK && m.desktop_save)
		return TRUE;
	if (m.mode == PICK) {
		if (code == SDLK_UP || code == SDLK_DOWN) {
			if (m.entries && m.entries->len) {
				m.cursor = CLAMP(
					m.cursor + (code == SDLK_UP ? -1 : 1),
					0, (int)m.entries->len - 1);
				choose_item(m.cursor, FALSE);
				m.offset = CLAMP(
					m.offset,
					MAX(0, m.cursor - visible_rows() + 1),
					m.cursor);
			}
		} else if (code == SDLK_RETURN || code == SDLK_KP_ENTER) {
			if (!k.repeat)
				primary();
		} else
			ui_edit_key(&m.edit, k);
	} else if (m.mode == MENU || m.mode == REACT) {
		enum message_action arr[16];
		int count = m.mode == MENU ? actions(arr) :
					     (int)G_N_ELEMENTS(reaction_names);
		if (code == SDLK_UP || code == SDLK_DOWN) {
			m.cursor = CLAMP(m.cursor + (code == SDLK_UP ? -1 : 1),
					 0, count - 1);
			ui.dirty = TRUE;
		} else if (code == SDLK_RETURN && !k.repeat)
			menu_select(m.cursor);
	} else if ((code == SDLK_RETURN || code == SDLK_KP_ENTER) && !k.repeat)
		primary();
	return TRUE;
}

void ui_media_record_video(void)
{
	if (!ui.connected || !ui.selected || !ui.files)
		return;
	begin(CAMERA, ui.selected, NULL, _("Record a video"));
	set(&m.note,
	    _("Start the camera and microphone to record a video message."));
}

static void click_overlay(int x, int y, int clicks)
{
	if (m.mode == CONFIRM_CALL && clicks > 1)
		return;
	if (m.mode == CALL) {
		if (clicks == 2 && m.first_click_tile &&
		    enter_fullscreen(m.first_click_tile)) {
			/* The first click may already have rearranged the tiles. */
			m.focus = m.first_click_focus;
			return;
		}
		m.first_click_tile = 0;
		for (int i = 0; i < 4; i++) {
			if (at(m.fullscreen_button[i], x, y) &&
			    enter_fullscreen(i + 1)) {
				m.ignore_multiclick = TRUE;
				return;
			}
		}
	}
	if ((m.mode == MENU || m.mode == REACT) && !at(m.dialog, x, y)) {
		close_overlay();
		return;
	}
	if (at(m.third, x, y) && m.mode == PICK && !m.save && !m.friend_qr &&
	    !m.avatar_pick) {
		ui_media_record_video();
		return;
	}
	if (m.mode == PREVIEW && !m.working && at(m.file_option, x, y)) {
		m.as_file = TRUE;
		m.photo = FALSE;
		set(&m.note, NULL);
		g_clear_pointer(&m.image, cairo_surface_destroy);
		ui.dirty = TRUE;
		return;
	}
	if (at(m.third, x, y) && m.mode == PREVIEW && m.path) {
		play_review();
		return;
	}
	if (at(m.third, x, y) && m.mode == PLAY_VIDEO && !m.working) {
		open_picker(TRUE, m.row, FALSE);
		return;
	}
	if (m.mode == CALL && at(m.call_minimize, x, y)) {
		minimize_call();
		return;
	}
	if (call_camera_available() && at(m.third, x, y)) {
		if (!m.call_working)
			call_rpc("callCamera");
		return;
	}
	if (call_share_available() && at(m.share_button, x, y)) {
		if (!m.share_working)
			call_rpc("callShare");
		return;
	}
	if (m.mode == CALL && at(m.call_roster, x, y)) {
		int row = (y - m.call_roster.y) / CALL_ROSTER_ROW;
		Json *member = json_object_array_get_idx(
			m.call_participants, m.call_roster_offset + row);
		const char *id = ui_string(member, "id", "");

		if (*id && g_strcmp0(id, ui.self_id) &&
		    g_strcmp0(id, m.call_video_peer))
			ui_rpc("callVideoFocus", args(m.call_chat, id),
			       m.call_serial);
		return;
	}
	/* Clicking a tile focuses it; clicking the focused tile unfocuses. */
	for (int i = 0; m.mode == CALL && i < 4; i++)
		if (m.tile_rect[i].w && at(m.tile_rect[i], x, y)) {
			if (clicks == 2 && enter_fullscreen(i + 1))
				return;
			m.first_click_tile = i + 1;
			m.first_click_focus = m.focus;
			m.focus = m.focus == i + 1 ? 0 : i + 1;
			ui.dirty = TRUE;
			return;
		}
	if (at(m.primary, x, y))
		primary();
	else if (at(m.secondary, x, y))
		second();
	else if (m.mode == PICK && at(m.up, x, y)) {
		g_autofree char *p = g_path_get_dirname(m.directory);

		directory(p);
	} else if (at(m.items, x, y)) {
		int pos = m.offset + (y - m.items.y) / 34;

		if (m.mode == PICK)
			choose_item(pos, clicks >= 2);
		else
			menu_select((y - m.items.y) / 34);
	}
}

static gboolean fullscreen_event(SDL_Event *e)
{
	switch (e->type) {
	case SDL_WINDOWEVENT:
		if (e->window.windowID != SDL_GetWindowID(ui.window))
			return FALSE;
		if (e->window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
		    e->window.event == SDL_WINDOWEVENT_RESTORED) {
			gboolean full = (SDL_GetWindowFlags(ui.window) &
					 SDL_WINDOW_FULLSCREEN) != 0;

			/* Wayland acknowledges a fullscreen request asynchronously. */
			if (m.saw_fullscreen && !full) {
				m.window_expanded = FALSE;
				ui_media_leave_fullscreen();
			} else if (full)
				m.saw_fullscreen = TRUE;
			return FALSE;
		}
		if (e->window.event != SDL_WINDOWEVENT_CLOSE)
			return FALSE;
		ui_media_leave_fullscreen();
		SDL_FlushEvent(SDL_QUIT);
		return TRUE;
	case SDL_KEYDOWN:
		if (!e->key.repeat && (e->key.keysym.sym == SDLK_ESCAPE ||
				       e->key.keysym.sym == SDLK_F11))
			ui_media_leave_fullscreen();
		else if (e->key.keysym.mod & KMOD_ALT)
			handle_key(e->key);
		return TRUE;
	case SDL_MOUSEBUTTONDOWN:
		if (e->button.button != SDL_BUTTON_LEFT)
			return TRUE;
		if (e->button.clicks <= 1)
			m.ignore_multiclick = FALSE;
		else if (m.ignore_multiclick)
			return TRUE;
		if (at(fullscreen_exit(), e->button.x, e->button.y) ||
		    (e->button.clicks == 2 &&
		     e->button.y >= FULLSCREEN_BAR_H)) {
			ui_media_leave_fullscreen();
			m.ignore_multiclick = TRUE;
		}
		return TRUE;
	case SDL_MOUSEMOTION: {
		Rect r = fullscreen_exit();

		if (at(r, ui.hover_x, ui.hover_y) !=
		    at(r, e->motion.x, e->motion.y))
			ui.dirty = TRUE;
		ui.hover_x = e->motion.x;
		ui.hover_y = e->motion.y;
		return TRUE;
	}
	case SDL_DROPFILE:
		SDL_free(e->drop.file);
		return TRUE;
	case SDL_TEXTINPUT:
	case SDL_TEXTEDITING:
	case SDL_KEYUP:
	case SDL_MOUSEBUTTONUP:
	case SDL_MOUSEWHEEL:
		return TRUE;
	default:
		return FALSE;
	}
}

#if LINE_MEDIA_PLAYER
/*
 * The in-app player (media_player.c). It draws over the PLAY_VIDEO overlay,
 * or over the attachment preview when reviewing a recorded clip.
 */
static gboolean player_visible(void)
{
	return m.player && m.play_overlay == m.serial &&
	       (m.mode == PLAY_VIDEO || m.mode == PREVIEW);
}

static void clear_player_frame(void)
{
	reset_picture(&m.player_frame);
	g_clear_pointer(&m.player_frame.surface, cairo_surface_destroy);
	g_clear_pointer(&m.player_pixels, g_bytes_unref);
	m.player_frame = (struct call_picture){ 0 };
}

static void player_set_fullscreen(gboolean on)
{
	if (on == m.player_fullscreen)
		return;
	if (on && (SDL_GetWindowFlags(ui.window) & SDL_WINDOW_FULLSCREEN))
		return;
	if (SDL_SetWindowFullscreen(
		    ui.window, on ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0) < 0) {
		if (on)
			ui_status(_(
				"Full screen is unavailable on this display."));
		return;
	}
	m.player_fullscreen = on;
	ui.dirty = TRUE;
}

static void stop_player(void)
{
	player_set_fullscreen(FALSE);
	g_clear_pointer(&m.player, line_player_free);
	clear_player_frame();
	m.player_seen = 0;
	m.player_drag = 0;
	m.player_tick = -1;
}

static void player_wake(gpointer data)
{
	SDL_Event e = { 0 };

	(void)data;
	if (!g_atomic_int_compare_and_exchange(&m.player_posted, 0, 1))
		return;
	e.type = m.player_event;
	if (SDL_PushEvent(&e) != 1)
		g_atomic_int_set(&m.player_posted, 0);
}

static void apply_player_volume(void)
{
	if (m.player)
		line_player_set_volume(m.player, 1 - m.player_quiet,
				       m.player_muted);
}

static gboolean play_in_app(int fd, gboolean review)
{
	g_autoptr(GError) error = NULL;

	if (!m.player_event)
		m.player_event = SDL_RegisterEvents(1);
	if (m.player_event == (Uint32)-1) {
		close(fd);
		set(&m.note, _("Could not start the video player."));
		return FALSE;
	}
	stop_player();
	m.player = line_player_open(fd, ui_gpu_device_vendor(), player_wake,
				    NULL, &error);
	if (!m.player) {
		set(&m.note, error ? error->message :
				     _("Could not start the video player."));
		return FALSE;
	}
	m.play_review = review;
	m.play_overlay = m.serial;
	/* Each video starts at full volume, so a stray scroll does not last. */
	m.player_quiet = 0;
	m.player_muted = FALSE;
	apply_player_volume();
	set(&m.note, NULL);
	SDL_StopTextInput();
	ui.dirty = TRUE;
	return TRUE;
}

static void close_player(void)
{
	stop_player();
	if (m.mode == PLAY_VIDEO)
		close_overlay();
	ui.dirty = TRUE;
}

static void player_failed(const char *error)
{
	gboolean here = m.play_overlay == m.serial;

	stop_player();
	/* The player's messages have translations; _() keeps others as is. */
	if (here && (m.mode == PLAY_VIDEO || m.mode == PREVIEW)) {
		m.working = FALSE;
		set(&m.note, _(error));
	} else {
		ui_status(_(error));
	}
	ui.dirty = TRUE;
}

static void player_update(void)
{
	struct line_player_status st;
	struct line_player_picture pic;

	if (!m.player)
		return;
	if (!player_visible()) {
		stop_player();
		return;
	}
	line_player_status(m.player, &st);
	if (st.error) {
		g_autofree char *error = st.error;

		player_failed(error);
		return;
	}
	gboolean fresh =
		line_player_take_picture(m.player, m.player_seen, &pic);

	if (fresh) {
		struct call_picture *p = &m.player_frame;

		if (p->frame.width != pic.width ||
		    p->frame.height != pic.height ||
		    p->frame.rotation != pic.rotation)
			clear_player_frame();
		g_clear_pointer(&m.player_pixels, g_bytes_unref);
		m.player_pixels = pic.pixels;
		m.player_seen = pic.serial;
		p->pixels = (void *)g_bytes_get_data(pic.pixels, &p->size);
		line_camera_i420_frame(&p->frame, p->pixels, pic.width,
				       pic.height);
		p->frame.rotation = pic.rotation;
		p->generation = ++picture_generation;
		p->upload = p->convert = TRUE;
	}
	/* Redraw the controls four times a second; pictures alone are cheap. */
	int tick = (int)(st.position * 4) * 4 + st.paused * 2 + st.ended;

	if (tick != m.player_tick || !m.player_frame.view.w) {
		m.player_tick = tick;
		ui.dirty = TRUE;
	} else if (fresh) {
		if (ui.renderer || ui_gpu_active())
			ui.video_dirty = TRUE;
		else
			ui.dirty = TRUE;
	}
}

static void format_time(char *out, gsize size, double seconds)
{
	int s = isfinite(seconds) && seconds > 0 ? (int)seconds : 0;

	if (s >= 3600)
		g_snprintf(out, size, "%d:%02d:%02d", s / 3600, s / 60 % 60,
			   s % 60);
	else
		g_snprintf(out, size, "%d:%02d", s / 60, s % 60);
}

static double bar_fraction(Rect bar, int x)
{
	return bar.w > 0 ? CLAMP((double)(x - bar.x) / bar.w, 0, 1) : 0;
}

/*
 * The player is a dark full-window viewer laid out like Telegram Desktop's:
 * title, Save and Close along the top, the picture in the middle and one
 * 480 x 72 control panel centered below it. The play button sits at the
 * top of the panel, volume to its left and full screen to its right, with
 * the seek bar under them between the time played and the time left. Video
 * presenters draw above the canvas, so the panel sits under the picture
 * rather than over it. The colors stay dark in both themes.
 */
enum {
	PLAYER_BG = 0x0b0b0b,
	PLAYER_PANEL = 0x1f1f1f,
	PLAYER_HOVER = 0x3a3a3a,
	PLAYER_INK = 0xd6d6d6,
	PLAYER_INK_OVER = 0xffffff,
	PLAYER_TRACK = 0x5c5c5c,
	PLAYER_PANEL_W = 480,
	PLAYER_PANEL_H = 72,
	PLAYER_TOP_H = 56,
	PLAYER_MARGIN = 16
};

static void draw_track(Rect bar, double fraction, gboolean handle)
{
	int fill = (int)lround(bar.w * CLAMP(fraction, 0, 1));
	int mid = bar.y + bar.h / 2;

	ui_draw_rounded((Rect){ bar.x, mid - 1, bar.w, 3 }, 1, PLAYER_TRACK);
	ui_draw_rounded((Rect){ bar.x, mid - 1, fill, 3 }, 1, PLAYER_INK_OVER);
	if (handle)
		ui_draw_rounded((Rect){ bar.x + fill - 6, mid - 6, 12, 12 }, 6,
				PLAYER_INK_OVER);
}

static void control_button(Rect r, enum ui_icon icon)
{
	gboolean over = at(r, ui.hover_x, ui.hover_y);

	if (over)
		ui_draw_rounded(r, MIN(r.w, r.h) / 2, PLAYER_HOVER);
	ui_draw_icon(r, icon, over ? PLAYER_INK_OVER : PLAYER_INK);
}

static void draw_player(void)
{
	struct line_player_status st;

	line_player_status(m.player, &st);
	g_free(st.error);
	if (m.player_drag == 1)
		st.position = m.player_scrub * st.duration;
	/* The desktop may have left full screen on its own. */
	if (!(SDL_GetWindowFlags(ui.window) & SDL_WINDOW_FULLSCREEN))
		m.player_fullscreen = FALSE;
	int pw = MIN(PLAYER_PANEL_W, ui.width - 2 * PLAYER_MARGIN);
	int px = (ui.width - pw) / 2;
	int py = ui.height - PLAYER_PANEL_H - PLAYER_MARGIN;

	m.dialog = (Rect){ 0, 0, ui.width, ui.height };
	m.items = m.up = m.primary = m.secondary = m.third = (Rect){ 0 };
	ui_draw_box(m.dialog, PLAYER_BG);

	/* Title, Save and Close */
	m.player_close = (Rect){ ui.width - 48, 10, 36, 36 };
	control_button(m.player_close, UI_ICON_CLOSE);
	m.player_save = (Rect){ 0 };
	if (m.mode == PLAY_VIDEO && m.row) {
		const char *save = _("Save video");
		int sw = ui_text_width(save, 13, 600) + 28;

		m.player_save = (Rect){ m.player_close.x - sw - 8, 12, sw, 32 };
		ui_draw_rounded(m.player_save, 16,
				at(m.player_save, ui.hover_x, ui.hover_y) ?
					PLAYER_HOVER :
					PLAYER_PANEL);
		ui_draw_centered(save, m.player_save, 13, 600, PLAYER_INK_OVER);
	}
	int title_end = m.player_save.w ? m.player_save.x : m.player_close.x;

	ui_draw_label(m.mode == PLAY_VIDEO ? _("Play video") : m.title,
		      (Rect){ PLAYER_MARGIN, 16,
			      MAX(0, title_end - 2 * PLAYER_MARGIN), 24 },
		      16, 600, PLAYER_INK_OVER, FALSE);

	/* The picture */
	m.player_video = (Rect){ PLAYER_MARGIN, PLAYER_TOP_H,
				 ui.width - 2 * PLAYER_MARGIN,
				 MAX(0, py - 12 - PLAYER_TOP_H) };
	if (has_picture(&m.player_frame))
		draw_call_frame(&m.player_frame, m.player_video);
	else if (!st.ready)
		ui_draw_centered(_("Loading…"), m.player_video, 15, 500,
				 PLAYER_INK);
	else if (!st.video)
		ui_draw_centered(_("Audio only"), m.player_video, 15, 500,
				 PLAYER_INK);

	/* The panel */
	Rect panel = { px, py, pw, PLAYER_PANEL_H };
	gboolean over_panel = at(panel, ui.hover_x, ui.hover_y);

	ui_draw_rounded(panel, 12, PLAYER_PANEL);
	m.player_play = (Rect){ px + (pw - 40) / 2, py + 2, 40, 40 };
	control_button(m.player_play,
		       st.paused || st.ended ? UI_ICON_PLAY : UI_ICON_PAUSE);
	m.player_mute = (Rect){ px + 6, py + 6, 32, 32 };
	control_button(m.player_mute, m.player_muted || m.player_quiet >= 1 ?
					      UI_ICON_MUTED :
					      UI_ICON_VOLUME);
	/* A narrow panel keeps the toggle and drops the slider. */
	m.player_volume = (Rect){ 0 };
	if (pw >= 320) {
		m.player_volume = (Rect){ m.player_mute.x + 32 + 3, py + 12,
					  MIN(75, m.player_play.x - px - 47),
					  20 };
		draw_track(m.player_volume,
			   m.player_muted ? 0 : 1 - m.player_quiet,
			   m.player_drag == 2 ||
				   at(m.player_volume, ui.hover_x, ui.hover_y));
	}
	m.player_full = (Rect){ px + pw - 38, py + 6, 32, 32 };
	control_button(m.player_full, m.player_fullscreen ? UI_ICON_WINDOWED :
							    UI_ICON_FULLSCREEN);

	/* Time played, the seek bar and time left */
	char played[24], left[24];

	format_time(played, sizeof(played), st.position);
	left[0] = '-';
	format_time(left + 1, sizeof(left) - 1,
		    MAX(0, st.duration - st.position));
	int played_w = ui_text_width(played, 12, 600);
	int left_w = st.duration > 0 ? ui_text_width(left, 12, 600) : 0;
	int text_y = py + 46;

	ui_draw_label(played, (Rect){ px + 14, text_y, played_w + 4, 18 }, 12,
		      600, PLAYER_INK, FALSE);
	m.player_bar = (Rect){ 0 };
	if (st.duration > 0) {
		ui_draw_label(left,
			      (Rect){ px + pw - 14 - left_w, text_y, left_w + 4,
				      18 },
			      12, 600, PLAYER_INK, FALSE);
		int bx = px + 24 + played_w;

		m.player_bar = (Rect){ bx, py + 46,
				       MAX(0, px + pw - 24 - left_w - bx), 18 };
		draw_track(m.player_bar, st.position / st.duration,
			   m.player_drag == 1 || over_panel);
	}
}

static void player_toggle(void)
{
	struct line_player_status st;

	line_player_status(m.player, &st);
	g_free(st.error);
	line_player_set_paused(m.player,
			       !(st.paused || st.ended) ? TRUE : FALSE);
}

static void player_skip(double seconds)
{
	struct line_player_status st;

	line_player_status(m.player, &st);
	g_free(st.error);
	line_player_seek(m.player, st.position + seconds);
}

static void player_volume_step(double step)
{
	m.player_quiet = CLAMP(m.player_quiet - step, 0, 1);
	m.player_muted = FALSE;
	apply_player_volume();
	ui.dirty = TRUE;
}

static void player_scrub(int x, gboolean final)
{
	struct line_player_status st;
	gint64 now = g_get_monotonic_time();

	m.player_scrub = bar_fraction(m.player_bar, x);
	/* Seek while dragging at most ten times a second. */
	if (final || now - m.player_seeked >= 100000) {
		line_player_status(m.player, &st);
		g_free(st.error);
		line_player_seek(m.player, m.player_scrub * st.duration);
		m.player_seeked = now;
	}
	ui.dirty = TRUE;
}

static gboolean player_key(const SDL_KeyboardEvent *k)
{
	switch (k->keysym.sym) {
	case SDLK_ESCAPE:
		if (k->repeat)
			break;
		if (m.player_fullscreen)
			player_set_fullscreen(FALSE);
		else
			close_player();
		break;
	case SDLK_f:
		if (!k->repeat)
			player_set_fullscreen(!m.player_fullscreen);
		break;
	case SDLK_SPACE:
	case SDLK_k:
		if (!k->repeat)
			player_toggle();
		break;
	case SDLK_LEFT:
		player_skip(-5);
		break;
	case SDLK_RIGHT:
		player_skip(5);
		break;
	case SDLK_j:
		player_skip(-10);
		break;
	case SDLK_l:
		player_skip(10);
		break;
	case SDLK_HOME:
		line_player_seek(m.player, 0);
		break;
	case SDLK_UP:
		player_volume_step(0.1);
		break;
	case SDLK_DOWN:
		player_volume_step(-0.1);
		break;
	case SDLK_m:
		if (!k->repeat) {
			m.player_muted = !m.player_muted;
			apply_player_volume();
		}
		break;
	default:
		break;
	}
	ui.dirty = TRUE;
	return TRUE;
}

static gboolean player_input(SDL_Event *e)
{
	int x, y;

	switch (e->type) {
	case SDL_KEYDOWN:
		return player_key(&e->key);
	case SDL_TEXTINPUT:
	case SDL_TEXTEDITING:
		return TRUE;
	case SDL_MOUSEWHEEL:
		player_volume_step(ui_wheel_y(&e->wheel) > 0 ? 0.05 : -0.05);
		return TRUE;
	case SDL_MOUSEMOTION:
		x = e->motion.x;
		if (m.player_drag == 1)
			player_scrub(x, FALSE);
		else if (m.player_drag == 2) {
			m.player_quiet = 1 - bar_fraction(m.player_volume, x);
			m.player_muted = FALSE;
			apply_player_volume();
		}
		if (m.player_drag || at(m.dialog, x, e->motion.y) ||
		    at(m.dialog, ui.hover_x, ui.hover_y))
			ui.dirty = TRUE;
		ui.hover_x = x;
		ui.hover_y = e->motion.y;
		return TRUE;
	case SDL_MOUSEBUTTONUP:
		if (m.player_drag == 1)
			player_scrub(e->button.x, TRUE);
		m.player_drag = 0;
		SDL_CaptureMouse(SDL_FALSE);
		ui.dirty = TRUE;
		return TRUE;
	case SDL_MOUSEBUTTONDOWN:
		break;
	default:
		return FALSE;
	}
	x = e->button.x;
	y = e->button.y;
	if (e->button.button != SDL_BUTTON_LEFT)
		return TRUE;
	if (at(m.player_close, x, y)) {
		close_player();
	} else if (at(m.player_save, x, y)) {
		stop_player();
		open_picker(TRUE, m.row, FALSE);
	} else if (at(m.player_play, x, y)) {
		player_toggle();
	} else if (at(m.player_video, x, y)) {
		/* One click pauses; a double click undoes it and fills. */
		player_toggle();
		if (e->button.clicks == 2)
			player_set_fullscreen(!m.player_fullscreen);
	} else if (at(m.player_full, x, y)) {
		player_set_fullscreen(!m.player_fullscreen);
	} else if (at(m.player_mute, x, y)) {
		m.player_muted = !m.player_muted;
		if (!m.player_muted && m.player_quiet >= 1)
			m.player_quiet = 0.5;
		apply_player_volume();
	} else if (at(m.player_bar, x, y)) {
		m.player_drag = 1;
		SDL_CaptureMouse(SDL_TRUE);
		player_scrub(x, TRUE);
	} else if (at(m.player_volume, x, y)) {
		m.player_drag = 2;
		SDL_CaptureMouse(SDL_TRUE);
		m.player_quiet = 1 - bar_fraction(m.player_volume, x);
		m.player_muted = FALSE;
		apply_player_volume();
	}
	ui.dirty = TRUE;
	return TRUE;
}
#else
static void stop_player(void)
{
}
#endif

gboolean ui_media_event(SDL_Event *e)
{
	if (attachment_event(e))
		return TRUE;
#if LINE_MEDIA_PLAYER
	if (m.player_event && e->type == m.player_event) {
		g_atomic_int_set(&m.player_posted, 0);
		player_update();
		return TRUE;
	}
	if (player_visible() && player_input(e))
		return TRUE;
#endif
	if (m.play_event && e->type == m.play_event) {
		struct clip_event *clip = e->user.data1;

		if (m.playback && clip->serial == m.play_serial) {
			g_clear_pointer(&m.playback, line_video_play_free);
			if (clip->error) {
				if (m.play_review && m.mode == PREVIEW &&
				    m.serial == m.play_overlay)
					set(&m.note, clip->error);
				else
					ui_status(clip->error);
			}
		}
		free_clip_event(clip);
		return TRUE;
	}
	if (m.poster_event && e->type == m.poster_event) {
		struct poster_event *out = e->user.data1;
		gboolean current = out->serial == m.serial &&
				   m.mode == PREVIEW && m.working;

		if (out->progress) {
			if (current) {
				g_autofree char *note = g_strdup_printf(
					_("Converting the video… (%d%%)"),
					out->percent);

				set(&m.note, note);
				ui.dirty = TRUE;
			}
			free_poster_event(out);
			return TRUE;
		}
		if (m.poster_thread)
			g_thread_join(m.poster_thread);
		m.poster_thread = NULL;
		/* A clip FFmpeg could not prepare goes as a file. */
		if (current) {
			if (!out->as_video)
				ui_status(_(
					"This video could not be prepared for LINE, so it goes as a file."));
			send_preview(out->poster,
				     g_steal_pointer(&out->converted),
				     out->as_video);
		}
		free_poster_event(out);
		return TRUE;
	}
	if (m.screenshot_event && e->type == m.screenshot_event) {
		struct screenshot_event *out = e->user.data1;

		g_thread_join(m.screenshot_thread);
		m.screenshot_thread = NULL;
		g_clear_object(&m.screenshot_cancel);
		if (ui.connected && ui.selected && out->epoch == m.epoch) {
			if (out->path && m.mode == CLOSED &&
			    !ui_media_layer()) {
				prepare_attachment(out->path);
				if (m.mode == PREVIEW)
					set(&m.title, _("Screenshot"));
			} else {
				ui_status(
					out->error ?
						out->error :
						_("Screenshot saved by the desktop."));
			}
		}
		free_screenshot_event(out);
		return TRUE;
	}
	if (m.record_event && e->type == m.record_event) {
		struct recording_event *evt = e->user.data1;

		if (evt->serial == m.serial && m.mode == RECORDING) {
			if (evt->path) {
				m.mode = CAMERA;
				prepare_attachment(evt->path);
				if (m.mode == PREVIEW) {
					m.recorded =
						g_steal_pointer(&evt->path);
					set(&m.title, "Recorded video.mp4");
				}
			} else {
				m.mode = CAMERA;
				m.working = FALSE;
				set(&m.note, evt->error ?
						     evt->error :
						     _("Recording stopped."));
			}
		}
		free_record_event(evt);
		return TRUE;
	}
	if (m.decode_event && e->type == m.decode_event) {
		complete_decode(e->user.data1);
		return TRUE;
	}
	if (!ui.connected) {
		if (e->type == SDL_DROPFILE) {
			SDL_free(e->drop.file);
			return TRUE;
		}
		return FALSE;
	}
	if (ui_media_fullscreen() && fullscreen_event(e))
		return TRUE;
	if (m.mode == VIEW)
		return view_event(e);
	if (e->type == SDL_MOUSEBUTTONDOWN &&
	    e->button.button == SDL_BUTTON_LEFT) {
		if (e->button.clicks <= 1) {
			m.first_click_tile = TILE_NONE;
			m.ignore_multiclick = FALSE;
		} else if (m.ignore_multiclick)
			return TRUE;
	}
	if (e->type == SDL_MOUSEBUTTONDOWN &&
	    e->button.button == SDL_BUTTON_LEFT) {
		int target = ui_media_dock_hover(e->button.x, e->button.y);

		if (target) {
			if (target == -201)
				call_rpc("callEnd");
			else if (target == -202)
				call_rpc("callMute");
			else
				show_call();
			return TRUE;
		}
	}
	if (m.mode == CLOSED && ui_profile_event(e))
		return TRUE;
	if ((m.mode == CLOSED || call_stage_inline()) && !ui_lists_active() &&
	    ui_chat_tools_event(e))
		return TRUE;
	if (m.mode == CLOSED && !ui_lists_active() && ui_shared_event(e))
		return TRUE;
	if (m.mode == CLOSED && ui_lists_active() && ui_lists_event(e))
		return TRUE;
	if (m.mode == CLOSED && ui_groups_active() && ui_groups_event(e))
		return TRUE;
	if (m.mode == CLOSED && ui_openchat_active() && ui_openchat_event(e))
		return TRUE;
	if (m.mode == CLOSED && ui_find_event(e))
		return TRUE;
	if (m.mode == CLOSED && ui_friends_event(e))
		return TRUE;
	if (m.mode == CLOSED && !ui_find_active() && !ui_groups_active() &&
	    !ui_openchat_active() && !ui_friends_active() &&
	    !ui_chat_tools_active() && !ui_shared_active() &&
	    !ui_lists_active() && ui_lists_event(e))
		return TRUE;
	if (m.mode == EMOJI_PICKER && ui_emoji_input(e))
		return TRUE;
	if (e->type == SDL_DROPFILE) {
		if (ui.selected && (ui.photos || ui.files) && m.mode != CALL &&
		    !m.working)
			prepare_attachment(e->drop.file);
		SDL_free(e->drop.file);
		return TRUE;
	}
	if (e->type == SDL_KEYDOWN)
		return handle_key(e->key);
	/* Around an inline call stage, the chat behaves as usual. */
	if (call_stage_inline()) {
		int x = -1, y = -1;

		if (e->type == SDL_MOUSEBUTTONDOWN ||
		    e->type == SDL_MOUSEBUTTONUP)
			x = e->button.x, y = e->button.y;
		else if (e->type == SDL_MOUSEMOTION)
			x = e->motion.x, y = e->motion.y;
		else if (e->type == SDL_MOUSEWHEEL) {
			SDL_GetMouseState(&x, &y);
			if (m.mode == CALL && at(m.call_roster, x, y)) {
				static double carry;
				int steps = CLAMP(
					ui_wheel_rows(ui_wheel_y(&e->wheel),
						      &carry),
					-8, 8);
				int limit = call_roster_count() -
					    m.call_roster_rows;

				m.call_roster_offset =
					CLAMP(m.call_roster_offset - steps, 0,
					      MAX(0, limit));
				ui.dirty = TRUE;
				return TRUE;
			}
		}
		if (e->type == SDL_TEXTINPUT || e->type == SDL_TEXTEDITING ||
		    (x >= 0 && !at(m.dialog, x, y))) {
			if (e->type == SDL_MOUSEMOTION &&
			    at(m.dialog, ui.hover_x, ui.hover_y))
				ui.dirty = TRUE;
			return FALSE;
		}
	}
	if (m.mode != CLOSED) {
		switch (e->type) {
		case SDL_MOUSEBUTTONDOWN:
			if (e->button.button == SDL_BUTTON_LEFT)
				click_overlay(e->button.x, e->button.y,
					      e->button.clicks);
			return TRUE;
		case SDL_MOUSEMOTION:
			if (m.mode == CALL || m.mode == DIAL) {
				const Rect controls[] = {
					m.primary,
					m.secondary,
					m.third,
					m.share_button,
					m.call_minimize,
					m.fullscreen_button[0],
					m.fullscreen_button[1],
					m.fullscreen_button[3]
				};
				int x = e->motion.x, y = e->motion.y;

				if (at(m.call_roster, x, y) ||
				    at(m.call_roster, ui.hover_x, ui.hover_y))
					ui.dirty = TRUE;
				for (guint i = 0; i < G_N_ELEMENTS(controls);
				     i++)
					if (at(controls[i], x, y) !=
					    at(controls[i], ui.hover_x,
					       ui.hover_y))
						ui.dirty = TRUE;
				ui.hover_x = x;
				ui.hover_y = y;
			}
			if ((m.mode == MENU || m.mode == REACT) &&
			    at(m.items, e->motion.x, e->motion.y)) {
				int pos = (e->motion.y - m.items.y) / 34;

				if (pos != m.cursor) {
					m.cursor = pos;
					ui.dirty = TRUE;
				}
			}
			return TRUE;
		case SDL_MOUSEWHEEL: {
			static double carry;
			int rows = ui_wheel_rows(ui_wheel_y(&e->wheel), &carry);

			if (m.mode == PICK && m.entries) {
				m.offset =
					CLAMP(m.offset - 3 * rows, 0,
					      MAX(0, (int)m.entries->len -
							     visible_rows()));
				ui.dirty = TRUE;
			}
			return TRUE;
		}
		case SDL_TEXTINPUT:
			if (m.mode == PICK && !m.working)
				ui_insert(&m.edit, e->text.text);
			return TRUE;
		case SDL_TEXTEDITING:
			if (m.mode == PICK)
				set(&ui.composition, e->edit.text);
			return TRUE;
		default:
			return FALSE;
		}
	}
	if (e->type != SDL_MOUSEBUTTONDOWN || !ui_chat_visible() ||
	    !ui.selected)
		return FALSE;
	int x = e->button.x, y = e->button.y;

	if (e->button.button == SDL_BUTTON_LEFT) {
		if (at(ui.chat_tools, x, y)) {
			ui_chat_tools_open();
			return TRUE;
		}
		if ((ui.emojis || ui.stickers) && at(ui.emoji, x, y)) {
			show_emoji();
			return TRUE;
		}
		if ((ui.files || ui.photos) && at(ui.attach, x, y)) {
			open_attachment();
			return TRUE;
		}
		if (ui_media_can_call(FALSE) && at(ui.call, x, y)) {
			confirm_call(FALSE);
			return TRUE;
		}
		if (ui_media_can_call(TRUE) && at(ui.video, x, y)) {
			confirm_call(TRUE);
			return TRUE;
		}
	}
	Json *row = ui_row_at(x, y);

	if (!row || !strcmp(ui_string(row, "type", ""), "unsent"))
		return FALSE;
	if (e->button.button == SDL_BUTTON_RIGHT) {
		m.menu_x = x;
		m.menu_y = y;
		menu_row(row);
		return TRUE;
	}
	if (e->button.button == SDL_BUTTON_LEFT && ui_is_photo(row)) {
		if (!strcmp(ui_string(row, "type", ""), "sticker") &&
		    json_object_get_boolean(ui_field(row, "hasSound"))) {
			ui_rpc("stickerSound",
			       args(ui.selected, ui_string(row, "id", "")), 0);
			return TRUE;
		}
		picture(row);
		return TRUE;
	}
	if (e->button.button == SDL_BUTTON_LEFT && ui_is_video(row)) {
		open_video(row);
		return TRUE;
	}
	if (e->button.button == SDL_BUTTON_LEFT &&
	    !strcmp(ui_string(row, "type", ""), "audio")) {
		ui_rpc("openAudio", args(ui.selected, ui_string(row, "id", "")),
		       0);
		return TRUE;
	}
	if (e->button.button == SDL_BUTTON_LEFT && ui.files && file_kind(row)) {
		open_picker(TRUE, row, FALSE);
		return TRUE;
	}
	return FALSE;
}

/* The same canvas handles image review, file browsing and call controls. */
int ui_media_layer(void)
{
	if (m.mode == CLOSED && ui_profile_active())
		return ui_profile_layer();
	if (m.mode == CLOSED && ui_lists_active())
		return 82;
	if (m.mode == CLOSED && (ui_chat_tools_active() || ui_shared_active()))
		return 83;
	if (m.mode == CLOSED && ui_find_active())
		return 81;
	if (m.mode == CLOSED && ui_groups_active())
		return 80;
	if (m.mode == CLOSED && ui_openchat_active())
		return 84;
	return m.mode == CLOSED			 ? 0 :
	       m.mode == MENU || m.mode == REACT ? 1 :
						   (int)m.mode + 2;
}

/*
 * Confirmations hold a heading, a line or two and the button row. They are
 * sized to that content, not to the attachment picker.
 */
static gboolean compact_dialog(void)
{
	return m.mode == CONFIRM_CALL || m.mode == UNSEND ||
	       m.mode == REPLACE || (m.mode == PICK && m.desktop_save) ||
	       (m.mode == PREVIEW && !m.photo && !m.image);
}

enum {
	COMPACT_PAD = 20, /* logical pixels, scaled with the canvas on HiDPI */
	COMPACT_WIDTH = 340,
	COMPACT_BUTTON_H = 36,
	COMPACT_GAP = 8
};

static int compact_button_width(const char *label, int room)
{
	return MIN(MAX(ui_text_width(label, 14, 600) + 32, 88), room);
}

static void draw_compact_dialog(void)
{
	int w = MIN(COMPACT_WIDTH, ui.width - 24);
	int inner = w - 2 * COMPACT_PAD;
	gboolean playable = m.mode == PREVIEW && !m.working &&
			    attachment_playable(m.path);
	gboolean as_file = m.mode == PREVIEW && !m.working && ui.files &&
			   strcmp(natural_type(m.path), "file");
	const char *heading =
		m.mode == CONFIRM_CALL ?
			(request_video ? _("Video call") : _("Voice call")) :
		m.mode == UNSEND  ? _("Unsend message") :
		m.mode == REPLACE ? _("File already exists") :
		m.mode == PICK	  ? _("Save attachment") :
				    _("Send file");
	/* The peer, the file being sent, or the file being saved. */
	const char *body = m.mode == UNSEND ? NULL : m.title;
	const char *yes =
		m.mode == CONFIRM_CALL ?
			(request_video ? _("Video call") : _("Call")) :
		m.mode == UNSEND  ? _("Unsend") :
		m.mode == REPLACE ? _("Replace") :
		m.mode == PICK	  ? NULL :
		m.working	  ? _("Please wait…") :
				    _("Send");
	const char *no = _("Cancel");
	int heading_h = ui_text_height(heading, inner, 18, 700);
	int body_h = body && *body ? ui_text_height(body, inner, 15, 500) : 0;
	int note_h =
		m.note && *m.note ? ui_text_height(m.note, inner, 13, 500) : 0;
	int h = COMPACT_PAD + heading_h + (body_h ? 6 + body_h : 0) +
		(playable ? 12 + COMPACT_BUTTON_H : 0) +
		(note_h ? 8 + note_h : 0) + 20 + COMPACT_BUTTON_H + COMPACT_PAD;

	h = MIN(h, ui.height - 24);
	int x = (ui.width - w) / 2, y = (ui.height - h) / 2;
	int top = y + COMPACT_PAD;

	m.dialog = (Rect){ x, y, w, h };
	m.items = m.up = m.third = m.file_option = (Rect){ 0 };
	ui_scrim();
	ui_draw_box(m.dialog, UI_DIALOG);
	ui_draw_label(heading, (Rect){ x + COMPACT_PAD, top, inner, heading_h },
		      18, 700, UI_HEADING, TRUE);
	top += heading_h;
	if (body_h) {
		top += 6;
		ui_draw_label(body,
			      (Rect){ x + COMPACT_PAD, top, inner, body_h }, 15,
			      500, UI_MUTED, TRUE);
		top += body_h;
	}
	if (playable) {
		int half = (inner - COMPACT_GAP) / 2;

		top += 12;
		m.third =
			(Rect){ x + COMPACT_PAD, top, half, COMPACT_BUTTON_H };
		ui_draw_button(m.third, _("Play preview"), FALSE);
		if (as_file) {
			m.file_option = (Rect){ x + w - COMPACT_PAD - half, top,
						half, COMPACT_BUTTON_H };
			ui_draw_button(m.file_option, _("Send as file"), FALSE);
		}
		top += COMPACT_BUTTON_H;
	}
	if (note_h)
		ui_draw_label(m.note,
			      (Rect){ x + COMPACT_PAD, top + 8, inner, note_h },
			      13, 500, UI_MUTED, TRUE);
	/* Cancel, then the action on the right, as in desktop dialogs. */
	int bottom = y + h - COMPACT_PAD - COMPACT_BUTTON_H;
	int room = (inner - COMPACT_GAP) / 2;
	int yes_w = yes ? compact_button_width(yes, room) : 0;
	int no_w = compact_button_width(no, room);
	int right = x + w - COMPACT_PAD;

	m.primary =
		yes ? (Rect){ right - yes_w, bottom, yes_w, COMPACT_BUTTON_H } :
		      (Rect){ 0 };
	m.secondary = (Rect){ right - yes_w - (yes ? COMPACT_GAP : 0) - no_w,
			      bottom, no_w, COMPACT_BUTTON_H };
	if (yes)
		ui_draw_button(m.primary, yes, TRUE);
	ui_draw_button(m.secondary, no, FALSE);
}

void ui_media_overlay(void)
{
	m.call_frame.view.w = m.self_frame.view.w = m.share_frame.view.w = 0;
	/* Settings stay behind the avatar picker. */
	if (ui_profile_active()) {
		ui_profile_draw();
		if (m.mode == CLOSED)
			return;
	}
	if (ui_openchat_active()) {
		ui_openchat_draw();
		if (m.mode == CLOSED)
			return;
	}
	if (m.mode == CLOSED && ui_lists_active()) {
		ui_lists_draw();
		return;
	}
	if ((m.mode == CLOSED || call_stage_inline()) &&
	    ui_chat_tools_active()) {
		ui_chat_tools_draw();
		return;
	}
	if (m.mode == CLOSED && ui_shared_active()) {
		ui_shared_draw();
		return;
	}
	if (m.mode == CLOSED && ui_find_active()) {
		ui_find_draw();
		return;
	}
	if (m.mode == CLOSED && ui_groups_active()) {
		ui_groups_overlay();
		return;
	}
	if (m.mode == CLOSED)
		return;
	if (m.mode == EMOJI_PICKER) {
		ui_emoji_draw();
		return;
	}
	m.third = (Rect){ 0 };
	if (m.mode == MENU || m.mode == REACT) {
		const char *const labels[] = { _("Reply"),
					       _("Copy text"),
					       _("React…"),
					       _("View image"),
					       _("Save attachment…"),
					       _("Unsend…"),
					       _("Copy image"),
					       _("Forward…"),
					       _("Announce…"),
					       _("Mention sender"),
					       _("Play video"),
					       _("Play sound"),
					       _("Delete for everyone"),
					       _("Report…"),
					       _("Reply in thread") };
		enum message_action arr[16];
		int count = m.mode == MENU ? actions(arr) :
					     (int)G_N_ELEMENTS(reaction_labels);
		int width = MIN(ui.width - 16, 220), height = count * 34 + 16;
		int x = CLAMP(m.menu_x, 8, ui.width - width - 8),
		    y = CLAMP(m.menu_y, 8, ui.height - height - 8);
		m.dialog = (Rect){ x, y, width, height };
		m.items = (Rect){ x + 6, y + 8, width - 12, count * 34 };
		m.primary = (Rect){ 0 };
		m.secondary = (Rect){ 0 };
		ui_draw_rounded((Rect){ x - 1, y - 1, width + 2, height + 2 },
				9, UI_LINE);
		ui_draw_rounded(m.dialog, 8, UI_RAIL);
		for (int j = 0; j < count; j++) {
			Rect r = { m.items.x, m.items.y + j * 34, m.items.w,
				   32 };
			if (m.cursor == j)
				ui_draw_rounded(r, 4, UI_SELECTED);
			ui_draw_label(m.mode == MENU ? labels[arr[j]] :
						       _(reaction_labels[j]),
				      (Rect){ r.x + 9, r.y + 5, r.w - 15, 25 },
				      14, 500, UI_HEADING, FALSE);
		}
		return;
	}
	if (m.mode == DIAL || m.mode == CALL) {
		draw_call_stage();
		return;
	}
#if LINE_MEDIA_PLAYER
	m.player_frame.view.w = 0;
	if (player_visible()) {
		draw_player();
		return;
	}
#endif
	if (compact_dialog()) {
		draw_compact_dialog();
		return;
	}
	int w = MIN(620, ui.width - 24), h = MIN(530, ui.height - 24);

	if (m.mode == CAMERA || m.mode == RECORDING || m.mode == PLAY_VIDEO)
		h = MIN(h, 246);
	if (m.mode == MENU || m.mode == REACT)
		h = MIN(h, 350);
	int x = (ui.width - w) / 2, y = (ui.height - h) / 2;

	m.dialog = (Rect){ x, y, w, h };
	m.items = (Rect){ 0 };
	m.up = (Rect){ 0 };
	m.primary = (Rect){ 0 };
	m.secondary = (Rect){ 0 };
	ui_scrim();
	ui_draw_box(m.dialog, UI_DIALOG);
	const char *heading =
		m.mode == PICK ?
			(m.avatar_pick ? _("Choose a profile picture") :
			 m.friend_qr   ? _("Read QR image") :
			 m.save	       ? _("Save attachment") :
					 _("Choose an attachment")) :
		m.mode == PREVIEW ?
			(m.photo ? _("Send photo") : _("Send file")) :
		m.mode == CONFIRM_CALL ?
			(request_video ? _("Video call") : _("Voice call")) :
		m.mode == REACT	  ? _("React to message") :
		m.mode == UNSEND  ? _("Unsend message") :
		m.mode == REPLACE ? _("File already exists") :
				    m.title;
	ui_draw_label(heading,
		      (Rect){ x + 20, y + 16,
			      w - (m.mode == PICK && !m.save && !m.friend_qr &&
						   !m.avatar_pick && ui.files ?
					   160 :
					   40),
			      35 },
		      21, 700, UI_HEADING, FALSE);
	int bottom = y + h - 55;

	m.primary = (Rect){ x + w - 150, bottom, 130, 36 };
	m.secondary = (Rect){ x + 20, bottom, 116, 36 };
	const char *yes = NULL, *no = NULL;
	guint muted = UI_MUTED;

	if (m.mode == PICK) {
		m.path_entry = (Rect){ x + 20, y + 65, w - 85, 38 };
		m.up = (Rect){ x + w - 55, y + 65, 35, 38 };
		ui_draw_path_entry(&m.edit, m.path_entry);
		ui_draw_button(m.up, "↑", FALSE);
		m.items = (Rect){ x + 20, y + 118, w - 40,
				  MAX(34, bottom - y - 173) };
		int rows = visible_rows();

		for (int j = 0; m.entries && j < rows &&
				(guint)(m.offset + j) < m.entries->len;
		     j++) {
			struct file_item *f =
				g_ptr_array_index(m.entries, m.offset + j);
			Rect r = { m.items.x, m.items.y + j * 34, m.items.w,
				   33 };
			if (m.cursor == m.offset + j)
				ui_draw_box(r, UI_SELECTED);
			ui_draw_label(f->dir ? "▸" : "·",
				      (Rect){ r.x + 7, r.y + 5, 20, 26 }, 16,
				      600, muted, FALSE);
			ui_draw_label(f->name,
				      (Rect){ r.x + 31, r.y + 5, r.w - 40, 26 },
				      15, f->dir ? 650 : 400, UI_HEADING,
				      FALSE);
		}
		if (!m.save && !m.friend_qr && !m.avatar_pick && ui.files) {
			m.third = (Rect){ x + w - 132, y + 16, 112, 34 };
			ui_draw_button(m.third, _("Record video"), FALSE);
		}
		yes = m.save ? _("Save") : _("Choose");
		no = _("Cancel");
	} else if (m.mode == PREVIEW) {
		ui_draw_label(m.title, (Rect){ x + 20, y + 55, w - 40, 30 }, 15,
			      500, muted, FALSE);
		Rect image = { x + 20, y + 93, w - 40, h - 210 };

		if (m.image)
			ui_draw_image(animation_frame(m.image), image);
		else if (m.working)
			ui_draw_label(_("Loading…"),
				      (Rect){ image.x, image.y + 12, image.w,
					      32 },
				      15, 500, muted, FALSE);
		m.file_option = (Rect){ 0 };
		gboolean playable = attachment_playable(m.path);

		if (playable && !m.working) {
			m.third = (Rect){ x + 20, y + 102, 132, 36 };
			ui_draw_button(m.third, _("Play preview"), FALSE);
		}
		if (!m.working && ui.files &&
		    (m.photo || strcmp(natural_type(m.path), "file"))) {
			int option_x = x + (playable ? 160 : 20);

			m.file_option = (Rect){ option_x,
						m.photo ? bottom - 80 : y + 102,
						MIN(152, x + w - 20 - option_x),
						36 };
			ui_draw_button(m.file_option, _("Send as file"), FALSE);
		}
		yes = m.working ? _("Please wait…") : _("Send");
		no = _("Cancel");
	} else if (m.mode == PLAY_VIDEO) {
		no = _("Close");
		if (!m.working) {
			yes = _("Retry");
			m.third = (Rect){ x + 20, y + 67, 118, 34 };
			ui_draw_button(m.third, _("Save video"), FALSE);
		}
	} else if (m.mode == CAMERA || m.mode == RECORDING) {
		yes = m.mode == CAMERA ? _("Start recording") :
		      m.working	       ? _("Finishing…") :
					 _("Stop recording");
		no = _("Cancel");
	} else {
		yes = m.mode == REPLACE ? _("Replace") : _("Unsend");
		no = _("Cancel");
	}
	if (m.note && *m.note)
		ui_draw_label(m.note, (Rect){ x + 20, bottom - 48, w - 40, 46 },
			      13, 500, muted, TRUE);
	if (yes)
		ui_draw_button(m.primary, yes, TRUE);
	else
		m.primary = (Rect){ 0 };
	if (no)
		ui_draw_button(m.secondary, no, FALSE);
	else
		m.secondary = (Rect){ 0 };
}
