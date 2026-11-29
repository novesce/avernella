// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Chat history text, offline: Backspace through Thai clusters, the unread
 * divider and its jump pill, and selecting text inside a bubble.
 */
#include "ui_private.h"
#include "ui_gpu.h"
#include <string.h>

static Json *message(int id, gboolean own, const char *text)
{
	Json *row = json_object_new_object();
	char number[32];

	g_snprintf(number, sizeof(number), "%d", id);
	json_object_object_add(row, "id", json_object_new_string(number));
	json_object_object_add(
		row, "from", json_object_new_string(own ? "Jordan" : "Morgan"));
	json_object_object_add(row, "own", json_object_new_boolean(own));
	json_object_object_add(row, "type", json_object_new_string("text"));
	json_object_object_add(row, "text", json_object_new_string(text));
	json_object_object_add(
		row, "time",
		json_object_new_int64(1700000000000LL + id * 60000));
	return row;
}

/* Messages 1001 to 1000 + count; Morgan sends the odd ones. */
static void fill_history(int count)
{
	g_clear_pointer(&ui.history, json_object_put);
	ui.history = json_object_new_array();
	for (int i = 1; i <= count; i++)
		json_object_array_add(
			ui.history,
			message(1000 + i, i % 2 == 0,
				"The train arrives at half past four. Want to meet outside?"));
	ui_forget_history();
	ui_layout();
	ui.history_offset = ui.max_history_offset;
	ui.stick_bottom = TRUE;
}

static void press(Editor *edit, SDL_Keycode key)
{
	SDL_KeyboardEvent k = { .type = SDL_KEYDOWN, .state = SDL_PRESSED };

	k.keysym.sym = key;
	ui_edit_key(edit, k);
}

static void backspace(void)
{
	static const struct {
		const char *before, *after;
	} cases[] = {
		/* One tone mark, then one vowel, at a time. */
		{ "กู้", "กู" },
		{ "กู", "ก" },
		{ "ก", "" },
		/* Emoji sequences and flags still go whole. */
		{ "a👩‍👩‍👧", "a" },
		{ "a🇹🇭", "a" },
		{ "abc", "ab" },
	};

	for (gsize i = 0; i < G_N_ELEMENTS(cases); i++) {
		Editor *edit = &ui.message;

		g_string_assign(edit->value, cases[i].before);
		edit->cursor = edit->anchor = (int)edit->value->len;
		press(edit, SDLK_BACKSPACE);
		g_assert_cmpstr(edit->value->str, ==, cases[i].after);
	}
	/* Arrows and Delete step over the whole Thai cluster. */
	g_string_assign(ui.message.value, "กู้ก");
	ui.message.cursor = ui.message.anchor = 0;
	press(&ui.message, SDLK_DELETE);
	g_assert_cmpstr(ui.message.value->str, ==, "ก");
	g_string_assign(ui.message.value, "กู้");
	ui.message.cursor = ui.message.anchor = (int)ui.message.value->len;
	press(&ui.message, SDLK_LEFT);
	g_assert_cmpint(ui.message.cursor, ==, 0);
	g_string_assign(ui.message.value, "");
	ui.message.cursor = ui.message.anchor = 0;
}

static void unread_divider(void)
{
	/* Read up to 1006; Morgan's 1007 and 1009 are new. */
	fill_history(10);
	ui.unread_count = 2;
	ui.unread_after = 1006;
	ui.unread_last = 1010;
	ui.unread_first = ui.unread_skipped = 0;
	ui_draw();
	g_assert_cmpuint(ui.unread_first, ==, 1007);
	g_assert_cmpint(ui.unread_on_page, ==, 2);
	/* Near the bottom, the divider itself is in view. */
	g_assert_cmpint(ui.unread_pill.w, ==, 0);

	/* Scrolled far down a long history, a pill leads back up to it. */
	fill_history(80);
	ui.unread_count = 2;
	ui.unread_after = 1006;
	ui.unread_last = 1080;
	ui.unread_first = 0;
	ui_draw();
	g_assert_cmpuint(ui.unread_first, ==, 1007);
	g_assert_cmpint(ui.unread_pill.w, >, 0);
	g_assert_cmpint(ui.unread_jump, ==, 0);
	g_assert_cmpint(ui.unread_pill.y, <, ui.conversation.y + 40);

	ui_unread_clear();
	g_assert_cmpint(ui.unread_count, ==, 0);
	ui_draw();
	g_assert_cmpint(ui.unread_pill.w, ==, 0);
}

/* The first point of the conversation that lies on bubble text. */
static const char *find_text(int *x, int *y)
{
	Rect c = ui.conversation;

	for (*y = c.y + c.h - 8; *y > c.y; (*y)--)
		for (*x = c.x + 8; *x < c.x + c.w; *x += 4) {
			const char *id = ui_history_text_at(*x, *y);

			if (id)
				return id;
		}
	return NULL;
}

static void select_text(void)
{
	int x, y, start, end;

	fill_history(4);
	ui.unread_count = 0;
	ui_draw();
	const char *id = find_text(&x, &y);

	g_assert_nonnull(id);
	/* A double click takes the word under the pointer. */
	g_assert_true(ui_history_text_range(id, x, y, 2, &start, &end));
	g_assert_cmpint(start, <, end);
	ui.history_selection = g_strdup(id);
	ui.history_anchor = start;
	ui.history_cursor = end;
	g_autofree char *word = ui_history_selection_text(NULL);

	g_assert_nonnull(word);
	g_assert_null(strchr(word, ' '));
	g_assert_nonnull(strstr(
		"The train arrives at half past four. Want to meet outside?",
		word));
	/* A triple click takes the whole line. */
	g_assert_true(ui_history_text_range(id, x, y, 3, &start, &end));
	ui.history_anchor = start;
	ui.history_cursor = end;
	g_autofree char *line = ui_history_selection_text(NULL);

	g_assert_cmpuint(strlen(line), >, strlen(word));
	/* Another message's menu copies its own text, not this selection. */
	Json *other = json_object_array_get_idx(ui.history, 0);

	if (g_strcmp0(id, ui_string(other, "id", NULL)))
		g_assert_null(ui_history_selection_text(other));
	ui_draw();
	g_clear_pointer(&ui.history_selection, g_free);
}

int main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);
	g_setenv("SDL_VIDEODRIVER", "dummy", TRUE);
	g_setenv("LINE_DISABLE_GPU", "1", TRUE);
	if (SDL_Init(SDL_INIT_VIDEO))
		return 1;
	ui.window = ui_gpu_window("Avernella history test", 0, 0, 920, 630,
				  SDL_WINDOW_SHOWN);
	if (!ui.window || !ui_draw_init())
		return 1;
	ui.connected = ui.active = TRUE;
	ui.chats = json_object_new_array();
	ui.visible = g_array_new(FALSE, FALSE, sizeof(int));
	ui.name = g_strdup("Jordan");
	ui.selected = g_strdup("contact-0001");
	ui.message.value = g_string_new("");
	ui.search.value = g_string_new("");
	ui.sending = g_hash_table_new(g_str_hash, g_str_equal);
	Json *chat = json_object_new_object();

	json_object_object_add(chat, "id",
			       json_object_new_string("contact-0001"));
	json_object_object_add(chat, "name", json_object_new_string("Morgan"));
	json_object_array_add(ui.chats, chat);
	int first = 0;

	g_array_append_val(ui.visible, first);
	g_test_add_func("/history-text/backspace", backspace);
	g_test_add_func("/history-text/unread-divider", unread_divider);
	g_test_add_func("/history-text/select", select_text);
	int status = g_test_run();

	ui_draw_shutdown();
	g_clear_pointer(&ui.history, json_object_put);
	json_object_put(ui.chats);
	SDL_DestroyWindow(ui.window);
	SDL_Quit();
	return status;
}
