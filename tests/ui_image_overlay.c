// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui_gpu.h"
#include "ui_motion.h"
#include "ui_private.h"
#include "media_player_config.h"
#if LINE_MEDIA_PLAYER
#include "media_player.h"
#endif
#include <fcntl.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static char *picture_id;
static guint picture_tag, video_tag;

gboolean __wrap_ui_rpc(const char *method, Json *params, guint tag)
{
	if (!strcmp(method, "photo") && tag) {
		g_free(picture_id);
		picture_id = g_strdup(ui_string(params, "id", NULL));
		picture_tag = tag;
	}
	if (!strcmp(method, "openVideo") && tag)
		video_tag = tag;
	json_object_put(params);
	return TRUE;
}

static Json *message(const char *id, const char *type)
{
	Json *row = json_object_new_object();

	json_object_object_add(row, "id", json_object_new_string(id));
	json_object_object_add(row, "type", json_object_new_string(type));
	json_object_object_add(row, "from", json_object_new_string("Peer"));
	json_object_object_add(row, "text", json_object_new_string(""));
	return row;
}

static void key(SDL_Keycode code)
{
	SDL_Event event = { .key = { .type = SDL_KEYDOWN,
				     .keysym.sym = code } };

	g_assert_true(ui_media_event(&event));
}

static void button(Uint32 type, int x, int y)
{
	SDL_Event event = { .button = { .type = type,
					.button = SDL_BUTTON_LEFT,
					.x = x,
					.y = y,
					.clicks = 1 } };

	g_assert_true(ui_media_event(&event));
}

static guint8 green(SDL_Surface *surface, int x, int y)
{
	guint8 r, g, b;
	guint32 pixel;
	const guint8 *src = (guint8 *)surface->pixels + y * surface->pitch +
			    x * surface->format->BytesPerPixel;

	g_assert_cmpint(surface->format->BytesPerPixel, ==, sizeof(pixel));
	memcpy(&pixel, src, sizeof(pixel));
	SDL_GetRGB(pixel, surface->format, &r, &g, &b);
	return g;
}

static cairo_status_t write_png(void *data, const guint8 *bytes,
				unsigned int size)
{
	int fd = *(int *)data;

	return write(fd, bytes, size) == size ? CAIRO_STATUS_SUCCESS :
						CAIRO_STATUS_WRITE_ERROR;
}

static void pass_picture(void)
{
	int fd = memfd_create("image-fixture", MFD_CLOEXEC);
	cairo_surface_t *image =
		cairo_image_surface_create(CAIRO_FORMAT_RGB24, 320, 160);
	cairo_t *cr = cairo_create(image);

	g_assert_cmpint(fd, >=, 0);
	cairo_set_source_rgb(cr, 1, 0, 0);
	cairo_paint(cr);
	cairo_set_source_rgb(cr, 0, 1, 0);
	cairo_rectangle(cr, 0, 0, 160, 160);
	cairo_fill(cr);
	g_assert_cmpint(cairo_surface_write_to_png_stream(image, write_png,
							  &fd),
			==, CAIRO_STATUS_SUCCESS);
	cairo_destroy(cr);
	cairo_surface_destroy(image);
	Json *params = message(picture_id, "photo");
	Json *result = json_object_new_object();

	json_object_object_add(params, "chat",
			       json_object_new_string(ui.selected));
	json_object_object_add(result, "fd", json_object_new_int(fd));
	ui_media_reply("photo", params, picture_tag, result, NULL);
	json_object_put(result);
	json_object_put(params);
}

static void open_row(const char *id)
{
	for (int y = ui.conversation.y; y < ui.composer.y; y += 4) {
		for (int x = ui.conversation.x; x < ui.width; x += 4) {
			Json *row = ui_row_at(x, y);

			if (!strcmp(ui_string(row, "id", ""), id)) {
				button(SDL_MOUSEBUTTONDOWN, x, y);
				return;
			}
		}
	}
	g_assert_not_reached();
}

static void open_first_photo(void)
{
	open_row("1");
}

static SDL_Surface *canvas(void)
{
	return ui_gpu_active() ? ui.buffer : SDL_GetWindowSurface(ui.window);
}

static void start_fixture(void)
{
	const char *driver = g_getenv("AVERNELLA_TEST_VIEWER_VULKAN");

	SDL_setenv("SDL_VIDEODRIVER", driver ? driver : "dummy", 1);
	g_setenv("LINE_DISABLE_GPU", driver ? "0" : "1", TRUE);
	g_setenv("LINE_REDUCE_MOTION", "1", TRUE);
	g_assert_cmpint(SDL_Init(SDL_INIT_VIDEO), ==, 0);
	ui.window = ui_gpu_window("Offline viewer fixture", 0, 0, 800, 500,
				  SDL_WINDOW_SHOWN);
	g_assert_nonnull(ui.window);
	g_assert_true(ui_draw_init());
	if (driver)
		g_assert_true(ui_gpu_active());
	ui_motion_refresh_preferences();
	ui.connected = ui.active = ui.photos = ui.files = TRUE;
	ui.chats = json_object_new_array();
	ui.history = json_object_new_array();
	ui.visible = g_array_new(FALSE, FALSE, sizeof(guint));
	ui.sending = g_hash_table_new(g_str_hash, g_str_equal);
	ui.selected = g_strdup("u11111111111111111111111111111111");
	ui.name = g_strdup("Self");
	ui.message.value = g_string_new("");
	ui.search.value = g_string_new("");
	json_object_array_add(ui.history, message("1", "photo"));
	json_object_array_add(ui.history, message("2", "text"));
	json_object_array_add(ui.history, message("3", "photo"));
}

static void stop_fixture(void)
{
	ui_media_shutdown();
	ui_draw_shutdown();
	ui_motion_shutdown();
	g_clear_pointer(&ui.selected, g_free);
	g_clear_pointer(&ui.name, g_free);
	g_clear_pointer(&ui.notice, g_free);
	g_clear_pointer(&picture_id, g_free);
	g_string_free(ui.message.value, TRUE);
	g_string_free(ui.search.value, TRUE);
	g_hash_table_unref(ui.sending);
	g_array_unref(ui.visible);
	json_object_put(ui.chats);
	json_object_put(ui.history);
	SDL_DestroyWindow(ui.window);
	SDL_Quit();
}

static void viewer(void)
{
	start_fixture();
	ui_draw();
	open_first_photo();
	g_assert_true(ui_media_image_viewer());
	g_assert_cmpstr(picture_id, ==, "1");

	pass_picture();
	const gint64 until = g_get_monotonic_time() + 2000 * 1000;

	do {
		SDL_Event event;

		if (!SDL_WaitEventTimeout(&event, 100))
			continue;
		ui_media_event(&event);
		ui_draw();
	} while (green(canvas(), 200, 220) < 210 &&
		 g_get_monotonic_time() < until);
	SDL_Surface *surface = canvas();

	/* Clockwise rotation moves the clear green half from left to top. */
	g_assert_cmpuint(green(surface, 200, 220), >, 210);
	g_assert_cmpuint(green(surface, 600, 220), <, 45);
	key(SDLK_r);
	ui_draw();
	g_assert_cmpuint(green(surface, 400, 150), >, 210);
	g_assert_cmpuint(green(surface, 400, 330), <, 45);

	key(SDLK_RIGHT);
	g_assert_cmpstr(picture_id, ==, "3");
	key(SDLK_LEFT);
	g_assert_cmpstr(picture_id, ==, "1");
	ui_draw();
	button(SDL_MOUSEBUTTONDOWN, 0, 0);
	button(SDL_MOUSEBUTTONUP, 0, 0);
	g_assert_false(ui_media_image_viewer());
	open_first_photo();
	key(SDLK_ESCAPE);
	g_assert_false(ui_media_image_viewer());
	stop_fixture();
}

#if LINE_MEDIA_PLAYER
/* Share of sampled pixels in r that are not black. */
static double lit(SDL_Surface *surface, Rect r)
{
	guint lit = 0, total = 0;

	for (int y = r.y + 4; y < r.y + r.h - 4; y += 9) {
		for (int x = r.x + 4; x < r.x + r.w - 4; x += 9) {
			guint8 red, gr, blue;
			guint32 pixel;
			const guint8 *src = (guint8 *)surface->pixels +
					    y * surface->pitch + x * 4;

			memcpy(&pixel, src, sizeof(pixel));
			SDL_GetRGB(pixel, surface->format, &red, &gr, &blue);
			lit += MAX(red, MAX(gr, blue)) > 40;
			total++;
		}
	}
	return total ? lit / (double)total : 0;
}

static void pump(gint64 ms, gboolean (*done)(void))
{
	const gint64 until = g_get_monotonic_time() + ms * 1000;

	do {
		SDL_Event event;

		if (SDL_WaitEventTimeout(&event, 50))
			ui_media_event(&event);
		ui_draw();
	} while (!(done && done()) && g_get_monotonic_time() < until);
}

static gboolean picture_shown(void)
{
	/* The middle of the 800 x 500 window lies inside the picture. */
	return lit(canvas(), (Rect){ 250, 150, 300, 160 }) > 0.5;
}

static void video_player(void)
{
	g_autofree char *ffmpeg = g_find_program_in_path("ffmpeg");

	if (!ffmpeg) {
		g_test_skip("ffmpeg is not installed");
		return;
	}
	if (!line_player_available()) {
		g_test_skip("libmpv.so.2 is not installed");
		return;
	}
	g_autofree char *dir = g_dir_make_tmp("avernella-video-XXXXXX", NULL);
	g_autofree char *clip = g_build_filename(dir, "clip.mp4", NULL);
	static const char *const options[] = {
		"-loglevel", "error",
		"-f",	     "lavfi",
		"-i",	     "testsrc2=size=320x180:rate=25:duration=3",
		"-c:v",	     "mpeg4"
	};
	g_autoptr(GPtrArray) argv = g_ptr_array_new();

	g_ptr_array_add(argv, ffmpeg);
	for (gsize i = 0; i < G_N_ELEMENTS(options); i++)
		g_ptr_array_add(argv, (gpointer)options[i]);
	g_ptr_array_add(argv, clip);
	g_ptr_array_add(argv, NULL);
	gint status = 0;

	g_assert_true(g_spawn_sync(NULL, (char **)argv->pdata, NULL,
				   G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL,
				   &status, NULL));
	g_assert_true(g_spawn_check_wait_status(status, NULL));
	g_setenv("SDL_AUDIODRIVER", "dummy", TRUE);
	g_setenv("LINE_VIDEO_AO", "null", TRUE);
	g_setenv("LINE_VIDEO_HWDEC", "0", TRUE);
	start_fixture();
	json_object_put(ui.history);
	ui.history = json_object_new_array();
	json_object_array_add(ui.history, message("4", "video"));
	ui_draw();
	open_row("4");
	g_assert_cmpuint(video_tag, !=, 0);

	/* The worker passes a read-only descriptor to the whole clip. */
	Json *params = message("4", "video");
	Json *result = json_object_new_object();
	int fd = open(clip, O_RDONLY | O_CLOEXEC);

	g_assert_cmpint(fd, >=, 0);
	json_object_object_add(params, "chat",
			       json_object_new_string(ui.selected));
	json_object_object_add(result, "fd", json_object_new_int(fd));
	ui_media_reply("openVideo", params, video_tag, result, NULL);
	json_object_put(result);
	json_object_put(params);
	g_assert_cmpint(ui_media_layer(), !=, 0);

	/* Software decoding reaches the Cairo canvas: no black viewport. */
	pump(4000, picture_shown);
	if (!ui_gpu_active())
		g_assert_true(picture_shown());
	key(SDLK_SPACE);
	pump(100, NULL);
	key(SDLK_ESCAPE);
	g_assert_cmpint(ui_media_layer(), ==, 0);
	stop_fixture();
	g_assert_cmpint(g_remove(clip), ==, 0);
	g_assert_cmpint(g_rmdir(dir), ==, 0);
}
#endif

static void sticker_sound_policy(void)
{
	if (!g_test_subprocess()) {
		g_test_trap_subprocess(NULL, 5 * G_USEC_PER_SEC, 0);
		g_test_trap_assert_passed();
		return;
	}
	static const char player_script[] =
		"#!/bin/sh\n"
		"[ -r /proc/self/fd/3 ] || exit 1\n"
		"printf '%s\\n' \"$@\" > \"$AVERNELLA_TEST_PLAYER_LOG\"\n"
		": > \"$AVERNELLA_TEST_PLAYER_LOG.done\"\n";
	g_autofree char *dir = g_dir_make_tmp("avernella-player-XXXXXX", NULL);

	g_assert_nonnull(dir);
	g_autofree char *player = g_build_filename(dir, "ffplay", NULL);
	g_autofree char *log = g_build_filename(dir, "args", NULL);
	g_autofree char *done = g_strconcat(log, ".done", NULL);
	g_autofree char *args = NULL;
	int fd = memfd_create("audio-fixture", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	Json *lease = json_object_new_object();

	g_assert_true(g_file_set_contents(player, player_script, -1, NULL));
	g_assert_cmpint(g_chmod(player, 0700), ==, 0);
	g_assert_true(g_setenv("PATH", dir, TRUE));
	g_assert_true(g_setenv("AVERNELLA_TEST_PLAYER_LOG", log, TRUE));
	g_assert_cmpint(fd, >=, 0);
	g_assert_cmpint(write(fd, "fixture", 7), ==, 7);
	g_assert_cmpint(fcntl(fd, F_ADD_SEALS,
			      F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK),
			==, 0);
	json_object_object_add(lease, "fd", json_object_new_int(fd));
	ui_media_reply("stickerSound", NULL, 0, lease, NULL);
	json_object_put(lease);
	while (!g_file_test(done, G_FILE_TEST_IS_REGULAR))
		g_usleep(1000);
	g_assert_true(g_file_get_contents(log, &args, NULL, NULL));
	g_assert_nonnull(strstr(args, "-protocol_whitelist\nfile\n"));
	g_assert_nonnull(strstr(args, "-format_whitelist\nmov\n-f\nmov\n"));
	g_assert_nonnull(
		strstr(args, "-enable_drefs\n0\n-use_absolute_path\n0\n"));
	g_assert_nonnull(strstr(args, "-i\n/proc/self/fd/3\n"));
	ui_media_shutdown();
	g_assert_cmpint(g_remove(done), ==, 0);
	g_assert_cmpint(g_remove(log), ==, 0);
	g_assert_cmpint(g_remove(player), ==, 0);
	g_assert_cmpint(g_rmdir(dir), ==, 0);
}

int main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/image-overlay/interaction", viewer);
#if LINE_MEDIA_PLAYER
	g_test_add_func("/image-overlay/video-player", video_player);
#endif
	g_test_add_func("/image-overlay/sticker-sound-policy",
			sticker_sound_policy);
	return g_test_run();
}
