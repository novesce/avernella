// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * The poster frame of a video message. LINE's clients show it before the
 * video downloads, so a video message needs one. FFmpeg picks a
 * representative frame from the first second or so and scales it to at
 * most 640 pixels wide. The clip reaches FFmpeg as a descriptor, so no
 * file name is ever read as an FFmpeg protocol URL.
 */
#include "video_poster.h"
#include "media.h"
#include <fcntl.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <json-c/json.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

GBytes *line_video_poster(int fd, GCancellable *cancel, GError **error)
{
	g_autofree char *ffmpeg = g_find_program_in_path("ffmpeg");

	if (!ffmpeg) {
		close(fd);
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
				    "FFmpeg is not installed.");
		return NULL;
	}
	const char *const args[] = { ffmpeg,
				     "-nostdin",
				     "-hide_banner",
				     "-loglevel",
				     "error",
				     "-i",
				     "/proc/self/fd/3",
				     "-map",
				     "0:v:0",
				     "-frames:v",
				     "1",
				     "-vf",
				     "thumbnail=30,scale='min(640,iw)':-2",
				     "-pix_fmt",
				     "yuvj420p",
				     "-q:v",
				     "5",
				     "-f",
				     "mjpeg",
				     "pipe:1",
				     NULL };
	g_autoptr(GSubprocessLauncher) launcher =
		g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
					  G_SUBPROCESS_FLAGS_STDERR_SILENCE);

	g_subprocess_launcher_take_fd(launcher, fd, 3);
	g_subprocess_launcher_setenv(launcher, "DISABLE_MANGOHUD", "1", TRUE);
	g_autoptr(GSubprocess) process =
		g_subprocess_launcher_spawnv(launcher, args, error);
	g_autoptr(GBytes) poster = NULL;

	if (!process || !g_subprocess_communicate(process, NULL, cancel,
						  &poster, NULL, error))
		return NULL;
	gsize size = poster ? g_bytes_get_size(poster) : 0;
	const guint8 *jpeg = size ? g_bytes_get_data(poster, NULL) : NULL;

	if (!g_subprocess_get_successful(process) || size < 4 ||
	    size > LINE_MEDIA_PREVIEW_LIMIT ||
	    memcmp(jpeg, "\xff\xd8\xff", 3) || jpeg[size - 2] != 0xff ||
	    jpeg[size - 1] != 0xd9) {
		g_set_error_literal(
			error, G_IO_ERROR, G_IO_ERROR_FAILED,
			"FFmpeg could not read a picture from this video.");
		return NULL;
	}
	return g_steal_pointer(&poster);
}

/*
 * Making any clip into one LINE's apps play as a video message: what LINE
 * for Android 26.19.0 itself sends (l97.a and f87.l) when the server names
 * no other limits. That is an MP4 with one 8-bit H.264 track of at most
 * 960 by 540 pixels either way up, 30 frames a second and 1.2 Mbit/s,
 * Baseline at level 3.1, square pixels, the turn already applied and a key
 * frame every second; AAC sound or none, at most two channels and 48 kHz,
 * 96 kbit/s when converted; the index first; within LINE_MEDIA_LIMIT.
 * Every clip is written anew: one already inside those limits is only
 * copied into the new MP4, the rest converted. The new MP4 carries no
 * metadata, such as the place a phone recorded it.
 */
struct clip_facts {
	char video[32], pixels[32], profile[48], audio[32], transfer[32];
	int width, height, level, rotation, rate, channels;
	double duration, fps;
	gboolean has_video, has_audio, square;
};

#define LINE_VIDEO_LONG 960
#define LINE_VIDEO_SHORT 540
#define LINE_VIDEO_FPS 30
#define LINE_VIDEO_KBPS 1200
#define LINE_AUDIO_RATE 48000
/* Room for the container and the 32-byte tag. */
#define LINE_VIDEO_BUDGET ((LINE_MEDIA_LIMIT - 4 * 1024 * 1024) * 8.0)

static GSubprocess *spawn_on(const char *const *args, int fd, gboolean pipe,
			     GError **error)
{
	g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(
		(pipe ? G_SUBPROCESS_FLAGS_STDOUT_PIPE :
			G_SUBPROCESS_FLAGS_STDOUT_SILENCE) |
		G_SUBPROCESS_FLAGS_STDERR_SILENCE);
	int copy = fd >= 0 ? dup(fd) : -1;

	if (fd >= 0 && copy < 0) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
				    "Could not read the video.");
		return NULL;
	}
	if (copy >= 0) {
		lseek(copy, 0, SEEK_SET);
		g_subprocess_launcher_take_fd(launcher, copy, 3);
	}
	g_subprocess_launcher_setenv(launcher, "DISABLE_MANGOHUD", "1", TRUE);
	return g_subprocess_launcher_spawnv(launcher, args, error);
}

static void copy_string(char *out, gsize size, json_object *from,
			const char *key)
{
	json_object *value = NULL;

	if (json_object_object_get_ex(from, key, &value) &&
	    json_object_is_type(value, json_type_string))
		g_strlcpy(out, json_object_get_string(value), size);
}

static int read_int(json_object *from, const char *key)
{
	json_object *value = NULL;

	return json_object_object_get_ex(from, key, &value) ?
		       json_object_get_int(value) :
		       0;
}

/* Degrees a player would turn the pictures by: the display matrix. */
static int read_rotation(json_object *stream)
{
	json_object *list = NULL, *tags = NULL;

	if (json_object_object_get_ex(stream, "side_data_list", &list) &&
	    json_object_is_type(list, json_type_array)) {
		for (size_t i = 0; i < json_object_array_length(list); i++) {
			int turn = read_int(json_object_array_get_idx(list, i),
					    "rotation");

			if (turn)
				return turn;
		}
	}
	/* FFmpeg before 6.1 reported it as a tag. */
	return json_object_object_get_ex(stream, "tags", &tags) ?
		       read_int(tags, "rotate") :
		       0;
}

/* "16:9" and the like; "0:1" when the clip does not say. */
static gboolean square_pixels(json_object *stream)
{
	char ratio[32] = "";
	unsigned int num = 0, den = 0;

	copy_string(ratio, sizeof(ratio), stream, "sample_aspect_ratio");
	return !*ratio || sscanf(ratio, "%u:%u", &num, &den) != 2 || !num ||
	       num == den;
}

static double read_rate(json_object *stream)
{
	char rate[32] = "";
	char *slash;
	double den;

	copy_string(rate, sizeof(rate), stream, "r_frame_rate");
	slash = strchr(rate, '/');
	den = slash ? g_ascii_strtod(slash + 1, NULL) : 1;
	return den > 0 ? g_ascii_strtod(rate, NULL) / den : 0;
}

static gboolean probe_clip(int fd, struct clip_facts *facts,
			   GCancellable *cancel, GError **error)
{
	g_autofree char *ffprobe = g_find_program_in_path("ffprobe");
	const char *const args[] = {
		ffprobe,
		"-v",
		"error",
		"-show_entries",
		"format=duration:stream=codec_type,codec_name,pix_fmt,profile,width,height,level,r_frame_rate,sample_aspect_ratio,color_transfer,sample_rate,channels:stream_side_data=rotation:stream_tags=rotate",
		"-of",
		"json",
		"/proc/self/fd/3",
		NULL
	};
	g_autoptr(GSubprocess) process = NULL;
	g_autoptr(GBytes) out = NULL;

	*facts = (struct clip_facts){ 0 };
	if (!ffprobe) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
				    "FFmpeg is not installed.");
		return FALSE;
	}
	process = spawn_on(args, fd, TRUE, error);
	if (!process ||
	    !g_subprocess_communicate(process, NULL, cancel, &out, NULL, error))
		return FALSE;
	g_autofree char *text = out ? g_strndup(g_bytes_get_data(out, NULL),
						g_bytes_get_size(out)) :
				      NULL;
	json_object *root = text && g_subprocess_get_successful(process) ?
				    json_tokener_parse(text) :
				    NULL;
	json_object *streams = NULL, *format = NULL, *value = NULL;

	if (root && json_object_object_get_ex(root, "streams", &streams) &&
	    json_object_is_type(streams, json_type_array)) {
		for (size_t i = 0; i < json_object_array_length(streams); i++) {
			json_object *s = json_object_array_get_idx(streams, i);
			char type[16] = "";

			copy_string(type, sizeof(type), s, "codec_type");
			if (!strcmp(type, "video") && !facts->has_video) {
				facts->has_video = TRUE;
				copy_string(facts->video, sizeof(facts->video),
					    s, "codec_name");
				copy_string(facts->pixels,
					    sizeof(facts->pixels), s,
					    "pix_fmt");
				copy_string(facts->profile,
					    sizeof(facts->profile), s,
					    "profile");
				facts->width = read_int(s, "width");
				facts->height = read_int(s, "height");
				facts->level = read_int(s, "level");
				facts->fps = read_rate(s);
				facts->rotation = read_rotation(s);
				facts->square = square_pixels(s);
				copy_string(facts->transfer,
					    sizeof(facts->transfer), s,
					    "color_transfer");
			} else if (!strcmp(type, "audio") &&
				   !facts->has_audio) {
				facts->has_audio = TRUE;
				copy_string(facts->audio, sizeof(facts->audio),
					    s, "codec_name");
				facts->rate = read_int(s, "sample_rate");
				facts->channels = read_int(s, "channels");
			}
		}
	}
	if (root && json_object_object_get_ex(root, "format", &format) &&
	    json_object_object_get_ex(format, "duration", &value))
		facts->duration =
			g_ascii_strtod(json_object_get_string(value), NULL);
	json_object_put(root);
	if (!facts->has_video) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
				    "FFmpeg found no picture in this video.");
		return FALSE;
	}
	return TRUE;
}

/* HDR pictures: PQ (HDR10, Dolby Vision) or HLG, as phones record. */
static gboolean is_hdr(const struct clip_facts *f)
{
	return !strcmp(f->transfer, "smpte2084") ||
	       !strcmp(f->transfer, "arib-std-b67");
}

/* Already inside the limits LINE for Android sends at: a copy will do. */
static gboolean h264_ready(const struct clip_facts *f)
{
	static const char *const profiles[] = { "Baseline",
						"Constrained Baseline", "Main",
						"High" };
	gboolean profile = FALSE;

	for (gsize i = 0; i < G_N_ELEMENTS(profiles); i++)
		profile |= !strcmp(f->profile, profiles[i]);
	return !strcmp(f->video, "h264") && profile &&
	       (!strcmp(f->pixels, "yuv420p") ||
		!strcmp(f->pixels, "yuvj420p")) &&
	       !is_hdr(f) && !f->rotation && f->square &&
	       MAX(f->width, f->height) <= LINE_VIDEO_LONG &&
	       MIN(f->width, f->height) <= LINE_VIDEO_SHORT && f->level > 0 &&
	       f->level <= 41 && f->fps > 0 && f->fps <= LINE_VIDEO_FPS + 0.5 &&
	       (!f->has_audio || (!strcmp(f->audio, "aac") && f->channels > 0 &&
				  f->channels <= 2 && f->rate > 0 &&
				  f->rate <= LINE_AUDIO_RATE));
}

/* Whether this FFmpeg has the encoder (-encoders) or filter (-filters). */
static gboolean ffmpeg_has(const char *ffmpeg, const char *list_option,
			   const char *name)
{
	static gsize once[2];
	static char *lists[2];
	int which = !strcmp(list_option, "-filters");

	if (g_once_init_enter(&once[which])) {
		const char *const args[] = { ffmpeg, "-hide_banner",
					     list_option, NULL };
		g_autoptr(GSubprocess) p = spawn_on(args, -1, TRUE, NULL);
		g_autoptr(GBytes) out = NULL;

		if (p &&
		    g_subprocess_communicate(p, NULL, NULL, &out, NULL, NULL) &&
		    out)
			lists[which] = g_strndup(g_bytes_get_data(out, NULL),
						 g_bytes_get_size(out));
		g_once_init_leave(&once[which], 1);
	}
	g_autofree char *word = g_strdup_printf(" %s ", name);

	return lists[which] && strstr(lists[which], word);
}

/*
 * The pictures as LINE's encoder writes them: at most 30 a second, square
 * pixels, HDR brought down to SDR, fitted inside 960 by 540 either way up
 * with even sides, 8-bit 4:2:0. FFmpeg has already applied the turn.
 */
static char *picture_filter(const char *ffmpeg, const struct clip_facts *f)
{
	GString *s = g_string_new(NULL);

	if (f->fps <= 0 || f->fps > LINE_VIDEO_FPS + 0.5)
		g_string_append_printf(s, "fps=%d,", LINE_VIDEO_FPS);
	if (!f->square)
		g_string_append(s, "scale=trunc(iw*sar/2)*2:ih,setsar=1,");
	if (is_hdr(f) && ffmpeg_has(ffmpeg, "-filters", "zscale") &&
	    ffmpeg_has(ffmpeg, "-filters", "tonemap"))
		g_string_append(
			s,
			"zscale=t=linear:npl=100,format=gbrpf32le,zscale=p=bt709,tonemap=hable:desat=0,zscale=t=bt709:m=bt709:r=tv,");
	g_string_append_printf(
		s,
		"scale=w='min(iw,if(gte(iw,ih),%d,%d))':h='min(ih,if(gte(iw,ih),%d,%d))':force_original_aspect_ratio=decrease:force_divisible_by=2,format=yuv420p",
		LINE_VIDEO_LONG, LINE_VIDEO_SHORT, LINE_VIDEO_SHORT,
		LINE_VIDEO_LONG);
	return g_string_free(s, FALSE);
}

/* Reads FFmpeg's -progress lines and reports whole percents. */
static gboolean run_with_progress(GSubprocess *process, double duration,
				  GCancellable *cancel,
				  LineVideoProgress progress, gpointer data)
{
	GInputStream *out = g_subprocess_get_stdout_pipe(process);

	g_autoptr(GDataInputStream) lines = g_data_input_stream_new(out);
	int shown = -1;
	char *line;

	while ((line = g_data_input_stream_read_line(lines, NULL, cancel,
						     NULL))) {
		guint64 us = 0;

		if (g_str_has_prefix(line, "out_time_us="))
			us = g_ascii_strtoull(line + 12, NULL, 10);
		g_free(line);
		if (!us || duration <= 0 || !progress)
			continue;
		int percent = (int)MIN(99., us / 1e4 / duration);

		if (percent > shown) {
			shown = percent;
			progress(percent, data);
		}
	}
	if (g_cancellable_is_cancelled(cancel)) {
		g_subprocess_force_exit(process);
		g_subprocess_wait(process, NULL, NULL);
		return FALSE;
	}
	return g_subprocess_wait_check(process, NULL, NULL);
}

static void add_all(GPtrArray *a, const char *const *args, gsize n)
{
	for (gsize i = 0; i < n; i++)
		g_ptr_array_add(a, g_strdup(args[i]));
}

/* encoder NULL: copy the clip's own pictures and sound into the MP4. */
static gboolean convert(const char *ffmpeg, int fd, const char *encoder,
			int kbps, const char *out, const struct clip_facts *f,
			GCancellable *cancel, LineVideoProgress progress,
			gpointer data)
{
	g_autoptr(GPtrArray) a = g_ptr_array_new_with_free_func(g_free);
	const char *const head[] = { "-nostdin",
				     "-hide_banner",
				     "-loglevel",
				     "error",
				     "-progress",
				     "pipe:1",
				     "-nostats",
				     "-y",
				     "-i",
				     "/proc/self/fd/3",
				     "-map",
				     "0:v:0",
				     "-map",
				     "0:a:0?",
				     "-sn",
				     "-dn",
				     "-map_metadata",
				     "-1",
				     "-map_chapters",
				     "-1" };

	g_ptr_array_add(a, g_strdup(ffmpeg));
	add_all(a, head, G_N_ELEMENTS(head));
	if (!encoder) {
		g_ptr_array_add(a, g_strdup("-c"));
		g_ptr_array_add(a, g_strdup("copy"));
	} else {
		/* Baseline at level 3.1 and a key frame every second. */
		const char *const x264[] = { "-preset",	   "veryfast",
					     "-profile:v", "baseline",
					     "-level:v",   "3.1",
					     "-crf",	   "23" };
		const char *const nvenc[] = {
			"-preset",     "p5",  "-profile:v", "baseline",
			"-level:v",    "3.1", "-bf",	    "0",
			"-forced-idr", "1",   "-rc",	    "vbr",
			"-cq",	       "23"
		};
		const char *const common[] = { "-force_key_frames",
					       "expr:gte(t,n_forced*1)",
					       "-c:a",
					       "aac",
					       "-b:a",
					       "96k" };
		const char *const sdr[] = { "-color_primaries", "bt709",
					    "-color_trc",	"bt709",
					    "-colorspace",	"bt709" };

		g_ptr_array_add(a, g_strdup("-vf"));
		g_ptr_array_add(a, picture_filter(ffmpeg, f));
		g_ptr_array_add(a, g_strdup("-c:v"));
		g_ptr_array_add(a, g_strdup(encoder));
		if (!strcmp(encoder, "libx264"))
			add_all(a, x264, G_N_ELEMENTS(x264));
		else if (!strcmp(encoder, "h264_nvenc"))
			add_all(a, nvenc, G_N_ELEMENTS(nvenc));
		if (strcmp(encoder, "libx264")) {
			g_ptr_array_add(a, g_strdup("-b:v"));
			g_ptr_array_add(a, g_strdup_printf("%dk", kbps));
		}
		g_ptr_array_add(a, g_strdup("-maxrate"));
		g_ptr_array_add(a, g_strdup_printf("%dk", kbps));
		g_ptr_array_add(a, g_strdup("-bufsize"));
		g_ptr_array_add(a, g_strdup_printf("%dk", 2 * kbps));
		if (is_hdr(f))
			add_all(a, sdr, G_N_ELEMENTS(sdr));
		add_all(a, common, G_N_ELEMENTS(common));
		/* LINE keeps the sound's own rate and channels up to these. */
		if (f->channels > 2) {
			g_ptr_array_add(a, g_strdup("-ac"));
			g_ptr_array_add(a, g_strdup("2"));
		}
		if (f->rate > LINE_AUDIO_RATE) {
			g_ptr_array_add(a, g_strdup("-ar"));
			g_ptr_array_add(a,
					g_strdup_printf("%d", LINE_AUDIO_RATE));
		}
	}
	g_ptr_array_add(a, g_strdup("-movflags"));
	g_ptr_array_add(a, g_strdup("+faststart"));
	g_ptr_array_add(a, g_strdup("-f"));
	g_ptr_array_add(a, g_strdup("mp4"));
	g_ptr_array_add(a, g_strconcat("file:", out, NULL));
	g_ptr_array_add(a, NULL);
	g_autoptr(GSubprocess) process =
		spawn_on((const char *const *)a->pdata, fd, TRUE, NULL);

	return process &&
	       run_with_progress(process, f->duration, cancel, progress, data);
}

/*
 * Some recorders leave an empty track in an MP4, such as a sound track
 * that never got any samples: no time scale, no sample description.
 * FFmpeg refuses the whole file then. The repair copies the clip without
 * such tracks: only the moov index is rebuilt; the media data is copied in
 * the kernel (copy_file_range). When moov comes before the media data, the
 * kept tracks' chunk offsets move by the bytes taken out.
 */
#define MP4_MOOV_LIMIT (32 * 1024 * 1024)

static guint32 be32(const guint8 *p)
{
	return (guint32)p[0] << 24 | (guint32)p[1] << 16 | (guint32)p[2] << 8 |
	       p[3];
}

static guint64 be64(const guint8 *p)
{
	return (guint64)be32(p) << 32 | be32(p + 4);
}

static void put32(guint8 *p, guint32 v)
{
	p[0] = v >> 24;
	p[1] = v >> 16;
	p[2] = v >> 8;
	p[3] = v;
}

static void put64(guint8 *p, guint64 v)
{
	put32(p, v >> 32);
	put32(p + 4, (guint32)v);
}

/* The box at data[at] within len: its size, header and type. */
static gboolean box_at(const guint8 *data, gsize len, gsize at, gsize *size,
		       gsize *header)
{
	if (at + 8 > len)
		return FALSE;
	guint64 n = be32(data + at);

	*header = 8;
	if (n == 1) {
		if (at + 16 > len)
			return FALSE;
		n = be64(data + at + 8);
		*header = 16;
	} else if (!n) {
		n = len - at;
	}
	if (n < *header || n > len - at)
		return FALSE;
	*size = (gsize)n;
	return TRUE;
}

/* The body of the first child box of that type, or NULL. */
static guint8 *child(guint8 *data, gsize len, const char *type, gsize *body)
{
	gsize size, header;

	for (gsize at = 0; box_at(data, len, at, &size, &header); at += size)
		if (!memcmp(data + at + 4, type, 4)) {
			*body = size - header;
			return data + at + header;
		}
	return NULL;
}

/* A track nothing can play: no time scale, no samples, no description. */
static gboolean track_empty(guint8 *trak, gsize len)
{
	gsize n, m;
	guint8 *mdia = child(trak, len, "mdia", &n);
	guint8 *mdhd = mdia ? child(mdia, n, "mdhd", &m) : NULL;

	if (!mdhd || m < 24)
		return TRUE;
	if (!be32(mdhd + (mdhd[0] == 1 ? 20 : 12)))
		return TRUE;
	guint8 *minf = child(mdia, n, "minf", &n);
	guint8 *stbl = minf ? child(minf, n, "stbl", &n) : NULL;
	guint8 *stsd = stbl ? child(stbl, n, "stsd", &m) : NULL;

	if (!stsd || m < 8 || !be32(stsd + 4))
		return TRUE;
	guint8 *stsz = child(stbl, n, "stsz", &m);

	return !stsz || m < 12 || !be32(stsz + 8);
}

/* Moves every chunk offset of a kept track back by shift bytes. */
static gboolean shift_chunks(guint8 *trak, gsize len, guint64 shift)
{
	gsize n, m;
	guint8 *mdia = child(trak, len, "mdia", &n);
	guint8 *minf = mdia ? child(mdia, n, "minf", &n) : NULL;
	guint8 *stbl = minf ? child(minf, n, "stbl", &n) : NULL;
	guint8 *table = stbl ? child(stbl, n, "stco", &m) : NULL;
	gboolean wide = FALSE;

	if (!table && stbl) {
		table = child(stbl, n, "co64", &m);
		wide = TRUE;
	}
	if (!table || m < 8)
		return FALSE;
	guint32 count = be32(table + 4);

	if (count > (m - 8) / (wide ? 8 : 4))
		return FALSE;
	for (guint32 i = 0; i < count; i++) {
		guint8 *p = table + 8 + (gsize)i * (wide ? 8 : 4);
		guint64 at = wide ? be64(p) : be32(p);

		if (at < shift)
			return FALSE;
		if (wide)
			put64(p, at - shift);
		else
			put32(p, (guint32)(at - shift));
	}
	return TRUE;
}

static gboolean copy_range(int in, guint64 from, int out, guint64 length)
{
	loff_t src = (loff_t)from;

	while (length) {
		ssize_t n = copy_file_range(in, &src, out, NULL,
					    MIN(length, (guint64)1 << 30), 0);

		if (n <= 0) {
			/* Across file systems, or a kernel without it. */
			char buffer[65536];
			ssize_t r = pread(in, buffer,
					  MIN(length, sizeof(buffer)), src);

			if (r <= 0 || write(out, buffer, (size_t)r) != r)
				return FALSE;
			n = r;
			src += r;
		}
		length -= (guint64)n;
	}
	return TRUE;
}

/* Rebuilds moov without empty tracks; NULL when there is none to drop. */
static GByteArray *rebuild_moov(guint8 *moov, gsize body, gboolean before,
				guint64 *removed)
{
	GByteArray *out = g_byte_array_new();
	gsize size, header;
	guint8 head[8] = { 0 };

	*removed = 0;
	g_byte_array_append(out, head, sizeof(head));
	for (gsize at = 0; box_at(moov, body, at, &size, &header); at += size) {
		if (!memcmp(moov + at + 4, "trak", 4) &&
		    track_empty(moov + at + header, size - header)) {
			*removed += size;
			continue;
		}
		g_byte_array_append(out, moov + at, size);
	}
	if (!*removed || out->len <= 8) {
		g_byte_array_unref(out);
		return NULL;
	}
	put32(out->data, out->len);
	memcpy(out->data + 4, "moov", 4);
	if (before)
		for (gsize at = 8;
		     box_at(out->data, out->len, at, &size, &header);
		     at += size)
			if (!memcmp(out->data + at + 4, "trak", 4) &&
			    !shift_chunks(out->data + at + header,
					  size - header, *removed)) {
				g_byte_array_unref(out);
				return NULL;
			}
	return out;
}

/* A copy of the MP4 on fd without its empty tracks in dir, or NULL. */
static char *repair_mp4(int fd, const char *dir)
{
	struct stat st;
	guint64 moov_at = 0, moov_size = 0, mdat_at = 0;
	gboolean seen_mdat = FALSE;

	if (fstat(fd, &st) || st.st_size < 16)
		return NULL;
	for (guint64 at = 0; at + 8 <= (guint64)st.st_size;) {
		guint8 h[16];
		guint64 size;

		if (pread(fd, h, 16, (off_t)at) < 8)
			return NULL;
		size = be32(h);
		if (size == 1)
			size = be64(h + 8);
		else if (!size)
			size = st.st_size - at;
		if (size < 8 || size > (guint64)st.st_size - at)
			return NULL;
		if (!memcmp(h + 4, "moov", 4) && !moov_size) {
			moov_at = at;
			moov_size = size;
		} else if (!memcmp(h + 4, "mdat", 4) && !seen_mdat) {
			mdat_at = at;
			seen_mdat = TRUE;
		}
		at += size;
	}
	if (!moov_size || moov_size > MP4_MOOV_LIMIT || !seen_mdat)
		return NULL;
	g_autofree guint8 *moov = g_malloc(moov_size);
	guint64 removed = 0;

	if (pread(fd, moov, moov_size, (off_t)moov_at) != (ssize_t)moov_size ||
	    be32(moov) != moov_size)
		return NULL;
	g_autoptr(GByteArray) rebuilt = rebuild_moov(
		moov + 8, moov_size - 8, moov_at < mdat_at, &removed);

	if (!rebuilt)
		return NULL;
	char *path = g_build_filename(dir, "repaired-XXXXXX.mp4", NULL);
	int out = g_mkstemp_full(path, O_RDWR | O_CLOEXEC, 0600);
	gboolean ok = out >= 0 && copy_range(fd, 0, out, moov_at) &&
		      write(out, rebuilt->data, rebuilt->len) ==
			      (ssize_t)rebuilt->len &&
		      copy_range(fd, moov_at + moov_size, out,
				 st.st_size - moov_at - moov_size);

	if (out >= 0)
		close(out);
	if (!ok) {
		g_unlink(path);
		g_free(path);
		return NULL;
	}
	return path;
}

static gboolean prepare_from(int fd, const char *ffmpeg, const char *dir,
			     const struct clip_facts *f, gboolean ready,
			     GCancellable *cancel, LineVideoProgress progress,
			     gpointer data, char **converted, GError **error);

char *line_video_repair(int fd, const char *dir)
{
	return repair_mp4(fd, dir);
}

gboolean line_video_prepare(int fd, const char *name, const char *dir,
			    GCancellable *cancel, LineVideoProgress progress,
			    gpointer data, char **converted, GError **error)
{
	(void)name; /* Every clip is rewritten, whatever its name. */
	g_autofree char *ffmpeg = g_find_program_in_path("ffmpeg");
	struct clip_facts facts;

	g_autofree char *repaired = NULL;
	int source = fd;

	*converted = NULL;
	if (!ffmpeg) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
				    "FFmpeg is not installed.");
		return FALSE;
	}
	if (!probe_clip(fd, &facts, cancel, error)) {
		repaired = repair_mp4(fd, dir);
		source = repaired ? open(repaired, O_RDONLY | O_CLOEXEC) : -1;
		if (source >= 0)
			g_clear_error(error);
		if (source < 0 || !probe_clip(source, &facts, cancel, error)) {
			if (source >= 0)
				close(source);
			if (repaired)
				g_unlink(repaired);
			return FALSE;
		}
	}
	/*
	 * Every clip is written anew, so LINE always gets one H.264 track,
	 * at most one AAC track and the index first: a clip that already has
	 * those codecs is only copied into the new MP4, the rest converted.
	 */
	gboolean done = prepare_from(source, ffmpeg, dir, &facts,
				     h264_ready(&facts), cancel, progress, data,
				     converted, error);

	if (repaired) {
		close(source);
		g_unlink(repaired);
	}
	return done;
}

/* Copies or converts the clip on fd into a new MP4 in dir. */
static gboolean prepare_from(int fd, const char *ffmpeg, const char *dir,
			     const struct clip_facts *f, gboolean ready,
			     GCancellable *cancel, LineVideoProgress progress,
			     gpointer data, char **converted, GError **error)
{
	static const char *const encoders[] = { "libx264", "h264_nvenc",
						"libopenh264" };
	struct clip_facts facts = *f;
	g_autofree char *out = g_build_filename(dir, "video-XXXXXX.mp4", NULL);
	int made = g_mkstemp_full(out, O_RDWR | O_CLOEXEC, 0600);

	if (made < 0) {
		g_set_error_literal(
			error, G_IO_ERROR, G_IO_ERROR_FAILED,
			"Could not make room for the converted video.");
		return FALSE;
	}
	close(made);
	double kbps = facts.duration > 0 ?
			      LINE_VIDEO_BUDGET / facts.duration / 1000 - 160 :
			      4000;
	gboolean done = FALSE;

	if (kbps < 200) {
		g_unlink(out);
		g_set_error_literal(
			error, G_IO_ERROR, G_IO_ERROR_FAILED,
			"This video is too long to send as a video.");
		return FALSE;
	}
	kbps = MIN(kbps, LINE_VIDEO_KBPS);
	/* The same pictures and sound, only in an MP4. */
	if (ready)
		done = convert(ffmpeg, fd, NULL, 0, out, &facts, cancel,
			       progress, data);
	for (gsize i = 0; !done && i < G_N_ELEMENTS(encoders); i++)
		if (!g_cancellable_is_cancelled(cancel) &&
		    ffmpeg_has(ffmpeg, "-encoders", encoders[i]))
			done = convert(ffmpeg, fd, encoders[i], (int)kbps, out,
				       &facts, cancel, progress, data);
	struct stat st;

	if (done && (stat(out, &st) || st.st_size <= 0 ||
		     st.st_size > LINE_MEDIA_LIMIT))
		done = FALSE;
	if (!done) {
		g_unlink(out);
		g_set_error_literal(
			error, G_IO_ERROR,
			g_cancellable_is_cancelled(cancel) ?
				G_IO_ERROR_CANCELLED :
				G_IO_ERROR_FAILED,
			"FFmpeg could not convert this video for LINE.");
		return FALSE;
	}
	*converted = g_steal_pointer(&out);
	return TRUE;
}
