// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui_font.h"
#include <fontconfig/fontconfig.h>

#define UI_FONT_FILE "GoogleSans.ttf"

/*
 * data/fonts beside avernella in a build tree, or PREFIX/share/avernella/fonts
 * beside PREFIX/bin/avernella once installed (also /app in the Flatpak).
 */
static char *find_font(void)
{
	static const char *const folders[] = { "data/fonts",
					       "../share/avernella/fonts" };
	g_autofree char *exe = g_file_read_link("/proc/self/exe", NULL);

	if (!exe)
		return NULL;
	g_autofree char *dir = g_path_get_dirname(exe);

	for (size_t i = 0; i < G_N_ELEMENTS(folders); i++) {
		char *path =
			g_build_filename(dir, folders[i], UI_FONT_FILE, NULL);

		if (g_file_test(path, G_FILE_TEST_IS_REGULAR))
			return path;
		g_free(path);
	}
	return NULL;
}

gboolean ui_font_init(void)
{
	static gsize once;
	static gboolean added;

	if (g_once_init_enter(&once)) {
		g_autofree char *path = find_font();

		/*
		 * The current configuration is the one Pango's default font map
		 * loads, so the font is found by family name like any other.
		 */
		added = path && FcInit() &&
			FcConfigAppFontAddFile(NULL, (const FcChar8 *)path);
		if (!added)
			g_printerr("Font: %s not found; using system fonts.\n",
				   UI_FONT_FILE);
		g_once_init_leave(&once, 1);
	}
	return added;
}
