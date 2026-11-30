// SPDX-License-Identifier: GPL-3.0-or-later
#include "media.h"
#include "media_crypto.h"
#include "media_io.h"
#include "messaging.h"
#include "obs_http.h"
#include "sealing.h"
#include "square.h"
#include <errno.h>
#include <fcntl.h>
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void media_error(GError **error, const char *message)
{
	g_set_error_literal(error, LINE_ERROR, 1, message);
}

static const char *media_namespace(int type)
{
	switch (type) {
	case LINE_MEDIA_IMAGE:
		return "emi";
	case LINE_MEDIA_VIDEO:
		return "emv";
	case LINE_MEDIA_AUDIO:
		return "ema";
	case LINE_MEDIA_FILE:
		return "emf";
	default:
		return NULL;
	}
}

static GBytes *read_attachment(const char *path, GError **error)
{
	if (!path || !*path) {
		media_error(error, "Choose a file to send.");
		return NULL;
	}
	/*
	 * Prefer the read-only FD passed by the UI over SCM_RIGHTS so the
	 * Landlock-confined worker never needs open() access to $HOME.
	 */
	int fd = line_media_take_staged_fd();

	if (fd < 0)
		fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);

	if (fd < 0) {
		g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
			    "Could not open the attachment: %s.",
			    g_strerror(errno));
		return NULL;
	}
	struct stat st;

	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
	    st.st_size > LINE_MEDIA_LIMIT) {
		close(fd);
		media_error(error,
			    "Choose a nonempty regular file of up to 64 MiB.");
		return NULL;
	}
	gsize size = (gsize)st.st_size;

	g_autofree guint8 *buf = g_malloc(size);
	gsize used = 0;

	while (used < size) {
		ssize_t n = read(fd, buf + used, size - used);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		used += (gsize)n;
	}
	guint8 trailing;
	ssize_t extra;

	do {
		extra = read(fd, &trailing, 1);
	} while (extra < 0 && errno == EINTR);
	close(fd);
	if (used != size || extra != 0) {
		media_error(
			error,
			"The attachment changed or could not be read completely.");
		return NULL;
	}
	return g_bytes_new_take(g_steal_pointer(&buf), size);
}

static const char *image_format(GBytes *bytes)
{
	gsize size;
	const guint8 *data = g_bytes_get_data(bytes, &size);

	if (size >= 8 && !memcmp(data, "\211PNG\r\n\032\n", 8))
		return "png";
	if (size >= 3 && !memcmp(data, "\xff\xd8\xff", 3))
		return "jpg";
	if (size >= 6 &&
	    (!memcmp(data, "GIF89a", 6) || !memcmp(data, "GIF87a", 6)))
		return "gif";
	if (size >= 12 && !memcmp(data, "RIFF", 4) &&
	    !memcmp(data + 8, "WEBP", 4))
		return "webp";
	return NULL;
}

static J *image_info(GBytes *image, const char *format)
{
	gsize n;
	const guint8 *p = g_bytes_get_data(image, &n);
	J *info = obj();

	json_object_object_add(info, "category",
			       json_object_new_string("original"));
	json_object_object_add(info, "fileSize",
			       json_object_new_int64((gint64)n));
	json_object_object_add(info, "extension",
			       json_object_new_string(format));
	if (!strcmp(format, "gif"))
		json_object_object_add(info, "animated",
				       json_object_new_boolean(TRUE));
	if (!strcmp(format, "png") && n >= 24 && !memcmp(p + 12, "IHDR", 4)) {
		guint32 width, height;

		memcpy(&width, p + 16, 4);
		memcpy(&height, p + 20, 4);
		json_object_object_add(
			info, "width",
			json_object_new_int64(GUINT32_FROM_BE(width)));
		json_object_object_add(
			info, "height",
			json_object_new_int64(GUINT32_FROM_BE(height)));
	}
	return info;
}

static guint32 load_be32(const guint8 *p)
{
	guint32 value;

	memcpy(&value, p, sizeof(value));
	return GUINT32_FROM_BE(value);
}

static guint64 load_be64(const guint8 *p)
{
	guint64 value;

	memcpy(&value, p, sizeof(value));
	return GUINT64_FROM_BE(value);
}

struct mp4_box {
	const guint8 *type, *data;
	gsize len;
};

static gboolean next_box(const guint8 **cursor, gsize *remaining,
			 struct mp4_box *box)
{
	const guint8 *data = *cursor;
	gsize header = 8;
	guint64 size;

	if (*remaining < header)
		return FALSE;
	size = load_be32(data);
	if (size == 1) {
		header = 16;
		if (*remaining < header)
			return FALSE;
		size = load_be64(data + 8);
	} else if (!size) {
		size = *remaining;
	}
	if (size < header || size > *remaining)
		return FALSE;
	box->type = data + 4;
	box->data = data + header;
	box->len = size - header;
	*cursor += size;
	*remaining -= size;
	return TRUE;
}

static const guint8 *find_box(const guint8 *data, gsize *length,
			      const char *fourcc)
{
	gsize remaining = *length;
	struct mp4_box box;

	for (guint i = 0; i < 65536 && next_box(&data, &remaining, &box); i++) {
		if (!memcmp(box.type, fourcc, 4)) {
			*length = box.len;
			return box.data;
		}
	}
	return NULL;
}

static gboolean has_video_track(const guint8 *data, gsize len)
{
	struct mp4_box track;

	for (guint i = 0; i < 65536 && next_box(&data, &len, &track); i++) {
		if (memcmp(track.type, "trak", 4))
			continue;
		gsize n = track.len;
		const guint8 *mdia = find_box(track.data, &n, "mdia");
		const guint8 *hdlr = mdia ? find_box(mdia, &n, "hdlr") : NULL;

		if (hdlr && n >= 12 && !memcmp(hdlr + 8, "vide", 4))
			return TRUE;
	}
	return FALSE;
}

static gboolean mp4_video(GBytes *bytes)
{
	gsize remaining;
	const guint8 *data = g_bytes_get_data(bytes, &remaining);
	gboolean ftyp = FALSE, video = FALSE, mdat = FALSE;
	struct mp4_box box;

	for (guint i = 0; i < 65536 && next_box(&data, &remaining, &box); i++) {
		if (!memcmp(box.type, "ftyp", 4))
			ftyp = box.len >= 8 && !(box.len % 4);
		else if (!memcmp(box.type, "moov", 4))
			video = has_video_track(box.data, box.len);
		else if (!memcmp(box.type, "mdat", 4))
			mdat |= box.len > 0;
	}
	return !remaining && ftyp && video && mdat;
}

/*
 * The first sample description of a track names its codec: version and
 * flags, the entry count, then the entry's size and format.
 */
static const guint8 *track_codec(const guint8 *mdia, gsize len,
				 const guint8 **handler)
{
	gsize n = len;
	const guint8 *hdlr = find_box(mdia, &n, "hdlr");

	if (!hdlr || n < 12)
		return NULL;
	*handler = hdlr + 8;
	n = len;
	const guint8 *minf = find_box(mdia, &n, "minf");
	const guint8 *stbl = minf ? find_box(minf, &n, "stbl") : NULL;
	const guint8 *stsd = stbl ? find_box(stbl, &n, "stsd") : NULL;

	return stsd && n >= 16 ? stsd + 12 : NULL;
}

/* The track header's display size, in 16.16 fixed point. */
static void track_size(const guint8 *trak, gsize len, J *info)
{
	const guint8 *tkhd = find_box(trak, &len, "tkhd");
	gsize at = tkhd && tkhd[0] == 1 ? 88 : 76;

	if (!tkhd || len < at + 8)
		return;
	guint32 width = load_be32(tkhd + at) >> 16;
	guint32 height = load_be32(tkhd + at + 4) >> 16;

	if (width && height && width <= 16384 && height <= 16384) {
		json_object_object_add(info, "width",
				       json_object_new_int64(width));
		json_object_object_add(info, "height",
				       json_object_new_int64(height));
	}
}

/*
 * LINE plays H.264 video with AAC sound, or none, as a video message.
 * Returns the video's MEDIA_CONTENT_INFO, or NULL for any other codec
 * (HEVC, AV1, VP9, MPEG-4 Part 2, Opus), which then goes as a file that
 * every client can save and open.
 */
static J *h264_video_info(GBytes *video, gsize size)
{
	g_autoptr(J) info = NULL;
	gsize len;
	const guint8 *data = g_bytes_get_data(video, &len);
	const guint8 *moov = find_box(data, &len, "moov");
	struct mp4_box trak;

	if (!moov)
		return NULL;
	for (guint i = 0; i < 65536 && next_box(&moov, &len, &trak); i++) {
		gsize n = trak.len;
		const guint8 *mdia = memcmp(trak.type, "trak", 4) ?
					     NULL :
					     find_box(trak.data, &n, "mdia");
		const guint8 *handler = NULL;
		const guint8 *codec = mdia ? track_codec(mdia, n, &handler) :
					     NULL;

		if (!handler)
			continue;
		if (!memcmp(handler, "soun", 4) &&
		    (!codec || memcmp(codec, "mp4a", 4)))
			return NULL;
		if (memcmp(handler, "vide", 4))
			continue;
		if (info || !codec ||
		    (memcmp(codec, "avc1", 4) && memcmp(codec, "avc3", 4)))
			return NULL;
		info = obj();
		json_object_object_add(info, "category",
				       json_object_new_string("original"));
		json_object_object_add(info, "fileSize",
				       json_object_new_int64((gint64)size));
		json_object_object_add(info, "extension",
				       json_object_new_string("mp4"));
		json_object_object_add(info, "animated",
				       json_object_new_boolean(FALSE));
		track_size(trak.data, trak.len, info);
	}
	return g_steal_pointer(&info);
}

/* MP4 and QuickTime store the movie timebase in the top-level moov/mvhd. */
static guint64 video_duration(GBytes *video)
{
	gsize len;
	const guint8 *data = g_bytes_get_data(video, &len);
	const guint8 *moov = find_box(data, &len, "moov");
	const guint8 *mvhd = moov ? find_box(moov, &len, "mvhd") : NULL;
	guint64 duration;
	guint32 scale;

	if (mvhd && len >= 20 && mvhd[0] == 0) {
		scale = load_be32(mvhd + 12);
		duration = load_be32(mvhd + 16);
		if (duration == G_MAXUINT32)
			return 0;
	} else if (mvhd && len >= 32 && mvhd[0] == 1) {
		scale = load_be32(mvhd + 20);
		duration = load_be64(mvhd + 24);
		if (duration == G_MAXUINT64)
			return 0;
	} else {
		return 0;
	}
	/* Match the protocol's positive, effectively integral millisecond field. */
	const guint64 limit = (G_GUINT64_CONSTANT(1) << 53) - 1;

	if (!scale || duration / scale > limit / 1000)
		return 0;
	guint64 millis = duration / scale * 1000 +
			 (duration % scale * 1000 + scale / 2) / scale;

	return millis <= limit ? millis : 0;
}

static J *material_payload(const guint8 material[32], int type,
			   const char *basename)
{
	char *b64 = g_base64_encode(material, 32);
	J *payload = obj();

	json_object_object_add(payload, "keyMaterial",
			       json_object_new_string(b64));
	OPENSSL_cleanse(b64, strlen(b64));
	g_free(b64);
	if (type == LINE_MEDIA_FILE)
		json_object_object_add(payload, "fileName",
				       json_object_new_string(basename));
	return payload;
}

/*
 * Consumes its input buffer. A video message needs a JPEG poster, which
 * LINE's clients show before playing it; a video without one, or in a
 * codec LINE does not play, is sent as a file instead.
 */
static J *send_attachment_bytes(Line *s, const char *chat, GBytes *bytes,
				const char *filename, int type, GBytes *poster,
				GError **error)
{
	g_autoptr(GBytes) original = bytes;
	g_autoptr(J) video_info = NULL;
	gboolean as_file = FALSE;

	if (type == LINE_MEDIA_VIDEO) {
		const char *format = poster ? image_format(poster) : NULL;

		video_info =
			h264_video_info(original, g_bytes_get_size(original));
		if (!video_info || !video_duration(original) ||
		    g_strcmp0(format, "jpg") ||
		    g_bytes_get_size(poster) > LINE_MEDIA_PREVIEW_LIMIT) {
			g_clear_pointer(&video_info, json_object_put);
			type = LINE_MEDIA_FILE;
			as_file = TRUE;
		}
	}
	const char *sid = media_namespace(type);

	if (!sid || !chat || !*chat || !strchr("uc", chat[0]) || s->seq < 0 ||
	    s->seq >= G_MAXINT32) {
		media_error(
			error,
			"Select a direct or group conversation that supports encrypted attachments.");
		return NULL;
	}
	gsize size = g_bytes_get_size(original);
	guint64 duration = type == LINE_MEDIA_VIDEO ? video_duration(original) :
						      0;
	const char *format = type == LINE_MEDIA_IMAGE ? image_format(original) :
							NULL;
	if (type == LINE_MEDIA_IMAGE && !format) {
		media_error(error, "Choose a JPEG, PNG, GIF or WebP image.");
		return NULL;
	}
	const char *basename = line_safe_filename(filename) ? filename :
							      "attachment";
	guint8 material[32];

	if (RAND_bytes(material, 32) != 1) {
		media_error(error, "Could not generate an attachment key.");
		return NULL;
	}
	g_autoptr(J) payload = material_payload(material, type, basename);
	/*
	 * Negotiate and seal before sending bytes to OBS. Uploads do not grant
	 * recipients access to either the key or the object until sendMessage.
	 */
	g_autoptr(J) chunks = line_seal_payload(s, chat, type, payload, error);
	if (!chunks) {
		OPENSSL_cleanse(material, 32);
		return NULL;
	}
	g_autoptr(J) info = format ? image_info(original, format) :
				     g_steal_pointer(&video_info);
	g_autoptr(GBytes) hashes = NULL;
	g_autoptr(GBytes) encrypted = line_media_encrypt(
		g_steal_pointer(&original), material,
		type == LINE_MEDIA_VIDEO ? &hashes : NULL, error);
	/*
	 * LINE decrypts the poster with the message's own key, as Avernella
	 * does when it receives one. Both share a keystream, so LINE's servers
	 * could combine the two ciphertexts; the poster then reveals as much
	 * as the start of the video already does to anyone who has the key.
	 */
	g_autoptr(GBytes) sealed_poster =
		encrypted && type == LINE_MEDIA_VIDEO ?
			line_media_encrypt(g_bytes_ref(poster), material, NULL,
					   error) :
			NULL;
	OPENSSL_cleanse(material, 32);
	if (!encrypted || (type == LINE_MEDIA_VIDEO && !sealed_poster))
		return NULL;
	g_autoptr(LineSecret) token = line_obs_token(s, error);

	if (!token)
		return NULL;
	g_autofree char *uuid = g_uuid_string_random();
	g_autofree char *request_id = g_strconcat("reqid-", uuid, NULL);
	const char *extension = format			 ? format :
				type == LINE_MEDIA_VIDEO ? "mp4" :
				type == LINE_MEDIA_AUDIO ? "m4a" :
							   "bin";
	g_autofree char *upload_name =
		g_strdup_printf("%s.%s", uuid, extension);
	/* LINE's apps give up on a video stored as an octet stream. */
	g_autofree char *oid = line_obs_upload_typed(
		token, sid, request_id, upload_name,
		type == LINE_MEDIA_VIDEO ? "video/mp4" : NULL, encrypted,
		error);
	if (!oid)
		return NULL;
	/*
	 * An image is its own preview: its ciphertext is reused, so no second
	 * plaintext shares its keystream. A video gets its poster, and the
	 * digests of its 128 KiB chunks.
	 */
	GBytes *preview = format ? encrypted : sealed_poster;

	if (preview) {
		g_autofree char *side_id =
			g_strconcat(oid, "__ud-preview", NULL);
		g_autofree char *stored = line_obs_upload(
			token, sid, side_id, "preview.jpg", preview, error);
		if (!stored)
			return NULL;
	}
	if (hashes) {
		g_autofree char *side_id = g_strconcat(oid, "__ud-hash", NULL);
		g_autofree char *stored = line_obs_upload(
			token, sid, side_id, "hash", hashes, error);
		if (!stored)
			return NULL;
	}
	g_autoptr(J) meta = obj();
	g_autofree char *size_str = g_strdup_printf("%zu", size);

	json_object_object_add(meta, "SID", json_object_new_string(sid));
	json_object_object_add(meta, "OID", json_object_new_string(oid));
	json_object_object_add(meta, "FILE_SIZE",
			       json_object_new_string(size_str));
	if (duration) {
		g_autofree char *millis =
			g_strdup_printf("%" G_GUINT64_FORMAT, duration);

		json_object_object_add(meta, "DURATION",
				       json_object_new_string(millis));
	}
	json_object_object_add(meta, "e2eeVersion",
			       json_object_new_string("2"));
	/*
	 * The LINE app marks an encrypted video like this and sends no
	 * MEDIA_CONTENT_INFO for it; its players refuse a video message that
	 * describes itself like a picture.
	 */
	if (type == LINE_MEDIA_VIDEO) {
		json_object_object_add(meta, "e2eeMark",
				       json_object_new_string("2"));
		json_object_object_add(meta, "contentType",
				       json_object_new_string("2"));
		g_clear_pointer(&info, json_object_put);
	}
	if (info)
		json_object_object_add(
			meta, "MEDIA_CONTENT_INFO",
			json_object_new_string(json_object_to_json_string_ext(
				info, JSON_C_TO_STRING_PLAIN)));
	J *ack = line_send_sealed(s, chat, type, meta, chunks, NULL, error);

	/* The window says so when a video had to go as a file. */
	if (ack && as_file)
		json_object_object_add(ack, "sentAsFile",
				       json_object_new_boolean(TRUE));
	return ack;
}

J *line_send_attachment(Line *s, const char *chat, const char *path, int type,
			GBytes *poster, GError **error)
{
	GBytes *original = read_attachment(path, error);

	if (!original)
		return NULL;
	g_autofree char *basename = g_path_get_basename(path);

	return send_attachment_bytes(s, chat, original, basename, type, poster,
				     error);
}

J *line_forward_attachment(Line *s, const char *chat, J *message,
			   GError **error)
{
	int type = json_object_get_int(field(message, "15"));
	g_autofree char *name = NULL;

	if (type == LINE_MEDIA_FILE) {
		name = line_attachment_filename(s, message, error);
		if (!name)
			return NULL;
	}
	GBytes *bytes = line_download_attachment(s, message, error);

	if (!bytes)
		return NULL;
	/* A forwarded video keeps its poster; without one it goes as a file. */
	g_autoptr(GBytes) poster =
		type == LINE_MEDIA_VIDEO ?
			line_download_video_preview(s, message, NULL) :
			NULL;

	if (type == LINE_MEDIA_VIDEO && !name)
		name = g_strdup("video.mp4");
	return send_attachment_bytes(s, chat, bytes, name, type, poster, error);
}

static const char *square_media_type(int type)
{
	switch (type) {
	case LINE_MEDIA_IMAGE:
		return "IMAGE";
	case LINE_MEDIA_VIDEO:
		return "VIDEO";
	case LINE_MEDIA_AUDIO:
		return "AUDIO";
	case LINE_MEDIA_FILE:
		return "FILE";
	default:
		return NULL;
	}
}

/*
 * Consumes its input buffer. Sends plaintext media in an OpenChat via OBS V1
 * (/r/g2/m/reqseq), where OBS creates and delivers the message and returns the
 * message ID in x-obs-oid.
 */
static J *send_square_attachment_bytes(Line *s, const char *chat,
				       const char *my_member_id, GBytes *bytes,
				       const char *filename, int type,
				       gint32 seq, GError **error)
{
	(void)my_member_id;
	g_autoptr(GBytes) original = bytes;
	const char *mtype = square_media_type(type);

	if (!mtype || !line_is_square_chat(chat) || seq <= 0) {
		media_error(error, "Select an OpenChat conversation.");
		return NULL;
	}
	guint64 duration = type == LINE_MEDIA_VIDEO ? video_duration(original) :
						      0;
	const char *format = type == LINE_MEDIA_IMAGE ? image_format(original) :
							NULL;
	if (type == LINE_MEDIA_IMAGE && !format) {
		media_error(error, "Choose a JPEG, PNG, GIF or WebP image.");
		return NULL;
	}
	const char *basename = line_safe_filename(filename) ? filename :
							      "attachment";
	g_autofree char *upload_name =
		type == LINE_MEDIA_FILE ?
			g_strdup(basename) :
			g_strdup_printf("%s.%s",
					format			 ? "image" :
					type == LINE_MEDIA_VIDEO ? "video" :
								   "audio",
					format			 ? format :
					type == LINE_MEDIA_VIDEO ? "mp4" :
								   "m4a");
	g_autoptr(GError) failure = NULL;
	g_autofree char *oid = NULL;

	for (int i = 0; i < 2; i++) {
		g_autoptr(LineSecret) token = line_obs_token(s, &failure);

		if (!token)
			break;
		oid = line_obs_upload_square(token, chat, seq, upload_name,
					     mtype, duration, original,
					     &failure);
		if (oid)
			break;
		if (i || !g_error_matches(failure, LINE_ERROR,
					  LINE_OBS_UNAUTHORIZED))
			break;
		g_clear_error(&failure);
		line_secret_set(&s->obs_token, NULL);
		s->obs_until = 0;
	}
	if (!oid) {
		if (failure)
			g_propagate_error(error, g_steal_pointer(&failure));
		return NULL;
	}
	J *receipt = obj();

	json_object_object_add(receipt, "id", json_object_new_string(oid));
	json_object_object_add(receipt, "sentAt",
			       json_object_new_int64(g_get_real_time() / 1000));
	return receipt;
}

J *line_send_square_attachment(Line *s, const char *chat,
			       const char *my_member_id, const char *path,
			       int type, gint32 seq, GError **error)
{
	GBytes *original = read_attachment(path, error);

	if (!original)
		return NULL;
	g_autofree char *basename = g_path_get_basename(path);

	return send_square_attachment_bytes(s, chat, my_member_id, original,
					    basename, type, seq, error);
}

J *line_forward_square_attachment(Line *s, const char *chat,
				  const char *my_member_id, J *message,
				  gint32 seq, GError **error)
{
	int type = json_object_get_int(field(message, "15"));
	g_autofree char *name = NULL;

	if (type == LINE_MEDIA_FILE) {
		name = line_attachment_filename(s, message, error);
		if (!name)
			return NULL;
	}
	GBytes *bytes = line_download_attachment(s, message, error);

	if (!bytes)
		return NULL;
	return send_square_attachment_bytes(s, chat, my_member_id, bytes, name,
					    type, seq, error);
}

J *line_send_image(Line *s, const char *chat, const char *path, GError **error)
{
	return line_send_attachment(s, chat, path, LINE_MEDIA_IMAGE, NULL,
				    error);
}

J *line_send_file(Line *s, const char *chat, const char *path, GError **error)
{
	return line_send_attachment(s, chat, path, LINE_MEDIA_FILE, NULL,
				    error);
}

static J *open_attachment(Line *s, J *message, GError **error)
{
	int type = json_object_get_int(field(message, "15"));
	const char *sid = media_namespace(type);
	J *meta = field(message, "18");

	if (!sid || (g_strcmp0(strfield(meta, "SID"), sid) &&
		     (type != LINE_MEDIA_VIDEO ||
		      json_object_object_get_ex(meta, "SID", NULL)))) {
		media_error(
			error,
			"This attachment does not use a supported Letter Sealing envelope.");
		return NULL;
	}
	return line_open_payload(s, message, type, error);
}

/*
 * A legacy talk object uses the message ID as its object ID. Select this
 * representation only from the original envelope, before any cryptography.
 */
static gboolean plain_attachment(J *message)
{
	J *v = field(message, "15"), *meta = field(message, "18");

	if (!json_object_is_type(v, json_type_int) ||
	    !media_namespace(json_object_get_int(v)))
		return FALSE;
	J *chunks = NULL;

	if (json_object_object_get_ex(message, "20", &chunks) &&
	    (!json_object_is_type(chunks, json_type_array) ||
	     json_object_array_length(chunks)))
		return FALSE;
	if (json_object_object_get_ex(message, "18", &meta)) {
		if (!json_object_is_type(meta, json_type_object))
			return FALSE;
		json_object_object_foreach(meta, name, value) {
			(void)value;
			if (!g_ascii_strncasecmp(name, "e2ee", 4) ||
			    !g_ascii_strcasecmp(name, "SID") ||
			    !g_ascii_strcasecmp(name, "OID") ||
			    !g_ascii_strcasecmp(name, "keyMaterial"))
				return FALSE;
		}
	}
	const char *id = strfield(message, "4");

	return id && *id && strlen(id) <= 31 &&
	       strlen(id) == (size_t)json_object_get_string_len(
				     field(message, "4")) &&
	       id[strspn(id, "0123456789")] == 0;
}

static GBytes *download_object(Line *s, const char *sid, const char *oid,
			       const char *id, GError **error)
{
	g_autoptr(GError) failure = NULL;

	for (int i = 0; i < 2; i++) {
		g_autoptr(LineSecret) token = line_obs_token(s, &failure);

		if (!token)
			break;
		GBytes *bytes =
			line_obs_download(token, sid, oid, id, &failure);

		if (bytes)
			return bytes;
		if (i || !g_error_matches(failure, LINE_ERROR,
					  LINE_OBS_UNAUTHORIZED))
			break;
		/* The OBS token may have been invalidated ahead of its local TTL. */
		g_clear_error(&failure);
		line_secret_set(&s->obs_token, NULL);
		s->obs_until = 0;
	}
	if (failure)
		g_propagate_error(error, g_steal_pointer(&failure));
	return NULL;
}

struct video_reference {
	const char *id, *sid, *oid, *pop, *url;
	gboolean square, sealed;
};

static const char *media_string(J *record, const char *key)
{
	const char *str = strfield(record, key);

	if (!str || !*str ||
	    strlen(str) !=
		    (size_t)json_object_get_string_len(field(record, key)))
		return NULL;
	return str;
}

static gboolean parse_video_reference(J *message, gboolean preview,
				      struct video_reference *ref,
				      GError **error)
{
	J *meta = NULL, *chunks = NULL;
	J *type = field(message, "15");
	const char *sid;

	if (!json_object_is_type(type, json_type_int) ||
	    json_object_get_int(type) != LINE_MEDIA_VIDEO) {
		media_error(error, "The selected message is not a video.");
		return FALSE;
	}
	ref->id = media_string(message, "4");
	if (!ref->id || strlen(ref->id) > 24 ||
	    ref->id[strspn(ref->id, "0123456789")] ||
	    (json_object_object_get_ex(message, "18", &meta) &&
	     !json_object_is_type(meta, json_type_object)) ||
	    (json_object_object_get_ex(message, "20", &chunks) &&
	     !json_object_is_type(chunks, json_type_array)))
		goto invalid;
	ref->sealed = chunks && json_object_array_length(chunks) > 0;
	ref->square = line_is_square_chat(media_string(message, "2"));
	sid = media_string(meta, "SID");
	ref->sealed |= !g_strcmp0(sid, "emv");
	if (meta) {
		json_object_object_foreach(meta, key, value) {
			(void)value;
			if (!g_ascii_strncasecmp(key, "e2ee", 4) ||
			    !g_ascii_strcasecmp(key, "keyMaterial"))
				ref->sealed = TRUE;
		}
	}
	ref->sid = ref->sealed ? "emv" : "m";
	if (json_object_object_get_ex(meta, "SID", NULL) &&
	    g_strcmp0(sid, ref->sid))
		goto invalid;
	ref->oid = media_string(meta, "OID");
	if (!ref->oid && json_object_object_get_ex(meta, "OID", NULL))
		goto invalid;
	ref->pop = media_string(meta, "OBS_POP");
	ref->url = media_string(meta, preview ? "PREVIEW_URL" : "DOWNLOAD_URL");
	return TRUE;

invalid:
	media_error(error, "The video has an invalid LINE media reference.");
	return FALSE;
}

static GBytes *download_video_object(Line *s, const struct video_reference *ref,
				     gboolean preview, GError **error)
{
	g_autoptr(GError) failure = NULL;

	for (int i = 0; i < 2; i++) {
		g_autoptr(LineSecret) token = line_obs_token(s, &failure);

		if (!token)
			break;
		GBytes *bytes = line_obs_download_video(
			token, s->mid, ref->sid, ref->oid, ref->id, ref->pop,
			ref->url, ref->square, preview, &failure);

		if (bytes)
			return bytes;
		if (i || !g_error_matches(failure, LINE_ERROR,
					  LINE_OBS_UNAUTHORIZED))
			break;
		line_secret_set(&s->obs_token, NULL);
		s->obs_until = 0;
		g_clear_error(&failure);
	}
	if (failure)
		g_propagate_error(error, g_steal_pointer(&failure));
	return NULL;
}

static GBytes *download_sealed_video(Line *s,
				     const struct video_reference *video,
				     J *payload, gboolean preview,
				     GError **error)
{
	struct video_reference route = *video;
	const char *sealed_oid = media_string(payload, "OID");

	/* An object ID inside the authenticated envelope takes precedence. */
	if (json_object_object_get_ex(payload, "OID", NULL)) {
		if (!sealed_oid ||
		    (route.oid && strcmp(route.oid, sealed_oid))) {
			media_error(
				error,
				"The video's encrypted object ID does not match.");
			return NULL;
		}
		route.oid = sealed_oid;
	}
	if (!route.oid && !route.url) {
		media_error(error,
			    "The encrypted video has no LINE media reference.");
		return NULL;
	}
	return download_video_object(s, &route, preview, error);
}

static GBytes *download_sealed_object(Line *s, J *message,
				      const struct video_reference *video,
				      gboolean preview, GError **error)
{
	g_autoptr(J) payload = open_attachment(s, message, error);
	if (!payload)
		return NULL;
	J *meta = field(message, "18");
	guint64 size = preview ? 0 : line_message_file_size(meta);
	const char *encoded = media_string(payload, "keyMaterial");
	gsize len = 0;

	g_autofree guint8 *key = NULL;

	GBytes *result = NULL;
	gboolean valid = FALSE;

	if (encoded && strlen(encoded) == 44) {
		key = g_base64_decode(encoded, &len);
		g_autoptr(LineSecret) roundtrip = g_base64_encode(key, len);

		valid = len == 32 && !strcmp(encoded, roundtrip);
	}
	line_secret_json_wipe(field(payload, "keyMaterial"));
	if (!valid) {
		media_error(error,
			    "The message has an invalid attachment key.");
		goto done;
	}

	if (!preview && json_object_object_get_ex(meta, "FILE_SIZE", NULL) &&
	    (!size || size > LINE_MEDIA_LIMIT)) {
		media_error(error, "Invalid encrypted attachment size.");
		goto done;
	}
	enum line_media_object object = preview ? LINE_MEDIA_VIDEO_POSTER :
					video	? LINE_MEDIA_VIDEO_BODY :
						  LINE_MEDIA_BODY;
	GBytes *bytes = video ? download_sealed_video(s, video, payload,
						      preview, error) :
				download_object(s, strfield(meta, "SID"),
						strfield(meta, "OID"),
						strfield(message, "4"), error);

	if (bytes)
		result = line_media_decrypt(bytes, key, object, size, error);
done:
	if (key)
		OPENSSL_cleanse(key, len);
	return result;
}

static gboolean want_original_image(J *message)
{
	if (json_object_get_int(field(message, "15")) != LINE_MEDIA_IMAGE)
		return FALSE;
	J *meta = field(message, "18");

	if (!meta)
		return FALSE;
	const char *info = strfield(meta, "MEDIA_CONTENT_INFO");

	if (!info)
		info = strfield(meta, "OBS_CONTENT_INFO");
	if (info &&
	    (strstr(info, "\"gif\"") || strstr(info, "\"GIF\"") ||
	     strstr(info, "\"animated\":true") || strstr(info, "\"original\"")))
		return TRUE;
	return !g_strcmp0(strfield(meta, "IS_SEND_ORIGINAL_IMAGE"), "true") ||
	       strfield(meta, "OBS_POP") != NULL;
}

static GBytes *download_square_object(Line *s, const char *id,
				      gboolean original, GError **error)
{
	g_autoptr(GError) failure = NULL;

	for (int i = 0; i < 2; i++) {
		g_autoptr(LineSecret) token = line_obs_token(s, &failure);

		if (!token)
			break;
		GBytes *bytes =
			original ?
				line_obs_download_square_original(token, id,
								  &failure) :
				line_obs_download_square(token, id, &failure);

		if (bytes)
			return bytes;
		if (i || !g_error_matches(failure, LINE_ERROR,
					  LINE_OBS_UNAUTHORIZED))
			break;
		g_clear_error(&failure);
		line_secret_set(&s->obs_token, NULL);
		s->obs_until = 0;
	}
	if (failure)
		g_propagate_error(error, g_steal_pointer(&failure));
	return NULL;
}

static GBytes *download_talk_original(Line *s, const char *id, GError **error)
{
	g_autoptr(GError) failure = NULL;

	for (int i = 0; i < 2; i++) {
		g_autoptr(LineSecret) token = line_obs_token(s, &failure);

		if (!token)
			break;
		GBytes *bytes = line_obs_download_original(token, "m", id, id,
							   &failure);

		if (bytes)
			return bytes;
		if (i || !g_error_matches(failure, LINE_ERROR,
					  LINE_OBS_UNAUTHORIZED))
			break;
		g_clear_error(&failure);
		line_secret_set(&s->obs_token, NULL);
		s->obs_until = 0;
	}
	if (failure)
		g_propagate_error(error, g_steal_pointer(&failure));
	return NULL;
}

static GBytes *download_video_bytes(Line *s, J *message, gboolean preview,
				    GError **error)
{
	struct video_reference ref;

	if (!parse_video_reference(message, preview, &ref, error))
		return NULL;
	g_autoptr(GBytes) bytes =
		ref.sealed ? download_sealed_object(s, message, &ref, preview,
						    error) :
			     download_video_object(s, &ref, preview, error);
	gsize limit = preview ? LINE_MEDIA_PREVIEW_LIMIT : LINE_MEDIA_LIMIT;

	if (bytes &&
	    (!g_bytes_get_size(bytes) || g_bytes_get_size(bytes) > limit)) {
		media_error(error,
			    "The downloaded video object has an invalid size.");
		return NULL;
	}
	return g_steal_pointer(&bytes);
}

GBytes *line_download_attachment(Line *s, J *message, GError **error)
{
	if (json_object_get_int(field(message, "15")) == LINE_MEDIA_VIDEO)
		return download_video_bytes(s, message, FALSE, error);
	if (!plain_attachment(message))
		return download_sealed_object(s, message, NULL, FALSE, error);
	const char *id = strfield(message, "4");
	const char *to = strfield(message, "2");
	gboolean square = line_is_square_chat(to);

	g_autoptr(GBytes) bytes = NULL;

	if (want_original_image(message)) {
		g_autoptr(GError) ignored = NULL;

		bytes = square ? download_square_object(s, id, TRUE, &ignored) :
				 download_talk_original(s, id, &ignored);
	}
	if (!bytes)
		bytes = square ? download_square_object(s, id, FALSE, error) :
				 download_object(s, "m", id, id, error);

	if (bytes && (!g_bytes_get_size(bytes) ||
		      g_bytes_get_size(bytes) > LINE_MEDIA_LIMIT)) {
		media_error(error, "Unsupported attachment size.");
		return NULL;
	}
	return g_steal_pointer(&bytes);
}

GBytes *line_download_video_preview(Line *s, J *message, GError **error)
{
	g_autoptr(GBytes) preview =
		download_video_bytes(s, message, TRUE, error);

	if (preview && !image_format(preview)) {
		media_error(error,
			    "LINE has no supported thumbnail for this video.");
		return NULL;
	}
	return g_steal_pointer(&preview);
}

GBytes *line_download_video(Line *s, J *message, GError **error)
{
	g_autoptr(GBytes) bytes =
		download_video_bytes(s, message, FALSE, error);

	if (bytes && !mp4_video(bytes)) {
		media_error(error, "LINE did not return a complete MP4 video.");
		return NULL;
	}
	return g_steal_pointer(&bytes);
}

GBytes *line_download_image(Line *s, J *message, GError **error)
{
	if (json_object_get_int(field(message, "15")) != LINE_MEDIA_IMAGE) {
		media_error(error, "The selected message is not an image.");
		return NULL;
	}
	return line_download_attachment(s, message, error);
}

char *line_attachment_filename(Line *s, J *message, GError **error)
{
	if (plain_attachment(message)) {
		J *meta = field(message, "18");
		const char *name = strfield(meta, "FILE_NAME");

		return g_strdup(
			name &&
					strlen(name) ==
						(size_t)json_object_get_string_len(
							field(meta,
							      "FILE_NAME")) &&
					line_received_filename(name) ?
				name :
				"attachment");
	}
	g_autoptr(J) payload = open_attachment(s, message, error);
	if (!payload)
		return NULL;
	const char *name = strfield(payload, "fileName");

	if (name &&
	    strlen(name) == (size_t)json_object_get_string_len(
				    field(payload, "fileName")) &&
	    line_received_filename(name))
		return g_strdup(name);
	return g_strdup("attachment");
}
