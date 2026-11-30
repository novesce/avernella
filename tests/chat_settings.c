// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Chat mute, hide and delete, reaction removal, postback buttons and the
 * birthday editor. Each request is encoded to Compact Thrift, decoded again
 * and compared field by field with what LINE for Android 26.19 sends.
 */
#include "friends.h"
#include "messaging.h"
#include <string.h>

#define BOT "u00000000000000000000000000000001"
#define SELF "u00000000000000000000000000000002"
#define GROUP "c00000000000000000000000000000003"

struct rpc_step {
	const char *path, *method, *request, *reply;
};
static const struct rpc_step *script;
static guint calls, nsteps;

static void use(const struct rpc_step *steps, guint n)
{
	script = steps;
	nsteps = n;
	calls = 0;
}

/* Sealing is not under test here. */
J *line_seal_text(Line *s, const char *chat, const char *text, GError **error)
{
	(void)s;
	(void)chat;
	(void)text;
	g_set_error_literal(error, LINE_ERROR, 1, "Missing fixture key.");
	return NULL;
}

J *line_seal_payload(Line *s, const char *chat, int type, J *payload,
		     GError **error)
{
	(void)type;
	(void)payload;
	return line_seal_text(s, chat, NULL, error);
}

J *line_open_payload(Line *s, J *message, int type, GError **error)
{
	(void)s;
	(void)message;
	(void)type;
	g_set_error_literal(error, LINE_ERROR, 1, "Missing fixture key.");
	return NULL;
}

J *line_rpc(Line *s, const char *path, const char *method, J *args,
	    GError **error)
{
	g_assert_cmpuint(calls, <, nsteps);
	const struct rpc_step *step = &script[calls++];

	g_assert_cmpstr(path, ==, step->path);
	g_assert_cmpstr(method, ==, step->method);
	g_autoptr(GError) validation = NULL;
	g_autoptr(GBytes) call = line_encode_call(method, args, &validation);
	g_assert_no_error(validation);
	gsize bytes;
	const guint8 *wire = g_bytes_get_data(call, &bytes);
	gsize header = 4 + strlen(method);

	g_assert_cmpuint(bytes, >, header);
	g_autoptr(J) request =
		line_decode_struct(wire + header, bytes - header, &validation);
	g_assert_no_error(validation);
	g_autoptr(J) expected = json_tokener_parse(step->request);
	if (!json_object_equal(expected, request))
		g_error("Unexpected arguments for %s: %s", method,
			json_object_to_json_string(request));
	s->service_code = -1;
	g_autoptr(J) synthetic = json_tokener_parse(step->reply);
	g_autoptr(GBytes) result =
		line_encode_call(method, synthetic, &validation);
	g_assert_no_error(validation);
	wire = g_bytes_get_data(result, &bytes);
	g_autofree guint8 *response = g_memdup2(wire, bytes);

	response[1] = 0x41; /* reply */
	return line_decode_reply(method, response, bytes, &s->service_code,
				 error);
}

static Line session(void)
{
	return (Line){ .mid = (char *)SELF, .service_code = -1 };
}

static void mute(void)
{
	static const struct rpc_step steps[] = {
		/* UpdateNotificationSettingRequest(reqSeq, userMid, mute) */
		{ "/S4", "updateNotificationSetting",
		  "{\"1\":{\"1\":41,\"2\":\"" BOT "\",\"3\":true}}",
		  "{\"0:obj\":{}}" },
		/*
		 * UpdateChatRequest(reqSeq, Chat(chatMid, notificationDisabled),
		 * NOTIFICATION_SETTING)
		 */
		{ "/S4", "updateChat",
		  "{\"1\":{\"1\":42,\"2\":{\"2\":\"" GROUP
		  "\",\"4\":false},\"3\":8}}",
		  "{\"0:obj\":{}}" },
	};
	g_autoptr(GError) error = NULL;
	Line s = session();

	use(steps, G_N_ELEMENTS(steps));
	g_autoptr(J) person = line_chat_mute(&s, BOT, TRUE, 41, &error);
	g_assert_no_error(error);
	g_assert_true(
		json_object_get_boolean(field(person, "notificationDisabled")));
	g_autoptr(J) group = line_chat_mute(&s, GROUP, FALSE, 42, &error);
	g_assert_no_error(error);
	g_assert_false(
		json_object_get_boolean(field(group, "notificationDisabled")));
	g_assert_cmpuint(calls, ==, nsteps);
	/* Keep Memo, OpenChats and missing sequences never reach LINE. */
	g_assert_null(line_chat_mute(&s, SELF, TRUE, 43, &error));
	g_clear_error(&error);
	g_assert_null(line_chat_mute(&s, "m0000", TRUE, 43, &error));
	g_clear_error(&error);
	g_assert_null(line_chat_mute(&s, BOT, TRUE, 0, &error));
	g_assert_cmpuint(calls, ==, nsteps);
}

static void hide_and_delete(void)
{
	static const struct rpc_step steps[] = {
		/*
		 * SetChatHiddenStatusRequest(reqSeq, chatMid, lastMessageId,
		 * hidden)
		 */
		{ "/S4", "setChatHiddenStatus",
		  "{\"1\":{\"1\":7,\"2\":\"" GROUP
		  "\",\"3\":9007199254740993,\"4\":true}}",
		  "{}" },
		/* sendChatRemoved(seq, chatMid, lastMessageId, sessionId 0) */
		{ "/S4", "sendChatRemoved",
		  "{\"1\":8,\"2\":\"" BOT "\",\"3\":\"61\",\"4\":0}", "{}" },
	};
	g_autoptr(GError) error = NULL;
	Line s = session();

	use(steps, G_N_ELEMENTS(steps));
	g_autoptr(J) hidden =
		line_chat_hide(&s, GROUP, "9007199254740993", 7, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(strfield(hidden, "id"), ==, GROUP);
	g_autoptr(J) removed = line_chat_remove(&s, BOT, "61", 8, &error);
	g_assert_no_error(error);
	g_assert_cmpint(json_object_get_int64(field(removed, "clearThrough")),
			==, 61);
	g_assert_null(line_chat_remove(&s, BOT, "6x", 9, &error));
	g_clear_error(&error);
	g_assert_null(line_chat_hide(&s, BOT, NULL, 9, &error));
	g_assert_cmpuint(calls, ==, nsteps);
}

static void reactions(void)
{
	static const struct rpc_step steps[] = {
		/* ReactRequest: NICE is 2 in PredefinedReactionType. */
		{ "/S4", "react", "{\"1\":{\"1\":11,\"2\":61,\"3\":{\"1\":2}}}",
		  "{}" },
		/* CancelReactionRequest(reqSeq, messageId) */
		{ "/S4", "cancelReaction", "{\"1\":{\"1\":12,\"2\":61}}",
		  "{}" },
	};
	g_autoptr(GError) error = NULL;
	Line s = session();

	use(steps, G_N_ELEMENTS(steps));
	s.seq = 10;
	g_autoptr(J) nice = line_message_action(&s, "61", "nice", &error);
	g_assert_no_error(error);
	g_autoptr(J) none = line_message_action(&s, "61", "none", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(calls, ==, nsteps);
}

#define CARD                                                               \
	"{\"type\":\"bubble\",\"footer\":{\"type\":\"box\",\"contents\":[" \
	"{\"type\":\"button\",\"action\":{\"type\":\"postback\","          \
	"\"label\":\"Yes\",\"data\":\"a=1&b=two words\","                  \
	"\"displayText\":\"Yes!\"}}]}}"

static void postback(void)
{
	static const struct rpc_step steps[] = {
		/* SendPostbackRequest(messageId, url, chatMID, originMID) */
		{ "/S4", "sendPostback",
		  "{\"2\":{\"1\":\"61\",\"2\":\"linepostback://postback?_data="
		  "a%3D1%26b%3Dtwo%20words&_displayText=Yes!\",\"3\":\"" BOT
		  "\",\"4\":\"" BOT "\"}}",
		  "{}" },
	};
	g_autoptr(GError) error = NULL;
	g_autoptr(J) message = obj();
	Line s = session();
	J *meta = obj();

	json_object_object_add(message, "1", json_object_new_string(BOT));
	json_object_object_add(message, "18", meta);
	json_object_object_add(meta, "FLEX_JSON", json_object_new_string(CARD));
	use(steps, G_N_ELEMENTS(steps));
	g_autoptr(J) ack = line_send_postback(&s, BOT, "61", message,
					      "a=1&b=two words", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(strfield(ack, "displayText"), ==, "Yes!");
	g_assert_cmpuint(calls, ==, nsteps);
	/* Data the card does not carry, and our own messages, are refused. */
	g_assert_null(line_send_postback(&s, BOT, "61", message, "a=2", NULL,
					 &error));
	g_clear_error(&error);
	json_object_object_add(message, "1", json_object_new_string(SELF));
	g_assert_null(line_send_postback(&s, BOT, "61", message,
					 "a=1&b=two words", NULL, &error));
	g_assert_cmpuint(calls, ==, nsteps);
}

#define PICKER                                                             \
	"{\"type\":\"bubble\",\"footer\":{\"type\":\"box\",\"contents\":[" \
	"{\"type\":\"button\",\"action\":{\"type\":\"datetimepicker\","    \
	"\"label\":\"When\",\"data\":\"slot\",\"mode\":\"date\","          \
	"\"min\":\"2026-01-01\",\"max\":\"2026-12-31\"}}]}}"

static void datetime_postback(void)
{
	static const struct rpc_step steps[] = {
		/* zv1.o: /datetimepicker with _data, _mode and _date. */
		{ "/S4", "sendPostback",
		  "{\"2\":{\"1\":\"62\",\"2\":\"linepostback://postback/"
		  "datetimepicker?_data=slot&_mode=date&_date=2026-11-30\","
		  "\"3\":\"" BOT "\",\"4\":\"" BOT "\"}}",
		  "{}" },
	};
	g_autoptr(GError) error = NULL;
	g_autoptr(J) message = obj();
	J *meta = obj();
	Line s = session();

	json_object_object_add(message, "1", json_object_new_string(BOT));
	json_object_object_add(message, "18", meta);
	json_object_object_add(meta, "FLEX_JSON",
			       json_object_new_string(PICKER));
	use(steps, G_N_ELEMENTS(steps));
	g_autoptr(J) ack = line_send_postback(&s, BOT, "62", message, "slot",
					      "2026-11-30", &error);
	g_assert_no_error(error);
	/* Wrong shape, outside min/max, or a plain postback's data. */
	g_assert_null(line_send_postback(&s, BOT, "62", message, "slot",
					 "30/11/2026", &error));
	g_clear_error(&error);
	g_assert_null(line_send_postback(&s, BOT, "62", message, "slot",
					 "2027-01-01", &error));
	g_clear_error(&error);
	g_assert_null(line_send_postback(&s, BOT, "62", message, "slot", NULL,
					 &error));
	g_clear_error(&error);
	g_assert_cmpuint(calls, ==, nsteps);
}

static void birthday(void)
{
	static const struct rpc_step steps[] = {
		{ "/S4", "getExtendedProfile", "{\"1\":8}",
		  "{\"0:obj\":{\"1:obj\":{\"1:str\":\"1990\",\"2:i32\":1,"
		  "\"5:str\":\"0229\",\"6:i32\":0}}}" },
		/* As qh8.b sends it: year, both privacy levels, MMDD day. */
		{ "/S4", "updateExtendedProfileAttribute",
		  "{\"1\":21,\"2\":0,\"3\":{\"1\":{\"2\":1,\"5\":\"0704\","
		  "\"6\":0}}}",
		  "{}" },
		{ "/S4", "updateExtendedProfileAttribute",
		  "{\"1\":22,\"2\":0,\"3\":{\"1\":{\"1\":\"2000\",\"2\":0,"
		  "\"5\":\"1231\",\"6\":1}}}",
		  "{}" },
	};
	g_autoptr(GError) error = NULL;
	Line s = session();

	use(steps, G_N_ELEMENTS(steps));
	g_autoptr(J) mine = line_my_birthday(&s, &error);
	g_assert_no_error(error);
	g_assert_cmpint(json_object_get_int(field(mine, "year")), ==, 1990);
	g_assert_cmpint(json_object_get_int(field(mine, "month")), ==, 2);
	g_assert_cmpint(json_object_get_int(field(mine, "day")), ==, 29);
	g_assert_true(json_object_get_boolean(field(mine, "dayPublic")));
	g_assert_false(json_object_get_boolean(field(mine, "yearPublic")));
	g_autoptr(J) day = json_tokener_parse(
		"{\"date\":\"07-04\",\"dayPublic\":true,\"yearPublic\":false}");
	g_autoptr(J) saved = line_update_birthday(&s, day, 21, &error);
	g_assert_no_error(error);
	g_assert_null(field(saved, "year"));
	g_autoptr(J) full = json_tokener_parse(
		"{\"date\":\"2000-12-31\",\"dayPublic\":false,"
		"\"yearPublic\":true}");
	g_autoptr(J) both = line_update_birthday(&s, full, 22, &error);
	g_assert_no_error(error);
	g_assert_cmpint(json_object_get_int(field(both, "year")), ==, 2000);
	g_assert_cmpuint(calls, ==, nsteps);
	static const char *const bad[] = { "2-30",	 "02-30",
					   "2001-02-29", "13-01",
					   "12-5x",	 "1899-01-01",
					   "2000/01/01", "0000-01-01" };

	for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
		g_autoptr(J) wrong = json_object_new_object();

		json_object_object_add(wrong, "date",
				       json_object_new_string(bad[i]));
		json_object_object_add(wrong, "dayPublic",
				       json_object_new_boolean(TRUE));
		json_object_object_add(wrong, "yearPublic",
				       json_object_new_boolean(TRUE));
		g_assert_null(line_update_birthday(&s, wrong, 23, &error));
		g_clear_error(&error);
	}
	g_assert_cmpuint(calls, ==, nsteps);
}

static void friend_birthday(void)
{
	static const struct rpc_step steps[] = {
		/*
		 * GetContactCalendarEventsRequest(targetUsers, syncReason
		 * USER_INITIATED, requiredContactCalendarEvents {BIRTHDAY})
		 */
		{ "/RE4", "getContactCalendarEvents",
		  "{\"1\":{\"1\":[{\"1\":\"" BOT "\"}],\"2\":8,\"3\":[0]}}",
		  "{\"0:obj\":{\"1:list:obj\":[{\"1:str\":\"" BOT
		  "\",\"3:obj\":{\"1:map:i32:list:obj\":{\"0\":[{\"1:str\":"
		  "\"e1\",\"2:i32\":0,\"4:i32\":7,\"5:i32\":4}]}}}]}}" },
		/* A hidden birthday (state HIDE) is not shown. */
		{ "/RE4", "getContactCalendarEvents",
		  "{\"1\":{\"1\":[{\"1\":\"" BOT "\"}],\"2\":8,\"3\":[0]}}",
		  "{\"0:obj\":{\"1:list:obj\":[{\"1:str\":\"" BOT
		  "\",\"3:obj\":{\"1:map:i32:list:obj\":{\"0\":[{\"1:str\":"
		  "\"e1\",\"2:i32\":1,\"3:i32\":1990,\"4:i32\":7,"
		  "\"5:i32\":4}]}}}]}}" },
	};
	g_autoptr(GError) error = NULL;
	Line s = session();

	use(steps, G_N_ELEMENTS(steps));
	g_autoptr(J) shown = line_friend_birthday(&s, BOT, &error);
	g_assert_no_error(error);
	g_assert_cmpint(json_object_get_int(field(shown, "month")), ==, 7);
	g_assert_cmpint(json_object_get_int(field(shown, "day")), ==, 4);
	g_assert_null(field(shown, "year"));
	g_autoptr(J) hidden = line_friend_birthday(&s, BOT, &error);
	g_assert_no_error(error);
	g_assert_cmpint(json_object_object_length(hidden), ==, 0);
	g_assert_null(line_friend_birthday(&s, SELF, &error));
	g_assert_cmpuint(calls, ==, nsteps);
}

static void buddy_detail(void)
{
	static const struct rpc_step steps[] = {
		/* getBuddyDetail_args: only field 4, buddyMid. */
		{ "/BUDDY4", "getBuddyDetail", "{\"4\":\"" BOT "\"}",
		  "{\"0:obj\":{\"1:str\":\"" BOT "\",\"2:i64\":1234,"
		  "\"12:str\":\"Example Co.\",\"26:str\":\"@example\"}}" },
		/* A reply for another account is refused. */
		{ "/BUDDY4", "getBuddyDetail", "{\"4\":\"" BOT "\"}",
		  "{\"0:obj\":{\"1:str\":\"" SELF "\"}}" },
	};
	g_autoptr(GError) error = NULL;
	Line s = session();

	use(steps, G_N_ELEMENTS(steps));
	g_autoptr(J) row = line_buddy_detail(&s, BOT, &error);
	g_assert_no_error(error);
	g_assert_cmpint(json_object_get_int64(field(row, "members")), ==, 1234);
	g_assert_cmpstr(strfield(row, "provider"), ==, "Example Co.");
	g_assert_cmpstr(strfield(row, "searchId"), ==, "@example");
	g_assert_null(line_buddy_detail(&s, BOT, &error));
	g_clear_error(&error);
	g_assert_null(line_buddy_detail(&s, GROUP, &error));
	g_assert_cmpuint(calls, ==, nsteps);
}

int main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/chat-settings/mute", mute);
	g_test_add_func("/chat-settings/hide-and-delete", hide_and_delete);
	g_test_add_func("/chat-settings/reactions", reactions);
	g_test_add_func("/chat-settings/postback", postback);
	g_test_add_func("/chat-settings/datetime-postback", datetime_postback);
	g_test_add_func("/chat-settings/birthday", birthday);
	g_test_add_func("/chat-settings/friend-birthday", friend_birthday);
	g_test_add_func("/chat-settings/buddy-detail", buddy_detail);
	return g_test_run();
}
