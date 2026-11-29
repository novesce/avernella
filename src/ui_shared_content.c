// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui_shared_content.h"
#include "ui_lang.h"
#include "ui_theme.h"
#include "ui_find.h"
#include "ui_friends.h"
#include "ui_motion.h"
#include <string.h>

enum shared_view {
	ALBUMS,
	NOTES,
	POLLS,
	PHOTOS,
	NOTE_FORM,
	NOTE_EDIT,
	ALBUM_CREATE,
	ALBUM_RENAME,
	DETAIL
};

enum shared_control {
	FIRST_TAB,
	NOTES_TAB,
	POLLS_TAB,
	BODY,
	NEW,
	ALT1,
	ALT2,
	MORE,
	CLOSE,
	N_CONTROLS
};

static struct {
	char *chat, *album, *headline, *next, *notice;
	char *note_id, *note_actor;
	Editor edit;
	Json *rows, *comments;
	PangoLayout *detail;
	int detail_width, detail_scroll, detail_height;
	enum shared_view page, return_page;
	enum shared_control focus;
	guint serial, pending, comment_pending;
	gboolean writing, confirm_delete;
	int index, first;
	Rect panel, tabs[3], body, comment_box, comment_send, extra, alt1, alt2,
		more, back;
} view;

/* Theme colors can change at run time, so these are not enum constants. */
#define PANEL UI_DIALOG
#define INK UI_HEADING
#define MUTED UI_MUTED

#define FOCUS UI_ACCENT

static void set(char **slot, const char *s)
{
	char *copy = g_strdup(s);

	g_free(*slot);
	*slot = copy;
	ui.dirty = TRUE;
}

static gboolean hit(Rect r, int x, int y)
{
	return r.w > 0 && r.h > 0 && x >= r.x && y >= r.y && x < r.x + r.w &&
	       y < r.y + r.h;
}

static gboolean is_form(void)
{
	return view.page == NOTE_FORM || view.page == NOTE_EDIT ||
	       view.page == ALBUM_CREATE || view.page == ALBUM_RENAME;
}

void ui_shared_reset(void)
{
	g_free(view.chat);
	g_free(view.album);
	g_free(view.headline);
	g_free(view.next);
	g_free(view.notice);
	g_free(view.note_id);
	g_free(view.note_actor);
	json_object_put(view.rows);
	json_object_put(view.comments);
	g_clear_object(&view.detail);
	if (view.edit.value)
		g_string_free(view.edit.value, TRUE);
	guint serial = view.serial;

	memset(&view, 0, sizeof(view));
	view.serial = serial;
	ui.dirty = TRUE;
}

gboolean ui_shared_active(void)
{
	return view.chat != NULL;
}

void ui_shared_resume_input(void)
{
	if ((is_form() || view.page == DETAIL) && view.focus == BODY)
		SDL_StartTextInput();
	else
		SDL_StopTextInput();
}

static void focus(enum shared_control f)
{
	view.focus = f;
	set(&ui.composition, "");
	ui_shared_resume_input();
}

static void clear_items(void)
{
	json_object_put(view.rows);
	view.rows = json_object_new_array();
	view.index = view.first = 0;
	view.confirm_delete = FALSE;
	set(&view.next, NULL);
	set(&view.notice, NULL);
	g_clear_object(&view.detail);
}

static int count(void)
{
	return view.rows ? (int)json_object_array_length(view.rows) : 0;
}

static Json *selected(void)
{
	return view.index >= 0 && view.index < count() ?
		       json_object_array_get_idx(view.rows, view.index) :
		       NULL;
}

static guint next_tag(void)
{
	view.serial++;
	if (!view.serial)
		view.serial++;
	return view.serial;
}

static void rpc(const char *method, Json *p)
{
	view.pending = next_tag();
	json_object_object_add(p, "chat", json_object_new_string(view.chat));
	ui_rpc(method, p, view.pending);
	ui.dirty = TRUE;
}

static void set_editor(const char *s)
{
	if (!view.edit.value)
		view.edit.value = g_string_new(NULL);
	g_string_assign(view.edit.value, s ? s : "");
	view.edit.cursor = view.edit.anchor = (int)view.edit.value->len;
	view.edit.scroll = 0;
}

static void load_comments(void)
{
	if (!view.note_id || !view.note_actor || !*view.note_actor)
		return;
	g_clear_pointer(&view.comments, json_object_put);
	view.comment_pending = next_tag();
	Json *p = json_object_new_object();

	json_object_object_add(p, "chat", json_object_new_string(view.chat));
	json_object_object_add(p, "id", json_object_new_string(view.note_id));
	json_object_object_add(p, "actorId",
			       json_object_new_string(view.note_actor));
	ui_rpc("sharedComments", p, view.comment_pending);
	ui.dirty = TRUE;
}

static void list(enum shared_view page, gboolean more)
{
	if (view.writing || (more && (view.pending || !view.next)))
		return;
	if (!more)
		clear_items();
	view.page = page;
	view.confirm_delete = FALSE;
	focus(BODY);
	Json *p = json_object_new_object();

	if (more)
		json_object_object_add(p, "cursor",
				       json_object_new_string(view.next));
	if (page == PHOTOS) {
		json_object_object_add(p, "album",
				       json_object_new_string(view.album));
		rpc("sharedPhotos", p);
	} else {
		const char *kind = page == ALBUMS ? "albums" :
				   page == NOTES  ? "notes" :
						    "polls";
		json_object_object_add(p, "kind", json_object_new_string(kind));
		rpc("sharedList", p);
	}
}

void ui_shared_open(void)
{
	if (!ui.connected || !ui.selected || !ui_chat_visible())
		return;
	ui_shared_reset();
	view.chat = g_strdup(ui.selected);
	view.edit.value = g_string_new(NULL);
	list(*view.chat == 'c' ? NOTES : ALBUMS, FALSE);
}

static void back(void)
{
	if (view.writing)
		return;
	view.confirm_delete = FALSE;
	if (view.page == DETAIL || is_form()) {
		view.page = view.return_page;
		g_clear_object(&view.detail);
		g_clear_pointer(&view.comments, json_object_put);
		view.comment_pending = 0;
		set(&view.notice, NULL);
		focus(BODY);
	} else if (view.page == PHOTOS) {
		list(ALBUMS, FALSE);
	} else {
		ui_shared_reset();
		ui_restore_input();
	}
}

static void open_item(void)
{
	Json *r = selected();

	if (!r || view.writing)
		return;
	const char *id = ui_string(r, "id", "");

	if (view.page == ALBUMS) {
		set(&view.album, id);
		set(&view.headline, ui_string(r, "title", "Album"));
		list(PHOTOS, FALSE);
	} else if (view.page == PHOTOS) {
		if (json_object_get_boolean(ui_field(r, "viewable")))
			ui_media_album_photo(view.album, id);
		else
			set(&view.notice, _("This album item is a video."));
	} else {
		view.return_page = view.page;
		view.page = DETAIL;
		view.confirm_delete = FALSE;
		view.detail_scroll = 0;
		g_clear_object(&view.detail);
		set(&view.note_id, id);
		set(&view.note_actor, ui_string(r, "authorMid", ""));
		set(&view.notice, NULL);
		set_editor("");
		load_comments();
		focus(BODY);
	}
}

static void open_form(enum shared_view form, enum shared_view ret,
		      const char *initial)
{
	view.return_page = ret;
	view.page = form;
	view.confirm_delete = FALSE;
	set(&view.notice, NULL);
	set_editor(initial);
	focus(BODY);
}

static void submit_form(void)
{
	if (view.writing || !view.edit.value || !view.edit.value->len)
		return;
	const char *text = view.edit.value->str;

	if (view.page == ALBUM_CREATE || view.page == ALBUM_RENAME) {
		if (strlen(text) > 100) {
			set(&view.notice,
			    _("Enter an album title of up to 100 bytes."));
			return;
		}
		Json *p = json_object_new_object();

		json_object_object_add(p, "title",
				       json_object_new_string(text));
		if (view.page == ALBUM_RENAME)
			json_object_object_add(
				p, "album", json_object_new_string(view.album));
		view.writing = TRUE;
		rpc(view.page == ALBUM_CREATE ? "sharedCreateAlbum" :
						"sharedRenameAlbum",
		    p);
		return;
	}
	if (view.edit.value->len > 10000) {
		set(&view.notice,
		    _("Shorten this note to 10,000 UTF-8 bytes."));
		return;
	}
	Json *p = json_object_new_object();

	json_object_object_add(p, "text", json_object_new_string(text));
	if (view.page == NOTE_EDIT && view.note_id)
		json_object_object_add(p, "id",
				       json_object_new_string(view.note_id));
	view.writing = TRUE;
	rpc(view.page == NOTE_EDIT ? "sharedUpdateNote" : "sharedPost", p);
}

static void submit_comment(void)
{
	if (view.writing || !view.edit.value || !view.edit.value->len ||
	    !view.note_id || !view.note_actor || !*view.note_actor)
		return;
	Json *p = json_object_new_object();

	json_object_object_add(p, "id", json_object_new_string(view.note_id));
	json_object_object_add(p, "actorId",
			       json_object_new_string(view.note_actor));
	json_object_object_add(p, "text",
			       json_object_new_string(view.edit.value->str));
	view.writing = TRUE;
	rpc("sharedCommentPost", p);
}

static void toggle_like(void)
{
	Json *r = selected();

	if (view.writing || !r || !view.note_id || !view.note_actor ||
	    !*view.note_actor)
		return;
	gboolean liked = json_object_get_boolean(ui_field(r, "liked"));
	Json *p = json_object_new_object();

	json_object_object_add(p, "id", json_object_new_string(view.note_id));
	json_object_object_add(p, "actorId",
			       json_object_new_string(view.note_actor));
	json_object_object_add(p, "like", json_object_new_boolean(!liked));
	view.writing = TRUE;
	rpc("sharedToggleLike", p);
}

static void delete_current(void)
{
	if (view.writing)
		return;
	if (!view.confirm_delete) {
		view.confirm_delete = TRUE;
		set(&view.notice,
		    view.page == PHOTOS ?
			    _("Click Delete album again to confirm.") :
			    _("Click Delete again to confirm."));
		return;
	}
	view.confirm_delete = FALSE;
	Json *p = json_object_new_object();

	view.writing = TRUE;
	if (view.page == PHOTOS) {
		json_object_object_add(p, "album",
				       json_object_new_string(view.album));
		rpc("sharedDeleteAlbum", p);
	} else if (view.page == DETAIL && view.note_id) {
		json_object_object_add(p, "id",
				       json_object_new_string(view.note_id));
		rpc("sharedDeleteNote", p);
	} else {
		json_object_put(p);
		view.writing = FALSE;
	}
}

static void delete_selected_photo(void)
{
	Json *r = selected();
	const char *pid = ui_string(r, "photoId", NULL);

	if (view.writing || !pid || !*pid || !view.album)
		return;
	Json *p = json_object_new_object();

	json_object_object_add(p, "album", json_object_new_string(view.album));
	json_object_object_add(p, "photoId", json_object_new_string(pid));
	view.writing = TRUE;
	rpc("sharedDeletePhoto", p);
}

gboolean ui_shared_reply(const char *method, guint tag, Json *result,
			 const char *error)
{
	if (!g_str_has_prefix(method, "shared") ||
	    !strcmp(method, "sharedPhoto"))
		return FALSE;
	if (!ui_shared_active())
		return TRUE;
	if (!strcmp(method, "sharedComments")) {
		if (view.comment_pending != tag)
			return TRUE;
		view.comment_pending = 0;
		g_clear_pointer(&view.comments, json_object_put);
		if (!error && json_object_is_type(ui_field(result, "items"),
						  json_type_array))
			view.comments =
				json_object_get(ui_field(result, "items"));
		ui.dirty = TRUE;
		return TRUE;
	}
	if (view.pending != tag)
		return TRUE;
	view.pending = 0;
	view.writing = FALSE;
	if (error) {
		set(&view.notice, error);
		return TRUE;
	}
	if (!strcmp(method, "sharedPost") ||
	    !strcmp(method, "sharedUpdateNote")) {
		if (!json_object_get_boolean(ui_field(result, "saved"))) {
			set(&view.notice, _("LINE did not confirm the note."));
			return TRUE;
		}
		set_editor("");
		list(NOTES, FALSE);
		return TRUE;
	}
	if (!strcmp(method, "sharedDeleteNote")) {
		list(NOTES, FALSE);
		return TRUE;
	}
	if (!strcmp(method, "sharedToggleLike")) {
		Json *r = selected();

		if (r) {
			gboolean liked = json_object_get_boolean(
				ui_field(result, "liked"));
			gint64 likes =
				json_object_get_int64(ui_field(r, "likeCount"));

			json_object_object_add(r, "liked",
					       json_object_new_boolean(liked));
			json_object_object_add(
				r, "likeCount",
				json_object_new_int64(
					MAX(0, likes + (liked ? 1 : -1))));
		}
		set(&view.notice, NULL);
		return TRUE;
	}
	if (!strcmp(method, "sharedCommentPost") ||
	    !strcmp(method, "sharedCommentDelete")) {
		set_editor("");
		set(&view.notice, NULL);
		load_comments();
		return TRUE;
	}
	if (!strcmp(method, "sharedCreateAlbum")) {
		set_editor("");
		list(ALBUMS, FALSE);
		return TRUE;
	}
	if (!strcmp(method, "sharedRenameAlbum")) {
		set(&view.headline, view.edit.value->str);
		set_editor("");
		list(PHOTOS, FALSE);
		return TRUE;
	}
	if (!strcmp(method, "sharedDeleteAlbum")) {
		list(ALBUMS, FALSE);
		return TRUE;
	}
	if (!strcmp(method, "sharedDeletePhoto")) {
		list(PHOTOS, FALSE);
		return TRUE;
	}
	Json *rows = ui_field(result, "items");

	if (!json_object_is_type(rows, json_type_array)) {
		set(&view.notice, _("LINE returned an unreadable page."));
		return TRUE;
	}
	for (size_t i = 0; i < json_object_array_length(rows) && count() < 4096;
	     i++) {
		Json *r = json_object_array_get_idx(rows, i);

		if (json_object_is_type(r, json_type_object))
			json_object_array_add(view.rows, json_object_get(r));
	}
	set(&view.next,
	    count() < 4096 ? ui_string(result, "next", NULL) : NULL);
	set(&view.notice, NULL);
	return TRUE;
}

static void button(Rect r, const char *label, gboolean primary,
		   enum shared_control f)
{
	if (view.focus == f)
		ui_draw_box((Rect){ r.x - 2, r.y - 2, r.w + 4, r.h + 4 },
			    FOCUS);
	ui_draw_button(r, label, primary);
}

static gboolean is_root(void)
{
	return view.page == ALBUMS || view.page == NOTES || view.page == POLLS;
}

static int slots(void)
{
	return MAX(1, view.body.h / 54);
}

static void position(int index)
{
	view.index = CLAMP(index, 0, MAX(0, count() - 1));
	view.first =
		CLAMP(view.first, MAX(0, view.index - slots() + 1), view.index);
	ui.dirty = TRUE;
}

void ui_shared_draw(void)
{
	if (!ui_shared_active())
		return;
	ui_scrim();
	int w = MIN(596, ui.width - 20), h = MIN(600, ui.height - 26);
	int x = (ui.width - w) / 2, y = (ui.height - h) / 2;

	view.panel = (Rect){ x, y, w, h };
	ui_draw_box(view.panel, PANEL);
	const char *title = view.page == PHOTOS	      ? view.headline :
			    view.page == NOTE_FORM    ? _("New group note") :
			    view.page == NOTE_EDIT    ? _("Edit group note") :
			    view.page == ALBUM_CREATE ? _("New album") :
			    view.page == ALBUM_RENAME ? _("Rename album") :
			    view.page == DETAIL	      ? _("Group note") :
							_("Shared content");
	ui_draw_label(title, (Rect){ x + 16, y + 16, w - 118, 35 }, 21, 700,
		      INK, FALSE);
	view.back = (Rect){ x + w - 84, y + 13, 70, 33 };
	button(view.back, is_root() ? _("Close") : _("Back"), FALSE, CLOSE);
	int top = y + 65, bottom = y + h - 16;

	view.extra = view.alt1 = view.alt2 = view.more = (Rect){ 0 };
	view.comment_box = view.comment_send = (Rect){ 0 };
	memset(view.tabs, 0, sizeof(view.tabs));
	if (is_root()) {
		const char *const labels[] = { _("Albums"), _("Notes"),
					       _("Poll notes") };
		int n = *view.chat == 'c' ? 3 : 1;
		int tab_w = (w - 32 - 6 * (n - 1)) / n;

		for (int i = 0; i < n; i++) {
			view.tabs[i] = (Rect){ x + 16 + i * (tab_w + 6), top,
					       tab_w, 34 };
			button(view.tabs[i], labels[i], (int)view.page == i,
			       FIRST_TAB + i);
		}
		top += 49;
	}
	if (view.page == NOTES || view.page == ALBUMS || is_form() ||
	    (view.notice && !view.writing && !view.pending &&
	     view.page != DETAIL && view.page != PHOTOS)) {
		const char *label =
			view.page == NOTE_FORM	  ? _("Post note") :
			view.page == NOTE_EDIT	  ? _("Save note") :
			view.page == ALBUM_CREATE ? _("Create album") :
			view.page == ALBUM_RENAME ? _("Save title") :
			view.page == NOTES	  ? _("New note") :
			view.page == ALBUMS	  ? _("New album") :
						    _("Reload");
		view.extra = (Rect){ x + 16, bottom - 36, 126, 36 };
		button(view.extra, label,
		       is_form() || view.page == NOTES || view.page == ALBUMS,
		       NEW);
	} else if (view.page == PHOTOS && !view.writing) {
		view.extra = (Rect){ x + 16, bottom - 36, 126, 36 };
		button(view.extra, _("Rename album"), FALSE, NEW);
		view.alt1 = (Rect){ x + 150, bottom - 36, 120, 36 };
		button(view.alt1, _("Delete album"), FALSE, ALT1);
		if (selected() && ui_string(selected(), "photoId", NULL)) {
			view.alt2 = (Rect){ x + 278, bottom - 36, 118, 36 };
			button(view.alt2, _("Delete photo"), FALSE, ALT2);
		}
	} else if (view.page == DETAIL && !view.writing) {
		Json *r = selected();
		gboolean liked = json_object_get_boolean(ui_field(r, "liked"));
		gint64 likes = json_object_get_int64(ui_field(r, "likeCount"));

		g_autofree char *like_lbl =
			likes > 0 ?
				g_strdup_printf("%s (%" G_GINT64_FORMAT ")",
						liked ? _("Unlike") : _("Like"),
						likes) :
				g_strdup(liked ? _("Unlike") : _("Like"));

		if (view.note_actor && *view.note_actor) {
			view.extra = (Rect){ x + 16, bottom - 36, 114, 36 };
			button(view.extra, like_lbl, liked, NEW);
		}
		if (r && json_object_get_boolean(ui_field(r, "own"))) {
			view.alt1 = (Rect){ x + 138, bottom - 36, 94, 36 };
			button(view.alt1, _("Edit"), FALSE, ALT1);
			view.alt2 = (Rect){ x + 240, bottom - 36, 94, 36 };
			button(view.alt2, _("Delete"), FALSE, ALT2);
		}
	}
	if (view.next && !view.writing && view.page != DETAIL && !is_form()) {
		view.more = (Rect){ x + w - 106, bottom - 36, 90, 36 };
		button(view.more, _("More"), FALSE, MORE);
	}
	if (view.more.w || view.extra.w || view.alt1.w)
		bottom -= 51;
	const char *msg = view.notice;

	if (!msg && view.pending)
		msg = view.writing ? _("Posting…") : _("Loading…");
	if (!msg && view.page == POLLS)
		msg = _("Group notes matching “poll”.");
	if (!msg && (view.page == NOTE_FORM || view.page == NOTE_EDIT))
		msg = _("Everyone in this group can read this note.");
	if (msg) {
		ui_draw_label(msg, (Rect){ x + 16, top, w - 32, 42 }, 14, 450,
			      MUTED, TRUE);
		top += 44;
	}
	view.body = (Rect){ x + 16, top, w - 32, MAX(1, bottom - top) };
	if (is_form()) {
		view.body.h = 42;
		ui_draw_edit(&view.edit, view.body, view.focus == BODY,
			     view.page == ALBUM_CREATE ||
					     view.page == ALBUM_RENAME ?
				     _("Album title") :
				     _("Write a group note"));
		return;
	}
	if (view.page == DETAIL) {
		const char *body = ui_string(selected(), "text", "");
		int note_h = MIN(180, MAX(60, view.body.h / 2));
		Rect note_rect = { view.body.x, view.body.y, view.body.w,
				   note_h };

		if (!view.detail || view.detail_width != note_rect.w) {
			g_clear_object(&view.detail);
			view.detail_width = note_rect.w;
			view.detail = ui_result_layout(body, note_rect.w - 4);
			pango_layout_get_pixel_size(view.detail, NULL,
						    &view.detail_height);
		}
		view.detail_scroll =
			MIN(view.detail_scroll,
			    MAX(0, view.detail_height - note_rect.h));
		ui_result_paint(view.detail, note_rect.x + 2,
				note_rect.y - view.detail_scroll, note_rect);

		/* Comments section below the note text. */
		int cy = note_rect.y + note_rect.h + 10;

		ui_draw_box((Rect){ view.body.x, cy - 5, view.body.w, 1 },
			    UI_LINE);
		ui_draw_label(_("Comments"),
			      (Rect){ view.body.x, cy, view.body.w, 22 }, 13,
			      700, MUTED, FALSE);
		cy += 24;
		int input_y = bottom - 40;

		if (view.note_actor && *view.note_actor) {
			view.comment_box = (Rect){ view.body.x, input_y,
						   view.body.w - 88, 36 };
			view.comment_send =
				(Rect){ view.body.x + view.body.w - 80, input_y,
					80, 36 };
			ui_draw_edit(&view.edit, view.comment_box,
				     view.focus == BODY, _("Add a comment…"));
			ui_draw_button(view.comment_send, _("Post"), TRUE);
		}
		int list_bottom = view.comment_box.w ? input_y - 8 : bottom;

		if (view.comment_pending)
			ui_draw_label(_("Loading…"),
				      (Rect){ view.body.x, cy, view.body.w,
					      24 },
				      13, 450, MUTED, FALSE);
		else if (!view.comments ||
			 !json_object_array_length(view.comments))
			ui_draw_label(_("No comments yet."),
				      (Rect){ view.body.x, cy, view.body.w,
					      24 },
				      13, 450, MUTED, FALSE);
		else {
			for (size_t i = 0;
			     i < json_object_array_length(view.comments) &&
			     cy + 36 <= list_bottom;
			     i++) {
				Json *c = json_object_array_get_idx(
					view.comments, i);

				ui_draw_label(ui_string(c, "title", ""),
					      (Rect){ view.body.x, cy,
						      view.body.w, 18 },
					      12, 650, INK, FALSE);
				ui_draw_label(ui_string(c, "text", ""),
					      (Rect){ view.body.x, cy + 17,
						      view.body.w, 18 },
					      13, 400, MUTED, FALSE);
				cy += 38;
			}
		}
		return;
	}
	if (!view.pending && !view.notice && !count())
		ui_draw_label(
			view.page == POLLS  ? _("No matching poll notes.") :
			view.page == ALBUMS ? _("No albums on this page.") :
			view.page == PHOTOS ? _("No photos in this album.") :
					      _("No group notes."),
			view.body, 15, 450, MUTED, FALSE);
	for (int i = view.first; i < count() && i < view.first + slots(); i++) {
		Json *r = json_object_array_get_idx(view.rows, i);
		Rect row = { view.body.x, top + (i - view.first) * 54,
			     view.body.w, 49 };
		if (row.y + row.h > bottom)
			break;
		if (i == view.index)
			ui_draw_box(row, UI_SELECTED);
		ui_draw_label(ui_string(r, "title", ""),
			      (Rect){ row.x + 9, row.y + 5, row.w - 18, 22 },
			      15, 650, INK, FALSE);
		ui_draw_label(ui_string(r, "text", ""),
			      (Rect){ row.x + 9, row.y + 27, row.w - 18, 19 },
			      13, 400, MUTED, FALSE);
	}
}

static void activate(void)
{
	switch (view.focus) {
	case FIRST_TAB:
	case NOTES_TAB:
	case POLLS_TAB:
		list((enum shared_view)view.focus, FALSE);
		break;
	case BODY:
		if (view.page == DETAIL)
			submit_comment();
		else if (!is_form())
			open_item();
		break;
	case NEW:
		if (is_form())
			submit_form();
		else if (view.page == NOTES)
			open_form(NOTE_FORM, NOTES, "");
		else if (view.page == ALBUMS)
			open_form(ALBUM_CREATE, ALBUMS, "");
		else if (view.page == PHOTOS)
			open_form(ALBUM_RENAME, PHOTOS, view.headline);
		else if (view.page == DETAIL)
			toggle_like();
		else
			list(view.page, FALSE);
		break;
	case ALT1:
		if (view.page == PHOTOS)
			delete_current();
		else if (view.page == DETAIL && selected())
			open_form(NOTE_EDIT, DETAIL,
				  ui_string(selected(), "text", ""));
		break;
	case ALT2:
		if (view.page == PHOTOS)
			delete_selected_photo();
		else if (view.page == DETAIL)
			delete_current();
		break;
	case MORE:
		list(view.page, TRUE);
		break;
	case CLOSE:
		back();
		break;
	default:
		break;
	}
}

static void tab(gboolean reverse)
{
	gboolean enabled[] = { view.tabs[0].w, view.tabs[1].w, view.tabs[2].w,
			       TRUE,	       view.extra.w,   view.alt1.w,
			       view.alt2.w,    view.more.w,    TRUE };
	int i = view.focus;

	do {
		i = (i + N_CONTROLS + (reverse ? -1 : 1)) % N_CONTROLS;
	} while (!enabled[i]);
	focus(i);
}

gboolean ui_shared_event(SDL_Event *e)
{
	if (!ui_shared_active())
		return FALSE;
	switch (e->type) {
	case SDL_KEYDOWN: {
		SDL_Keycode key = e->key.keysym.sym;
		gboolean editing = (is_form() || view.page == DETAIL) &&
				   view.focus == BODY;

		if (view.writing ||
		    (editing && ui.composition && *ui.composition))
			return TRUE;
		if (key == SDLK_ESCAPE)
			back();
		else if (key == SDLK_TAB)
			tab(e->key.keysym.mod & KMOD_SHIFT);
		else if ((key == SDLK_RETURN || key == SDLK_KP_ENTER) &&
			 !e->key.repeat) {
			if (is_form() && view.focus == BODY)
				submit_form();
			else
				activate();
		} else if (editing) {
			ui_edit_key(&view.edit, e->key);
			ui.dirty = TRUE;
		} else if (key == SDLK_UP || key == SDLK_DOWN ||
			   key == SDLK_PAGEUP || key == SDLK_PAGEDOWN) {
			int delta =
				(key == SDLK_UP || key == SDLK_PAGEUP ? -1 :
									1) *
				(key == SDLK_PAGEUP || key == SDLK_PAGEDOWN ?
					 slots() :
					 1);
			position(view.index + delta);
			ui.dirty = TRUE;
		} else if (key == SDLK_SPACE && !e->key.repeat)
			activate();
		return TRUE;
	}
	case SDL_TEXTINPUT:
		if (!view.writing && (is_form() || view.page == DETAIL) &&
		    view.focus == BODY) {
			ui_insert(&view.edit, e->text.text);
			ui.dirty = TRUE;
		}
		return TRUE;
	case SDL_TEXTEDITING:
		if ((is_form() || view.page == DETAIL) && view.focus == BODY)
			set(&ui.composition, e->edit.text);
		return TRUE;
	case SDL_MOUSEWHEEL: {
		static double carry;
		double steps = ui_wheel_y(&e->wheel);

		if (view.page == DETAIL) {
			view.detail_scroll = CLAMP(
				view.detail_scroll - (int)lround(steps * 70), 0,
				MAX(0, view.detail_height - view.body.h / 2));
			ui.dirty = TRUE;
		} else {
			int rows = ui_wheel_rows(steps, &carry);

			if (rows)
				position(view.index - rows * 2);
		}
		return TRUE;
	}
	case SDL_MOUSEBUTTONDOWN: {
		int x = e->button.x, y = e->button.y;

		if (view.writing || e->button.button != SDL_BUTTON_LEFT)
			return TRUE;
		if (hit(view.back, x, y))
			back();
		else if (hit(view.more, x, y))
			list(view.page, TRUE);
		else if (hit(view.extra, x, y)) {
			focus(NEW);
			activate();
		} else if (hit(view.alt1, x, y)) {
			focus(ALT1);
			activate();
		} else if (hit(view.alt2, x, y)) {
			focus(ALT2);
			activate();
		} else if (view.page == DETAIL && hit(view.comment_send, x, y))
			submit_comment();
		else if (view.page == DETAIL && hit(view.comment_box, x, y)) {
			focus(BODY);
			view.edit.cursor = view.edit.anchor =
				ui_edit_hit(&view.edit, view.comment_box, x);
		} else if (hit(view.body, x, y)) {
			focus(BODY);
			if (is_form())
				view.edit.cursor = view.edit.anchor =
					ui_edit_hit(&view.edit, view.body, x);
			else if (view.page != DETAIL) {
				int idx = view.first + (y - view.body.y) / 54;

				if (idx < count() &&
				    idx < view.first + slots()) {
					position(idx);
					open_item();
				}
			}
		} else
			for (int i = 0; i < 3; i++)
				if (hit(view.tabs[i], x, y)) {
					list(i, FALSE);
					break;
				}
		return TRUE;
	}
	case SDL_MOUSEMOTION:
	case SDL_MOUSEBUTTONUP:
	case SDL_KEYUP:
		return TRUE;
	default:
		return FALSE;
	}
}
