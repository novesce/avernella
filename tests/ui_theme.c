// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui_theme.h"
#include <glib/gstdio.h>

static void preference(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree char *contents = NULL;
	g_autofree char *dir =
		g_build_filename(g_get_user_config_dir(), "avernella", NULL);
	g_autofree char *path = g_build_filename(dir, "layout", NULL);

	/* LINE is the default until someone picks Avernella. */
	ui_theme_init();
	g_assert_true(ui_theme_is_line());
	g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
	g_assert_true(ui_theme_toggle(&error));
	g_assert_no_error(error);
	g_assert_false(ui_theme_is_line());

	g_assert_true(g_file_get_contents(path, &contents, NULL, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(contents, ==, "avernella\n");
	ui_theme_init();
	g_assert_false(ui_theme_is_line());
	g_assert_true(ui_theme_toggle(&error));
	g_assert_no_error(error);
	g_clear_pointer(&contents, g_free);
	g_assert_true(g_file_get_contents(path, &contents, NULL, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(contents, ==, "line\n");
	ui_theme_init();
	g_assert_true(ui_theme_is_line());

	g_assert_true(g_file_set_contents(path, "unknown\n", -1, &error));
	g_assert_no_error(error);
	ui_theme_init();
	g_assert_true(ui_theme_is_line());

	g_assert_cmpint(g_unlink(path), ==, 0);
	g_assert_cmpint(g_mkdir(path, 0700), ==, 0);
	g_assert_false(ui_theme_toggle(&error));
	g_assert_nonnull(error);
	g_assert_true(ui_theme_is_line());
}

static void palette_preference(void)
{
	g_autoptr(GError) error = NULL;

	ui_theme_init();
	g_assert_cmpuint(UI_ACCENT, ==, 0xff5ba9);
	g_assert_true(ui_theme_set_palette(UI_PALETTE_MINT, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(UI_ACCENT, ==, 0x55dbad);
	ui_theme_init();
	g_assert_cmpuint(ui_palette, ==, UI_PALETTE_MINT);
	g_assert_true(ui_theme_toggle(&error));
	ui_theme_init();
	g_assert_false(ui_theme_is_line());
	g_assert_cmpuint(UI_ACCENT, ==, 0x55dbad);
}

static void sidebar_preference(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree char *path = g_build_filename(
		g_get_user_config_dir(), "avernella", "sidebar-width", NULL);

	ui_theme_init();
	g_assert_cmpint(ui_theme_sidebar_width(), ==, 0);
	g_assert_true(ui_theme_save_sidebar_width(316, &error));
	g_assert_no_error(error);
	ui_theme_init();
	g_assert_cmpint(ui_theme_sidebar_width(), ==, 316);

	g_assert_true(g_file_set_contents(path, "2147483647", -1, &error));
	g_assert_no_error(error);
	ui_theme_init();
	g_assert_cmpint(ui_theme_sidebar_width(), ==, 0);
}

static void hex_parsing(void)
{
	static const struct {
		const char *text;
		guint rgb;
	} good[] = {
		{ "#FF5BA9", 0xff5ba9 },     { "ff5ba9", 0xff5ba9 },
		{ "#f5a", 0xff55aa },	     { "0aF", 0x00aaff },
		{ "  #102030\n", 0x102030 }, { "#000000", 0x000000 },
	};
	static const char *const bad[] = {
		"",	      "#",	  "#12",      "#1234",
		"#12345",     "#1234567", "##123456", "#12 456",
		"#GG0000",    "0x123456", "#-12345",  "#+12345",
		"rgb(1,2,3)", "#123456#", " ",	      "#ff5ba9ff",
	};
	g_autoptr(GError) error = NULL;
	char text[8];
	guint rgb = 0xdeadbe;

	for (guint i = 0; i < G_N_ELEMENTS(good); i++) {
		g_assert_true(ui_theme_parse_hex(good[i].text, &rgb, &error));
		g_assert_no_error(error);
		g_assert_cmphex(rgb, ==, good[i].rgb);
	}
	for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
		rgb = 0xdeadbe;
		g_assert_false(ui_theme_parse_hex(bad[i], &rgb, &error));
		g_assert_error(error, G_FILE_ERROR, G_FILE_ERROR_INVAL);
		g_assert_cmpstr(
			error->message, ==,
			"Enter a color as #RRGGBB, for example #FF5BA9.");
		g_assert_cmphex(rgb, ==, 0xdeadbe);
		g_clear_error(&error);
	}
	g_assert_false(ui_theme_parse_hex(NULL, &rgb, NULL));
	/* A string longer than any color is refused before it is read. */
	g_autofree char *long_text = g_strnfill(4096, ' ');

	long_text[100] = 'f';
	g_assert_false(ui_theme_parse_hex(long_text, &rgb, NULL));
	ui_theme_format_hex(0x0a0b0c, text);
	g_assert_cmpstr(text, ==, "#0A0B0C");
}

static void custom_colors(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree char *dir =
		g_build_filename(g_get_user_config_dir(), "avernella", NULL);
	g_autofree char *accent = g_build_filename(dir, "accent-color", NULL);
	g_autofree char *background =
		g_build_filename(dir, "background-color", NULL);
	g_autofree char *contents = NULL;

	/* Without custom colors the built-in plum surfaces stay exact. */
	ui_theme_init();
	g_assert_cmpint(ui_theme_custom(UI_COLOR_ACCENT), ==, -1);
	g_assert_cmpint(ui_theme_custom(UI_COLOR_BACKGROUND), ==, -1);
	g_assert_cmphex(UI_BG, ==, UI_DEFAULT_BG);
	g_assert_cmphex(UI_PANEL, ==, UI_DEFAULT_PANEL);
	g_assert_cmphex(UI_MUTED, ==, UI_DEFAULT_MUTED);
	g_assert_cmphex(UI_SELECTED, ==, ui_palettes[UI_PALETTE_PINK].selected);

	g_assert_true(ui_theme_set_custom(UI_COLOR_ACCENT, "#3DDC84", &error));
	g_assert_no_error(error);
	g_assert_cmphex(UI_ACCENT, ==, 0x3ddc84);
	g_assert_true(g_file_get_contents(accent, &contents, NULL, &error));
	g_assert_cmpstr(contents, ==, "#3DDC84\n");
	/* Text on the accent and the hover are derived from it. */
	g_assert_cmpfloat(ui_theme_contrast(UI_ON_ACCENT, UI_ACCENT), >=, 4.5);
	g_assert_cmphex(UI_ACCENT_HOVER, !=, UI_ACCENT);

	g_assert_true(
		ui_theme_set_custom(UI_COLOR_BACKGROUND, "102030", &error));
	g_assert_no_error(error);
	g_assert_cmphex(UI_BG, ==, 0x102030);
	/* The ramp keeps its order from the rail up to the dividers. */
	g_assert_cmpuint(UI_RAIL, !=, UI_BG);
	g_assert_cmpfloat(ui_theme_contrast(UI_MUTED, UI_BG), >=, 4.5);
	g_assert_cmpfloat(ui_theme_contrast(UI_BODY, UI_RAISED), >=, 4.5);
	g_assert_cmpfloat(ui_theme_contrast(UI_HEADING, UI_SELECTED), >=, 4.5);
	g_assert_cmpfloat(ui_theme_contrast(UI_HEADING, UI_TEXT_SELECTION), >=,
			  4.5);

	/* Both colors load back after a restart. */
	ui_surface = (struct ui_surface_colors){ 0 };
	ui_theme_init();
	g_assert_cmpint(ui_theme_custom(UI_COLOR_ACCENT), ==, 0x3ddc84);
	g_assert_cmpint(ui_theme_custom(UI_COLOR_BACKGROUND), ==, 0x102030);
	g_assert_cmphex(UI_ACCENT, ==, 0x3ddc84);
	g_assert_cmphex(UI_BG, ==, 0x102030);

	/* Invalid or unreadable colors are refused and change nothing. */
	g_assert_false(ui_theme_set_custom(UI_COLOR_ACCENT, "#12345G", &error));
	g_assert_error(error, G_FILE_ERROR, G_FILE_ERROR_INVAL);
	g_clear_error(&error);
	g_assert_false(
		ui_theme_set_custom(UI_COLOR_BACKGROUND, "#F0F0F0", &error));
	g_assert_cmpstr(
		error->message, ==,
		"This background is too light for the text. Pick a darker color.");
	g_clear_error(&error);
	g_assert_false(ui_theme_set_custom(UI_COLOR_ACCENT, "#1A2A3A", &error));
	g_assert_cmpstr(
		error->message, ==,
		"The accent color is too hard to see on this background.");
	g_clear_error(&error);
	g_assert_cmphex(UI_ACCENT, ==, 0x3ddc84);
	g_assert_cmphex(UI_BG, ==, 0x102030);
	g_clear_pointer(&contents, g_free);
	g_assert_true(g_file_get_contents(accent, &contents, NULL, &error));
	g_assert_cmpstr(contents, ==, "#3DDC84\n");

	/* Every preset stays visible on the lightest accepted background. */
	g_assert_true(
		ui_theme_set_custom(UI_COLOR_BACKGROUND, "#404040", &error));
	g_assert_no_error(error);
	for (guint i = 0; i < UI_PALETTE_COUNT; i++)
		g_assert_cmpfloat(ui_theme_contrast(ui_palettes[i].accent,
						    UI_BG),
				  >=, 3.);

	/* Picking a preset drops the custom accent; reset drops the rest. */
	g_assert_true(ui_theme_set_palette(UI_PALETTE_BLUE, &error));
	g_assert_no_error(error);
	g_assert_cmpint(ui_theme_custom(UI_COLOR_ACCENT), ==, -1);
	g_assert_cmphex(UI_ACCENT, ==, ui_palettes[UI_PALETTE_BLUE].accent);
	g_assert_false(g_file_test(accent, G_FILE_TEST_EXISTS));
	g_assert_true(ui_theme_set_custom(UI_COLOR_BACKGROUND, NULL, &error));
	g_assert_no_error(error);
	g_assert_false(g_file_test(background, G_FILE_TEST_EXISTS));
	g_assert_cmphex(UI_BG, ==, UI_DEFAULT_BG);
	g_assert_cmphex(UI_SELECTED, ==, ui_palettes[UI_PALETTE_BLUE].selected);
	g_assert_true(ui_theme_set_custom(UI_COLOR_ACCENT, NULL, &error));
	g_assert_no_error(error);

	/* Garbage in the files is ignored, never applied. */
	static const char *const junk[] = { "#zzzzzz\n", "#12345", "",
					    "#ffffff", "#102030 #ffffff" };

	for (guint i = 0; i < G_N_ELEMENTS(junk); i++) {
		g_assert_true(
			g_file_set_contents(background, junk[i], -1, &error));
		g_assert_true(g_file_set_contents(accent, junk[i], -1, &error));
		ui_theme_init();
		g_assert_cmpint(ui_theme_custom(UI_COLOR_BACKGROUND), ==, -1);
		g_assert_cmphex(UI_BG, ==, UI_DEFAULT_BG);
		if (i != 3)
			g_assert_cmpint(ui_theme_custom(UI_COLOR_ACCENT), ==,
					-1);
	}
	/* A NUL inside the file is refused too. */
	static const char nul[] = { '#', 'f', 'f', 0, 'f', 'f', 'f', '\n' };

	g_assert_true(g_file_set_contents(accent, nul, sizeof(nul), &error));
	ui_theme_init();
	g_assert_cmpint(ui_theme_custom(UI_COLOR_ACCENT), ==, -1);
}

static void picker_helpers(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree char *accent = g_build_filename(
		g_get_user_config_dir(), "avernella", "accent-color", NULL);
	static const guint picks[] = { 0xffffff, 0xff8800, 0x80c0ff,
				       0x404040, 0x7f7f7f, 0x00ff00 };

	ui_theme_init();
	/* A picked background is only ever darkened, keeping its hue. */
	for (guint i = 0; i < G_N_ELEMENTS(picks); i++) {
		guint c = ui_theme_adjust(UI_COLOR_BACKGROUND, picks[i]);

		g_assert_true(ui_theme_readable(UI_COLOR_BACKGROUND, c));
		g_assert_cmpuint(c >> 16, <=, picks[i] >> 16);
		g_assert_cmpuint(c & 0xff, <=, picks[i] & 0xff);
	}
	g_assert_cmphex(ui_theme_adjust(UI_COLOR_BACKGROUND, 0x102030), ==,
			0x102030);
	g_assert_false(ui_theme_readable(UI_COLOR_BACKGROUND, 0xffffff));
	g_assert_true(ui_theme_readable(UI_COLOR_BACKGROUND, 0x000000));

	/* A picked accent is lightened until it shows on the background. */
	g_assert_cmphex(ui_theme_adjust(UI_COLOR_ACCENT, 0xff5ba9), ==,
			0xff5ba9);
	for (guint c = 0; c <= 0xffffff; c += 0x0f0f0f)
		g_assert_cmpfloat(
			ui_theme_contrast(ui_theme_adjust(UI_COLOR_ACCENT, c),
					  UI_BG),
			>=, 3.);

	/* A preview applies at once but saves nothing. */
	ui_theme_preview(UI_COLOR_ACCENT, 0x22c55e);
	ui_theme_preview(UI_COLOR_BACKGROUND, 0x000000);
	g_assert_cmphex(UI_ACCENT, ==, 0x22c55e);
	g_assert_cmphex(UI_BG, ==, 0x000000);
	g_assert_false(g_file_test(accent, G_FILE_TEST_EXISTS));
	ui_theme_init();
	g_assert_cmphex(UI_ACCENT, ==, ui_palettes[UI_PALETTE_PINK].accent);
	g_assert_cmphex(UI_BG, ==, UI_DEFAULT_BG);
	g_assert_true(ui_theme_set_custom(UI_COLOR_ACCENT, "#22C55E", &error));
	g_assert_no_error(error);
}

static void bubble_colors(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree char *sent = g_build_filename(g_get_user_config_dir(),
						 "avernella",
						 "sent-bubble-color", NULL);
	static const guint fills[] = { 0xffffff, 0x000000, 0x777777, 0x06c755,
				       0xffff00, 0x0000ff, 0x808080 };

	/* By default bubbles follow the accent and the raised surface. */
	ui_theme_init();
	g_assert_cmphex(UI_BUBBLE_OUT, ==, UI_ACCENT);
	g_assert_cmphex(UI_BUBBLE_OUT_INK, ==, UI_ON_ACCENT);
	g_assert_cmphex(UI_BUBBLE_IN, ==, UI_RAISED);
	g_assert_cmphex(UI_BUBBLE_IN_INK, ==, UI_BODY);

	/* Any sent color is accepted; its text picks dark or light. */
	for (guint i = 0; i < G_N_ELEMENTS(fills); i++) {
		char hex[8];

		ui_theme_format_hex(fills[i], hex);
		g_assert_true(ui_theme_set_custom(UI_COLOR_SENT, hex, &error));
		g_assert_no_error(error);
		g_assert_cmphex(UI_BUBBLE_OUT, ==, fills[i]);
		g_assert_cmpfloat(ui_theme_contrast(UI_BUBBLE_OUT_INK,
						    UI_BUBBLE_OUT),
				  >=, 4.5);
	}
	/* The accent stays as it was. */
	g_assert_cmphex(UI_ACCENT, ==, ui_palettes[UI_PALETTE_PINK].accent);

	/* A received bubble must stay dark enough for its light text. */
	g_assert_false(
		ui_theme_set_custom(UI_COLOR_RECEIVED, "#E0E0E0", &error));
	g_assert_cmpstr(
		error->message, ==,
		"This bubble is too light for the text. Pick a darker color.");
	g_clear_error(&error);
	g_assert_cmphex(UI_BUBBLE_IN, ==, UI_RAISED);
	g_assert_true(
		ui_theme_set_custom(UI_COLOR_RECEIVED, "#1F3A2E", &error));
	g_assert_no_error(error);
	g_assert_cmphex(UI_BUBBLE_IN, ==, 0x1f3a2e);
	for (guint i = 0; i < G_N_ELEMENTS(fills); i++)
		g_assert_true(ui_theme_readable(
			UI_COLOR_RECEIVED,
			ui_theme_adjust(UI_COLOR_RECEIVED, fills[i])));

	/* Both load back after a restart. */
	ui_theme_init();
	g_assert_cmphex(UI_BUBBLE_OUT, ==, 0x808080);
	g_assert_cmphex(UI_BUBBLE_IN, ==, 0x1f3a2e);

	/* A dim accent would hide links in the bubble: it is darkened to match. */
	g_assert_true(
		ui_theme_set_custom(UI_COLOR_RECEIVED, "#3A3A3A", &error));
	g_assert_no_error(error);
	g_assert_true(ui_theme_set_custom(UI_COLOR_ACCENT, "#8A6A00", &error));
	g_assert_no_error(error);
	g_assert_true(ui_theme_readable(UI_COLOR_RECEIVED, UI_BUBBLE_IN));
	ui_theme_init();
	g_assert_cmpint(ui_theme_custom(UI_COLOR_RECEIVED), ==, UI_BUBBLE_IN);

	/* Reset goes back to following the accent. */
	g_assert_true(ui_theme_set_custom(UI_COLOR_SENT, NULL, &error));
	g_assert_no_error(error);
	g_assert_false(g_file_test(sent, G_FILE_TEST_EXISTS));
	g_assert_cmphex(UI_BUBBLE_OUT, ==, UI_ACCENT);
}

int main(int argc, char **argv)
{
	g_test_init(&argc, &argv, G_TEST_OPTION_ISOLATE_DIRS, NULL);
	g_test_add_func("/ui/theme/preference", preference);
	g_test_add_func("/ui/theme/palette", palette_preference);
	g_test_add_func("/ui/theme/sidebar", sidebar_preference);
	g_test_add_func("/ui/theme/hex", hex_parsing);
	g_test_add_func("/ui/theme/custom", custom_colors);
	g_test_add_func("/ui/theme/picker", picker_helpers);
	g_test_add_func("/ui/theme/bubbles", bubble_colors);
	return g_test_run();
}
