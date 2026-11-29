/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <glib.h>
#include <json-c/json.h>
#include <string.h>

typedef struct json_object J;
G_DEFINE_AUTOPTR_CLEANUP_FUNC(J, json_object_put)

/*
 * Secret strings (tokens and header lines that carry them) are wiped
 * before their memory goes back to the allocator. explicit_bzero() is
 * never optimized away, unlike a memset() before free(). Declare one with
 * g_autoptr(LineSecret), or replace a stored one with line_secret_set().
 */
typedef char LineSecret;

static inline void line_secret_free(LineSecret *secret)
{
	if (!secret)
		return;
	explicit_bzero(secret, strlen(secret));
	g_free(secret);
}
G_DEFINE_AUTOPTR_CLEANUP_FUNC(LineSecret, line_secret_free)

/* Stores value (taking it) in *slot and wipes the secret it replaces. */
static inline void line_secret_set(char **slot, char *value)
{
	if (*slot != value)
		line_secret_free(*slot);
	*slot = value;
}

/* Wipes a byte buffer that held secrets, then frees it. */
static inline void line_secret_bytes_free(GByteArray *bytes)
{
	if (!bytes)
		return;
	if (bytes->len)
		explicit_bzero(bytes->data, bytes->len);
	g_byte_array_unref(bytes);
}
typedef GByteArray LineSecretBytes;
G_DEFINE_AUTOPTR_CLEANUP_FUNC(LineSecretBytes, line_secret_bytes_free)

/*
 * Wipes a json-c string value in place; json-c frees strings without
 * wiping them. Only for a string this code holds alone and is about to
 * release, never for one shared with s->keys or a caller.
 */
static inline void line_secret_json_wipe(J *string)
{
	if (json_object_is_type(string, json_type_string))
		explicit_bzero((char *)json_object_get_string(string),
			       json_object_get_string_len(string));
}

/*
 * Session state is private to the worker. keys is a JSON object managed by
 * sealing.c. access and refresh are printable tokens, mid is our LINE user ID.
 */
typedef struct {
	char *access, *refresh, *mid;
	J *keys;
	GArray *history_secrets; /* transient authenticated X25519 results, wiped on release */
	guint next_secret;
	GHashTable *profiles; /* bounded, session-only display names */
	J *pictures; /* session-only profile picture paths from LINE */
	char *obs_token; /* scoped to this live session, never serialized */
	gint64 obs_until;
	GPtrArray *emoji_packs; /* account-scoped catalog, held in RAM */
	gint64 emoji_catalog_until;
	struct line_shared *shared;
	gint64 seq, seq_reserved;
	/* Unix time when LINE asks for a token refresh; 0 when unknown. */
	gint64 refresh_at;
	int service_code; /* logical error code from the last RPC, -1 otherwise */
	long http_status; /* HTTP status of the last RPC, 0 without a response */
	gboolean rpc_may_have_run; /* The request could have reached LINE. */
	/*
	 * LINE refused this session's credentials. As in LINE's own client, no
	 * further request goes out with them; the worker signs out.
	 */
	gboolean denied;
	gboolean token_changed;
} Line;

/*
 * Compact Thrift request structs are objects with typed keys ("1:str",
 * "2:i32", "3:i64", "4:bool", "5:obj", "6:list:str", "7:map:str:str").
 * str includes binary with json_object_new_string_len. Response field keys
 * are untyped decimal IDs ("1", "2" ...). A successful void result is {}.
 * Args are borrowed (NULL for empty). Caller owns the returned object.
 * line_rpc uses s->access and a 30s timeout.
 */
J *line_rpc(Line *s, const char *path, const char *method, J *args,
	    GError **error);
/* Renew the access and refresh tokens now, as LINE's own clients do. */
gboolean line_refresh_session(Line *s, GError **error);
/* Record LINE's durationUntilRefreshInSec and tokenIssueTimeEpochSec. */
void line_schedule_refresh(Line *s, J *duration, J *issued);
/* Whether a scheduled renewal is due at Unix time now. */
gboolean line_refresh_due(const Line *s, gint64 now);
/* Exponential retry delay: first, 2*first, 4*first ... capped at cap. */
gint64 line_retry_delay(guint failures, gint64 first, gint64 cap);
/* Seconds remaining in the RPC origin's HTTP Retry-After window. */
int line_transport_retry_after(void);
J *line_call(Line *s, const char *path, const char *method, J *args,
	     const char *access, int poll_seconds, GError **error);
J *line_auth_call(Line *s, const char *path, const char *method, J *args,
		  GError **error);
J *line_auth_wait(Line *s, const char *verifier, GError **error);
J *line_decode_struct(const guint8 *bytes, gsize n, GError **error);
GBytes *line_encode_call(const char *method, J *args, GError **error);
J *line_decode_reply(const char *method, const guint8 *bytes, gsize n,
		     int *code, GError **error);
/*
 * The service exception struct of this thread's last failed reply, such as
 * a LiffException with its payload. Borrowed until the thread's next reply.
 */
J *line_service_exception(void);
GBytes *line_encode_auth(const char *method, J *args, GError **error);
J *line_decode_auth(const char *method, const guint8 *bytes, gsize n, int *code,
		    GError **error);

static inline J *obj(void)
{
	return json_object_new_object();
}

static inline J *field(J *o, const char *name)
{
	J *v = NULL;

	if (o && json_object_is_type(o, json_type_object))
		json_object_object_get_ex(o, name, &v);
	return v;
}

static inline const char *strfield(J *o, const char *name)
{
	J *v = field(o, name);

	return json_object_is_type(v, json_type_string) ?
		       json_object_get_string(v) :
		       NULL;
}

/* FILE_SIZE is a decimal string in LINE's content metadata. */
static inline guint64 line_message_file_size(J *metadata)
{
	J *v = field(metadata, "FILE_SIZE");
	const char *size = json_object_is_type(v, json_type_string) ?
				   json_object_get_string(v) :
				   NULL;
	guint64 bytes;

	if (!size || strlen(size) != (size_t)json_object_get_string_len(v) ||
	    !g_ascii_string_to_unsigned(size, 10, 1, G_MAXINT64, &bytes, NULL))
		return 0;
	return bytes;
}

#define LINE_ERROR (g_quark_from_static_string("avernella"))

/*
 * The one client identity every LINE request carries. Keep the version the
 * same everywhere: a request that names another version than the session's
 * other requests looks like a second, different client.
 */
#define LINE_APP_VERSION "9.7.0.3556"
#define LINE_APP_SYSTEM "WINDOWS"
#define LINE_APP_SYSTEM_VERSION "10.0.0-NT-x64"
#define LINE_APP_ID                                          \
	"DESKTOPWIN\t" LINE_APP_VERSION "\t" LINE_APP_SYSTEM \
	"\t" LINE_APP_SYSTEM_VERSION
#define LINE_APP_HEADER "x-line-application: " LINE_APP_ID
#define LINE_USER_AGENT "Line/" LINE_APP_VERSION

/*
 * LINE's language tag, as in the x-lal header and LiffViewRequest.lang:
 * the desktop locale such as th_TH or ja_JP, or en_US for C and POSIX.
 * Every request uses the same tag, as LINE's own clients do.
 */
static inline void line_language_tag(char tag[17])
{
	const char *const *names = g_get_language_names();
	const char *name = names && names[0] ? names[0] : "C";
	gsize n = strcspn(name, ".@");
	gboolean valid = n > 0 && n < 17;

	for (gsize i = 0; valid && i < n; i++)
		valid = g_ascii_isalnum(name[i]) || name[i] == '_' ||
			name[i] == '-';
	if (!valid || !g_ascii_isalpha(name[0]) || !strncmp(name, "C", n) ||
	    !strncmp(name, "POSIX", n)) {
		name = "en_US";
		n = 5;
	}
	memcpy(tag, name, n);
	tag[n] = 0;
}

enum {
	LINE_TIMEOUT = 2,
	LINE_METHOD_UNAVAILABLE = 3,
	LINE_SESSION_EXPIRED = 4,
	LINE_OBS_UNAUTHORIZED = 5,
	LINE_ASSET_NOT_FOUND = 6,
	LINE_OWN_KEY_MISSING = 7,
	/* A saved session could not reach LINE; it stays signed in. */
	LINE_RETRY = 8,
	LINE_RATE_LIMITED = 9,
	/* HTTP 401 or 403: LINE refused the request's credentials. */
	LINE_ACCESS_DENIED = 10,
	/* LINE did not accept the email address and password. */
	LINE_CREDENTIALS_REJECTED = 11,
	LINE_LETTER_SEALING_RELINK = 12,
	LINE_CONNECT_FAILED = 13
};

static inline void line_letter_sealing_relink(GError **error)
{
	g_set_error_literal(
		error, LINE_ERROR, LINE_LETTER_SEALING_RELINK,
		"Copy your draft, then sign out and pair again by QR to refresh Letter Sealing.");
}

/*
 * TalkException codes that mean LINE no longer accepts this desktop's
 * session. LINE for Android signs a linked device out on the first of
 * AUTHENTICATION_FAILED (1), NOT_AVAILABLE_USER (7) or
 * NOT_AUTHORIZED_DEVICE (8) (ac5.e and ac5.b in LINE 26.x). This client has
 * also always ended it on NOT_AUTHORIZED_SESSION (14) and NOT_AUTHENTICATED
 * (17).
 */
static inline gboolean line_auth_rejected(int code)
{
	return code == 1 || code == 7 || code == 8 || code == 14 || code == 17;
}

/*
 * TalkException codes that ask a client to slow down: EXCESSIVE_ACCESS (4),
 * CONGESTION_CONTROL (58) and SERVER_BUSY (101).
 */
static inline gboolean line_busy_code(int code)
{
	return code == 4 || code == 58 || code == 101;
}

typedef void CURL;

#define LINE_RPC_HOST "legy.line-apps.com"
#define LINE_RPC_ORIGIN "https://" LINE_RPC_HOST

/*
 * Per-host cooldowns shared by every thread and every HTTP path that reaches
 * LINE (RPCs, object storage, CDNs, albums and notes, card artwork). A 429 or
 * 503 answer sets one from Retry-After, or 30 seconds without it; until it
 * passes, requests to that host fail at once with LINE_RATE_LIMITED.
 */
int line_cooldown_seconds(const char *url);
/* Borrow the worker's locked state directory, or pass -1 before closing it. */
void line_cooldown_use_store(int dir);
/* Records a cooldown when status is 429 or 503. handle may be NULL. */
void line_cooldown_note(const char *url, CURL *handle, long status);
/* Starts or extends a cooldown for the URL's host. */
void line_cooldown_set(const char *url, int seconds);
/* Sets error to LINE_RATE_LIMITED and returns TRUE while url cools down. */
gboolean line_cooldown_check(const char *url, GError **error);

/* Linux and glibc tuning (tune.c). */
enum line_thread_role {
	LINE_THREAD_NETWORK, /* event-driven voice and network service */
	LINE_THREAD_MEDIA, /* call audio and video: tight timers */
	LINE_THREAD_BACKGROUND, /* image fetch and decode: batch scheduling */
};
void line_tune_thread(enum line_thread_role role);
/* Memory footprint (memory.c). */
void line_trim_memory(void);
void *line_vm_alloc(size_t size);
void *line_vm_resize(void *p, size_t old_size, size_t size);
void line_vm_free(void *p, size_t size);
void line_vm_discard(void *p, size_t size);
void line_vm_lazy_free(void *p, size_t size);
void line_vm_mergeable(void *p, size_t size);
enum line_pageout {
	LINE_PAGEOUT_FILES = 1,
	LINE_PAGEOUT_ANON = 2,
};
gboolean line_memory_swap_in_ram(void);
/* Thread stack sizes for line_thread_new(). */
#define LINE_STACK_SMALL (128 * 1024) /* polling, waiting, small reads */
#define LINE_STACK_DBUS (256 * 1024) /* GDBus calls and services */
#define LINE_STACK_NETWORK (512 * 1024) /* curl, OpenSSL, JSON, Thrift */
#define LINE_STACK_MEDIA (1024 * 1024) /* codecs, call audio and video */
GThread *line_thread_new(const char *name, GThreadFunc func, gpointer data,
			 gsize stack, GError **error);
size_t line_memory_pageout(unsigned int what, const char *const *names);
int line_memory_pressure_open(void);
gboolean line_memory_pressure_due(void);
void line_memory_debug_start(const char *role);
void line_memory_report(const char *why);
int line_memory_signal_fd(void);
void line_memory_signal_read(int fd);
void line_memory_signal_report(void);
/*
 * Aggressive libcurl defaults: HTTP/2, TCP Fast Open, keepalive and, when
 * 'pooled', process-wide DNS and TLS session caches. FALSE if TLS security
 * options could not be set.
 */
gboolean line_curl_tune(CURL *handle, gboolean pooled);
/* curl_global_init once per process; FALSE if it failed. */
gboolean line_curl_global(void);
/* curl_slist_free_all() for request headers, wiping each line first. */
struct curl_slist;
void line_curl_headers_free(struct curl_slist *headers);
/* Frees the calling thread's HTTPS handle. */
void line_transport_release(void);
void line_emit(J *packet);
void line_event(const char *event, const char *key, const char *value);
gboolean line_pair(Line *s, GError **error);
#define LINE_CREDENTIAL_LIMIT 255
#define LINE_CREDENTIAL_FD 3
struct line_credentials {
	char email[LINE_CREDENTIAL_LIMIT + 1];
	char password[LINE_CREDENTIAL_LIMIT + 1];
};
gboolean line_password_login(Line *s, const char *email, char *password,
			     GError **error);
