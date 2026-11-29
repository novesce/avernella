/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef UI_THEME_H
#define UI_THEME_H

#include <glib.h>

/*
 * Window surfaces, ordered from the rail through raised controls, and the
 * text drawn on them. These are the built-in plum values; a background color
 * chosen in Appearance replaces all of them with a ramp derived from it (see
 * ui_theme.c), so code reads them through the UI_* macros below.
 */
#define UI_DEFAULT_RAIL 0x100c13
#define UI_DEFAULT_SIDEBAR 0x181019
#define UI_DEFAULT_BG 0x19121c
#define UI_DEFAULT_PANEL 0x231725
#define UI_DEFAULT_DIALOG 0x2b1b2b
#define UI_DEFAULT_INPUT 0x2d1e30
#define UI_DEFAULT_RAISED 0x362238
#define UI_DEFAULT_LINE 0x412e40
#define UI_DEFAULT_HOVER 0x322031
#define UI_DEFAULT_HEADING 0xfff5fa
#define UI_DEFAULT_BODY 0xeadce6
#define UI_DEFAULT_MUTED 0xc3a7b9
#define UI_DEFAULT_SUBTLE 0xaf90a5

struct ui_surface_colors {
	guint rail, sidebar, bg, panel, dialog, input, raised, line, hover;
	guint heading, body, muted, subtle;
};

extern struct ui_surface_colors ui_surface;

#define UI_RAIL (ui_surface.rail)
#define UI_SIDEBAR (ui_surface.sidebar)
#define UI_BG (ui_surface.bg)
#define UI_PANEL (ui_surface.panel)
#define UI_DIALOG (ui_surface.dialog)
#define UI_INPUT (ui_surface.input)
#define UI_RAISED (ui_surface.raised)
#define UI_LINE (ui_surface.line)
#define UI_HOVER (ui_surface.hover)

enum ui_palette {
	UI_PALETTE_PINK,
	UI_PALETTE_BLUE,
	UI_PALETTE_MINT,
	UI_PALETTE_AMBER,
	UI_PALETTE_COUNT,
};

struct ui_palette_colors {
	guint accent, hover, ink, selected, selection;
};

extern const struct ui_palette_colors ui_palettes[UI_PALETTE_COUNT];
extern enum ui_palette ui_palette;
/* The accent colors in use: a preset, or derived from a custom accent. */
extern struct ui_palette_colors ui_accent;

#define UI_SELECTED (ui_accent.selected)
#define UI_TEXT_SELECTION (ui_accent.selection)
#define UI_ACCENT (ui_accent.accent)
#define UI_ACCENT_HOVER (ui_accent.hover)
#define UI_ON_ACCENT (ui_accent.ink)

#define UI_HEADING (ui_surface.heading)
#define UI_BODY (ui_surface.body)
#define UI_MUTED (ui_surface.muted)
#define UI_SUBTLE (ui_surface.subtle)

#define UI_DANGER 0xf23f43
#define UI_ONLINE 0x23a55a

/*
 * The LINE layout maps LINE's green onto the Avernella accent: sent bubbles,
 * unread counts and the active tab are hot pink, and the conversation sits on
 * a slightly raised plum so the list and the chat read as separate panes.
 */
#define UI_NAV_RAIL UI_RAIL
#define UI_NAV_INK UI_SUBTLE
#define UI_NAV_ACTIVE UI_ACCENT
#define UI_NAV_HOVER UI_HOVER
#define UI_CHAT_BG UI_PANEL

/*
 * LINE-layout bubbles. Sent bubbles follow the accent and received ones the
 * raised surface, unless custom colors are set (enum ui_color).
 */
struct ui_bubble_colors {
	guint out, out_ink, in, in_ink;
};

extern struct ui_bubble_colors ui_bubble;

#define UI_BUBBLE_OUT (ui_bubble.out)
#define UI_BUBBLE_OUT_INK (ui_bubble.out_ink)
#define UI_BUBBLE_IN (ui_bubble.in)
#define UI_BUBBLE_IN_INK (ui_bubble.in_ink)

enum {
	UI_SIDEBAR_MIN = 196,
	UI_SIDEBAR_MAX = 480,
	UI_CHAT_MIN = 344
};

int ui_theme_sidebar_width(void);
gboolean ui_theme_save_sidebar_width(int width, GError **error);

void ui_theme_init(void);
gboolean ui_theme_is_line(void);
gboolean ui_theme_toggle(GError **error);
/* Picking a preset also drops a custom accent. */
gboolean ui_theme_set_palette(enum ui_palette palette, GError **error);

/* The colors that can be chosen in Appearance. */
enum ui_color {
	UI_COLOR_ACCENT,
	UI_COLOR_BACKGROUND,
	UI_COLOR_SENT,
	UI_COLOR_RECEIVED,
	UI_COLOR_COUNT
};

/*
 * ui_theme_parse_hex() accepts "#RRGGBB", "RRGGBB", "#RGB" or "RGB" with
 * optional surrounding spaces and nothing else.
 *
 * ui_theme_set_custom() checks that text stays readable (see
 * ui_theme_readable()), saves the color and applies it; NULL removes it and
 * goes back to the preset. Error messages are English keys for _().
 */
gboolean ui_theme_parse_hex(const char *text, guint *rgb, GError **error);
void ui_theme_format_hex(guint rgb, char out[8]);
gboolean ui_theme_set_custom(enum ui_color which, const char *hex,
			     GError **error);
/* The saved custom color, or -1 when the preset is in use. */
int ui_theme_custom(enum ui_color which);
/*
 * Whether a color would be accepted against the colors in use: an accent
 * that stands out on the background, a background or received bubble that
 * keeps its light text readable. Any sent bubble color reads, since its
 * text switches between dark and light.
 */
gboolean ui_theme_readable(enum ui_color which, guint rgb);
/*
 * For the color picker: the nearest accepted color, lightening an accent
 * and darkening a background or received bubble, keeping the hue.
 */
guint ui_theme_adjust(enum ui_color which, guint rgb);
/*
 * Shows a color at once without saving it, while a picker is dragged; -1
 * is the preset. Pass a color from ui_theme_adjust(), then save it with
 * ui_theme_set_custom() or put back what ui_theme_custom() said.
 */
void ui_theme_preview(enum ui_color which, int rgb);
/* WCAG 2 contrast ratio between two colors, from 1 to 21. */
double ui_theme_contrast(guint a, guint b);

#endif
