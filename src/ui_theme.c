// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui_theme.h"
#include "ui_lang.h"
#include <errno.h>
#include <glib/gstdio.h>
#include <math.h>
#include <string.h>

static gboolean line_layout;
static int sidebar_width;
static int custom_accent = -1, custom_background = -1;
enum ui_palette ui_palette;

static const struct ui_surface_colors default_surface = {
	.rail = UI_DEFAULT_RAIL,
	.sidebar = UI_DEFAULT_SIDEBAR,
	.bg = UI_DEFAULT_BG,
	.panel = UI_DEFAULT_PANEL,
	.dialog = UI_DEFAULT_DIALOG,
	.input = UI_DEFAULT_INPUT,
	.raised = UI_DEFAULT_RAISED,
	.line = UI_DEFAULT_LINE,
	.hover = UI_DEFAULT_HOVER,
	.heading = UI_DEFAULT_HEADING,
	.body = UI_DEFAULT_BODY,
	.muted = UI_DEFAULT_MUTED,
	.subtle = UI_DEFAULT_SUBTLE,
};

struct ui_surface_colors ui_surface = default_surface;

const struct ui_palette_colors ui_palettes[UI_PALETTE_COUNT] = {
	[UI_PALETTE_PINK] = { 0xff5ba9, 0xff8fc2, 0x210d1a, 0x492338,
			      0x783951 },
	[UI_PALETTE_BLUE] = { 0x79aeff, 0xa4c8ff, 0x101d37, 0x25365a,
			      0x36588a },
	[UI_PALETTE_MINT] = { 0x55dbad, 0x8aebc8, 0x08271e, 0x23463c,
			      0x336753 },
	[UI_PALETTE_AMBER] = { 0xf4b962, 0xffd299, 0x301b09, 0x483720,
			       0x745535 },
};

static const char *const palette_names[] = { "pink", "blue", "mint", "amber" };

struct ui_palette_colors ui_accent = { 0xff5ba9, 0xff8fc2, 0x210d1a, 0x492338,
				       0x783951 };

/* Readability floors, as WCAG 2 contrast ratios. */
#define TEXT_CONTRAST 4.5
#define ACCENT_CONTRAST 3.0

static const char *const bad_hex =
	N_("Enter a color as #RRGGBB, for example #FF5BA9.");
static const char *const too_light =
	N_("This background is too light for the text. Pick a darker color.");
static const char *const hidden_accent =
	N_("The accent color is too hard to see on this background.");

static guint channel(guint rgb, int shift)
{
	return (rgb >> shift) & 0xff;
}

static guint mix(guint a, guint b, double t)
{
	guint out = 0;

	for (int shift = 16; shift >= 0; shift -= 8) {
		double v = channel(a, shift) +
			   ((double)channel(b, shift) - channel(a, shift)) * t;

		out |= (guint)CLAMP(lround(v), 0, 255) << shift;
	}
	return out;
}

static double linear(guint c)
{
	double v = c / 255.;

	return v <= .04045 ? v / 12.92 : pow((v + .055) / 1.055, 2.4);
}

static double luminance(guint rgb)
{
	return .2126 * linear(channel(rgb, 16)) +
	       .7152 * linear(channel(rgb, 8)) +
	       .0722 * linear(channel(rgb, 0));
}

double ui_theme_contrast(guint a, guint b)
{
	double la = luminance(a), lb = luminance(b);

	return (MAX(la, lb) + .05) / (MIN(la, lb) + .05);
}

struct hsl {
	double h, s, l;
};

static struct hsl to_hsl(guint rgb)
{
	double r = channel(rgb, 16) / 255., g = channel(rgb, 8) / 255.,
	       b = channel(rgb, 0) / 255.;
	double hi = MAX(r, MAX(g, b)), lo = MIN(r, MIN(g, b)), d = hi - lo;
	struct hsl c = { 0., 0., (hi + lo) / 2. };

	if (d <= 0.)
		return c;
	c.s = d / (1. - fabs(2. * c.l - 1.));
	if (hi == r)
		c.h = fmod((g - b) / d + 6., 6.);
	else if (hi == g)
		c.h = (b - r) / d + 2.;
	else
		c.h = (r - g) / d + 4.;
	return c;
}

static guint from_hsl(struct hsl c)
{
	double l = CLAMP(c.l, 0., 1.), s = CLAMP(c.s, 0., 1.);
	double chroma = (1. - fabs(2. * l - 1.)) * s;
	double x = chroma * (1. - fabs(fmod(c.h, 2.) - 1.)),
	       m = l - chroma / 2.;
	double r = 0., g = 0., b = 0.;

	switch ((int)c.h % 6) {
	case 0:
		r = chroma, g = x;
		break;
	case 1:
		r = x, g = chroma;
		break;
	case 2:
		g = chroma, b = x;
		break;
	case 3:
		g = x, b = chroma;
		break;
	case 4:
		r = x, b = chroma;
		break;
	default:
		r = chroma, b = x;
		break;
	}
	return (guint)lround((r + m) * 255.) << 16 |
	       (guint)lround((g + m) * 255.) << 8 |
	       (guint)lround((b + m) * 255.);
}

static guint shade(struct hsl base, double s, double l)
{
	return from_hsl((struct hsl){ base.h, s, l });
}

/*
 * The built-in plum ramp, measured as HSL lightness steps from its base:
 * darker surfaces scale the lightness so a black background stays ordered,
 * lighter ones add to it. Text keeps fixed light levels in the background's
 * hue, so every derived set reads like the default one.
 */
static struct ui_surface_colors derive_surface(guint bg)
{
	struct hsl c = to_hsl(bg);
	double s = c.s, l = c.l;

	if (bg == UI_DEFAULT_BG)
		return default_surface;
	return (struct ui_surface_colors){
		.rail = shade(c, s, l * .655),
		.sidebar = shade(c, s, l * .878),
		.bg = bg,
		.panel = shade(c, s, l + .028),
		.dialog = shade(c, s, l + .047),
		.input = shade(c, s, l + .063),
		.raised = shade(c, s, l + .086),
		.line = shade(c, s, l + .126),
		.hover = shade(c, s, l + .071),
		.heading = shade(c, MIN(1., s * 4.), .975),
		.body = shade(c, MIN(.4, s * 1.1), .89),
		.muted = shade(c, MIN(.35, s * .85), .71),
		.subtle = shade(c, MIN(.35, s * .85), .63),
	};
}

static gboolean readable_surface(const struct ui_surface_colors *c)
{
	return ui_theme_contrast(c->muted, c->bg) >= TEXT_CONTRAST &&
	       ui_theme_contrast(c->muted, c->raised) >= TEXT_CONTRAST - 1. &&
	       ui_theme_contrast(c->body, c->raised) >= TEXT_CONTRAST;
}

/* Mix the accent into the background no further than headings allow. */
static guint tint(guint bg, guint accent, guint heading, double t)
{
	guint c = mix(bg, accent, t);

	while (t > .05 && ui_theme_contrast(heading, c) < TEXT_CONTRAST)
		c = mix(bg, accent, t -= .03);
	return c;
}

static void apply(void)
{
	guint bg = custom_background >= 0 ? (guint)custom_background :
					    UI_DEFAULT_BG;

	ui_surface = derive_surface(bg);
	ui_accent = ui_palettes[ui_palette];
	if (custom_accent >= 0) {
		guint a = custom_accent, dark = mix(a, 0, .87);

		ui_accent.accent = a;
		ui_accent.hover = mix(a, 0xffffff, .3);
		ui_accent.ink = ui_theme_contrast(dark, a) >=
						ui_theme_contrast(0xffffff, a) ?
					dark :
					0xffffff;
	}
	if (custom_accent >= 0 || custom_background >= 0) {
		ui_accent.selected =
			tint(bg, ui_accent.accent, ui_surface.heading, .21);
		ui_accent.selection =
			tint(bg, ui_accent.accent, ui_surface.heading, .42);
	}
}

gboolean ui_theme_parse_hex(const char *text, guint *rgb, GError **error)
{
	gsize len = text ? strnlen(text, 32) : 0;
	gsize start = 0, end = len, digits;
	guint value = 0;

	while (start < end && g_ascii_isspace(text[start]))
		start++;
	while (end > start && g_ascii_isspace(text[end - 1]))
		end--;
	if (start < end && text[start] == '#')
		start++;
	digits = end - start;
	if (len >= 32 || (digits != 3 && digits != 6))
		goto bad;
	for (gsize i = start; i < end; i++) {
		int v = g_ascii_xdigit_value(text[i]);

		if (v < 0)
			goto bad;
		/* #RGB repeats each digit: #f5a is #ff55aa. */
		value = digits == 3 ? value << 8 | (guint)v << 4 | (guint)v :
				      value << 4 | (guint)v;
	}
	*rgb = value;
	return TRUE;
bad:
	g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, bad_hex);
	return FALSE;
}

void ui_theme_format_hex(guint rgb, char out[8])
{
	g_snprintf(out, 8, "#%06X", rgb & 0xffffff);
}

int ui_theme_custom_accent(void)
{
	return custom_accent;
}

int ui_theme_custom_background(void)
{
	return custom_background;
}

static gboolean accent_visible(guint accent, int background)
{
	guint bg = background >= 0 ? (guint)background : UI_DEFAULT_BG;

	return ui_theme_contrast(accent, bg) >= ACCENT_CONTRAST;
}

gboolean ui_theme_background_readable(guint rgb)
{
	struct ui_surface_colors c = derive_surface(rgb & 0xffffff);

	return readable_surface(&c);
}

guint ui_theme_readable_background(guint rgb)
{
	/* Black always reads, so this ends by t = 1 at the latest. */
	for (int i = 0; i < 50; i++) {
		guint c = mix(rgb & 0xffffff, 0, i * .02);

		if (ui_theme_background_readable(c))
			return c;
	}
	return 0;
}

guint ui_theme_visible_accent(guint rgb)
{
	for (int i = 0; i < 50; i++) {
		guint c = mix(rgb & 0xffffff, 0xffffff, i * .02);

		if (accent_visible(c, custom_background))
			return c;
	}
	return 0xffffff;
}

void ui_theme_preview(int accent, int background)
{
	custom_accent = accent < 0 ? -1 : accent & 0xffffff;
	custom_background = background < 0 ? -1 : background & 0xffffff;
	apply();
}

static int load_color(const char *name)
{
	g_autofree char *path = g_build_filename(g_get_user_config_dir(),
						 "avernella", name, NULL);
	g_autofree char *text = NULL;
	gsize len = 0;
	guint rgb;

	if (!g_file_get_contents(path, &text, &len, NULL) || len > 16 ||
	    memchr(text, 0, len) || !ui_theme_parse_hex(text, &rgb, NULL))
		return -1;
	return (int)rgb;
}

static char *theme_path(const char *name)
{
	return g_build_filename(g_get_user_config_dir(), "avernella", name,
				NULL);
}

void ui_theme_init(void)
{
	g_autofree char *path = theme_path("layout");
	g_autofree char *accent = theme_path("accent");
	g_autofree char *sidebar = theme_path("sidebar-width");
	g_autofree char *name = NULL;
	gsize len = 0;

	/* LINE is the default; only an explicit choice keeps Avernella. */
	line_layout = !(g_file_get_contents(path, &name, &len, NULL) &&
			len == sizeof("avernella\n") - 1 &&
			!memcmp(name, "avernella\n", len));
	sidebar_width = 0;
	g_clear_pointer(&name, g_free);
	if (g_file_get_contents(sidebar, &name, &len, NULL) && len &&
	    len <= sizeof("480\n") - 1 && !memchr(name, 0, len)) {
		guint64 width;

		if (g_ascii_string_to_unsigned(g_strchomp(name), 10,
					       UI_SIDEBAR_MIN, UI_SIDEBAR_MAX,
					       &width, NULL))
			sidebar_width = width;
	}
	ui_palette = UI_PALETTE_PINK;
	g_clear_pointer(&name, g_free);
	if (g_file_get_contents(accent, &name, &len, NULL))
		for (guint i = 0; i < G_N_ELEMENTS(palette_names); i++)
			if (len == strlen(palette_names[i]) &&
			    !strcmp(name, palette_names[i]))
				ui_palette = i;
	/* Colors that no longer read well are ignored, never applied. */
	custom_background = load_color("background-color");
	if (custom_background >= 0) {
		struct ui_surface_colors c = derive_surface(custom_background);

		if (!readable_surface(&c))
			custom_background = -1;
	}
	custom_accent = load_color("accent-color");
	if (custom_accent >= 0 &&
	    !accent_visible(custom_accent, custom_background))
		custom_accent = -1;
	apply();
}

gboolean ui_theme_is_line(void)
{
	return line_layout;
}

static gboolean save(const char *name, const char *value, GError **error)
{
	g_autofree char *path = theme_path(name);
	g_autofree char *dir = g_path_get_dirname(path);

	if (g_mkdir_with_parents(dir, 0700) < 0) {
		int err = errno;

		g_set_error(
			error, G_FILE_ERROR, g_file_error_from_errno(err),
			"Cannot create the appearance settings directory: %s",
			g_strerror(err));
		return FALSE;
	}
	return g_file_set_contents_full(
		path, value, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, error);
}

gboolean ui_theme_toggle(GError **error)
{
	if (!save("layout", line_layout ? "avernella\n" : "line\n", error))
		return FALSE;
	line_layout = !line_layout;
	return TRUE;
}

static gboolean forget(const char *name, GError **error)
{
	g_autofree char *path = theme_path(name);

	if (g_unlink(path) < 0 && errno != ENOENT) {
		int err = errno;

		g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(err),
			    "Cannot remove the saved color: %s",
			    g_strerror(err));
		return FALSE;
	}
	return TRUE;
}

static gboolean save_color(const char *name, int rgb, GError **error)
{
	char value[9];

	if (rgb < 0)
		return forget(name, error);
	ui_theme_format_hex(rgb, value);
	value[7] = '\n';
	value[8] = 0;
	return save(name, value, error);
}

gboolean ui_theme_set_palette(enum ui_palette palette, GError **error)
{
	g_return_val_if_fail((guint)palette < UI_PALETTE_COUNT, FALSE);
	if (!save("accent", palette_names[palette], error))
		return FALSE;
	ui_palette = palette;
	if (custom_accent >= 0) {
		if (!forget("accent-color", error)) {
			apply();
			return FALSE;
		}
		custom_accent = -1;
	}
	apply();
	return TRUE;
}

gboolean ui_theme_set_custom_accent(const char *hex, GError **error)
{
	guint rgb = 0;

	if (hex && !ui_theme_parse_hex(hex, &rgb, error))
		return FALSE;
	if (hex && !accent_visible(rgb, custom_background)) {
		g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
				    hidden_accent);
		return FALSE;
	}
	if (!save_color("accent-color", hex ? (int)rgb : -1, error))
		return FALSE;
	custom_accent = hex ? (int)rgb : -1;
	apply();
	return TRUE;
}

gboolean ui_theme_set_custom_background(const char *hex, GError **error)
{
	guint rgb = UI_DEFAULT_BG;

	if (hex && !ui_theme_parse_hex(hex, &rgb, error))
		return FALSE;
	struct ui_surface_colors c = derive_surface(rgb);

	if (!readable_surface(&c)) {
		g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
				    too_light);
		return FALSE;
	}
	if (!accent_visible(UI_ACCENT, hex ? (int)rgb : -1)) {
		g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
				    hidden_accent);
		return FALSE;
	}
	if (!save_color("background-color", hex ? (int)rgb : -1, error))
		return FALSE;
	custom_background = hex ? (int)rgb : -1;
	apply();
	return TRUE;
}

int ui_theme_sidebar_width(void)
{
	return sidebar_width;
}

gboolean ui_theme_save_sidebar_width(int width, GError **error)
{
	char value[16];

	g_return_val_if_fail(width >= UI_SIDEBAR_MIN && width <= UI_SIDEBAR_MAX,
			     FALSE);
	if (width == sidebar_width)
		return TRUE;
	g_snprintf(value, sizeof(value), "%d\n", width);
	if (!save("sidebar-width", value, error))
		return FALSE;
	sidebar_width = width;
	return TRUE;
}
