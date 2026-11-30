/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <glib.h>

/*
 * Google Sans, bundled in data/fonts, comes first. The rest are system
 * fallbacks for scripts it lacks (CJK, Hangul, emoji, symbols) and for
 * an install without the bundled file.
 */
#define UI_FONT_FAMILY \
	"Google Sans, Inter, Noto Sans, Noto Sans Thai, sans-serif"

/*
 * Registers the bundled font with fontconfig. Call it once, before the first
 * Pango layout. Returns FALSE when the file is missing; text then uses the
 * system fonts.
 */
gboolean ui_font_init(void);
