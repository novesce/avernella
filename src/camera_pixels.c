// SPDX-License-Identifier: GPL-3.0-or-later
#include "camera.h"
#ifdef __SSE2__
#include <emmintrin.h>
#endif

static inline guint32 pixel(int y, int r, int g, int b)
{
	int luma = 298 * MAX(y - 16, 0);

	return (CLAMP((luma + r) >> 8, 0, 255) << 16) |
	       (CLAMP((luma + g) >> 8, 0, 255) << 8) |
	       CLAMP((luma + b) >> 8, 0, 255);
}

#ifdef __SSE2__
/* Eight neighboring pixels use four chroma samples. Split the coefficients
 * at multiples of 256 (298 = 256 + 42, 409 = 256 + 153, -208 = -256 + 48,
 * 516 = 512 + 4). The fractional sums then fit signed 16-bit lanes while
 * preserving the same rounding and limited-range black as the scalar path.
 */
static inline __m128i chroma4(const guint8 *p)
{
	guint32 four;

	memcpy(&four, p, sizeof(four));
	__m128i bytes = _mm_cvtsi32_si128(four);

	bytes = _mm_unpacklo_epi8(bytes, bytes);
	return _mm_sub_epi16(_mm_unpacklo_epi8(bytes, _mm_setzero_si128()),
			     _mm_set1_epi16(128));
}

static inline void xrgb8(const guint8 *y, const guint8 *u, const guint8 *v,
			 guint32 *dst)
{
	__m128i zero = _mm_setzero_si128();
	__m128i cb = chroma4(u), cr = chroma4(v);
	__m128i luma = _mm_loadl_epi64((const __m128i_u *)y);

	luma = _mm_unpacklo_epi8(_mm_subs_epu8(luma, _mm_set1_epi8(16)), zero);
	__m128i frac = _mm_add_epi16(_mm_mullo_epi16(luma, _mm_set1_epi16(42)),
				     _mm_set1_epi16(128));
	__m128i r =
		_mm_add_epi16(frac, _mm_mullo_epi16(cr, _mm_set1_epi16(153)));
	__m128i g = _mm_sub_epi16(
		_mm_add_epi16(frac, _mm_mullo_epi16(cr, _mm_set1_epi16(48))),
		_mm_mullo_epi16(cb, _mm_set1_epi16(100)));
	__m128i b = _mm_add_epi16(frac, _mm_slli_epi16(cb, 2));

	r = _mm_add_epi16(_mm_add_epi16(luma, cr), _mm_srai_epi16(r, 8));
	g = _mm_add_epi16(_mm_sub_epi16(luma, cr), _mm_srai_epi16(g, 8));
	b = _mm_add_epi16(_mm_add_epi16(luma, _mm_slli_epi16(cb, 1)),
			  _mm_srai_epi16(b, 8));
	__m128i bg = _mm_unpacklo_epi8(_mm_packus_epi16(b, b),
				       _mm_packus_epi16(g, g));
	__m128i rx = _mm_unpacklo_epi8(_mm_packus_epi16(r, r), zero);

	_mm_storeu_si128((__m128i_u *)dst, _mm_unpacklo_epi16(bg, rx));
	_mm_storeu_si128((__m128i_u *)(dst + 4), _mm_unpackhi_epi16(bg, rx));
}
#endif

void line_camera_xrgb(const struct line_camera_frame *frame, guint32 *pixels)
{
	unsigned int width = frame->width, height = frame->height;
	unsigned int paired_width = width & ~1u;

	for (unsigned int row = 0; row < height; row++) {
		const guint8 *y =
			frame->plane[0] + (gssize)row * frame->stride[0];
		const guint8 *u =
			frame->plane[1] + (gssize)(row / 2) * frame->stride[1];
		const guint8 *v =
			frame->plane[2] + (gssize)(row / 2) * frame->stride[2];
		unsigned int x = 0;

#ifdef __SSE2__
		for (; x < (width & ~7u); x += 8)
			xrgb8(y + x, u + x / 2, v + x / 2, pixels + x);
#endif
		for (; x < paired_width; x += 2) {
			int cb = u[x / 2] - 128;
			int cr = v[x / 2] - 128;
			int r = 409 * cr + 128;
			int g = -100 * cb - 208 * cr + 128;
			int b = 516 * cb + 128;

			pixels[x] = pixel(y[x], r, g, b);
			pixels[x + 1] = pixel(y[x + 1], r, g, b);
		}
		if (paired_width != width) {
			int cb = u[paired_width / 2] - 128;
			int cr = v[paired_width / 2] - 128;

			pixels[paired_width] = pixel(y[paired_width],
						     409 * cr + 128,
						     -100 * cb - 208 * cr + 128,
						     516 * cb + 128);
		}
		pixels += width;
	}
}

/* JFIF uses full-range YCbCr; VP8 and the window expect video range. */
/* 16 + round(v × 219 / 255), with an exact division GCC can vectorize. */
static inline guint8 jpeg_luma(guint8 v)
{
	unsigned int x = v * 219u + 127;

	return 16 + ((x + 1 + (x >> 8)) >> 8);
}

/* 128 + (v - 128) × 224 / 255, rounded half away from the midpoint. */
static inline guint8 jpeg_chroma(unsigned int v)
{
	unsigned int d = v >= 128 ? v - 128 : 128 - v;
	unsigned int x = d * 224 + 127;
	unsigned int q = (x + 1 + (x >> 8)) >> 8;

	return v >= 128 ? 128 + q : 128 - q;
}

/* Inlined once per layout so each loop has constant subsampling. */
static __always_inline void
jpeg_chroma_plane(const guint8 *src, unsigned int width, unsigned int rows,
		  unsigned int stride, unsigned int sx, unsigned int sy,
		  guint8 *out)
{
	for (unsigned int row = 0; row < rows; row++) {
		const guint8 *a = src + (gsize)row * sy * stride;
		const guint8 *b = a + (sy - 1) * stride;

		for (unsigned int x = 0; x < width; x++) {
			unsigned int sum = a[x * sx] + a[x * sx + sx - 1] +
					   b[x * sx] + b[x * sx + sx - 1];
			unsigned int count = 4 / (sx * sy);

			/* Duplicated samples keep the original rounding. */
			out[x] = jpeg_chroma((sum / count + sx * sy / 2) /
					     (sx * sy));
		}
		out += width;
	}
}

void line_camera_jpeg_to_i420(const guint8 *const planes[3], unsigned int width,
			      unsigned int height, unsigned int chroma_stride,
			      unsigned int sx, unsigned int sy, guint8 *out)
{
	gsize luma = (gsize)width * height;
	unsigned int cw = width / 2, ch = height / 2;

	const guint8 *restrict source = planes[0];
	guint8 *restrict target = out;

	for (gsize i = 0; i < luma; i++)
		target[i] = jpeg_luma(source[i]);
	out += luma;
	for (int c = 1; c <= 2; c++) {
		if (sx == 1 && sy == 1)
			jpeg_chroma_plane(planes[c], cw, ch, chroma_stride, 1,
					  1, out);
		else if (sx == 1)
			jpeg_chroma_plane(planes[c], cw, ch, chroma_stride, 1,
					  2, out);
		else if (sy == 1)
			jpeg_chroma_plane(planes[c], cw, ch, chroma_stride, 2,
					  1, out);
		else
			jpeg_chroma_plane(planes[c], cw, ch, chroma_stride, 2,
					  2, out);
		out += (gsize)cw * ch;
	}
}

static inline guint8 rgb_luma(guint32 p)
{
	unsigned int r = (p >> 16) & 0xff, g = (p >> 8) & 0xff, b = p & 0xff;

	return (guint8)(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
}

void line_camera_xrgb_to_i420(const guint8 *pixels, gsize stride,
			      unsigned int width, unsigned int height,
			      guint8 *out)
{
	gsize luma = (gsize)width * height, half = width / 2;
	guint8 *u = out + luma, *v = u + luma / 4;

	for (unsigned int row = 0; row < height; row += 2) {
		const guint32 *a = (const guint32 *)(pixels + row * stride);
		const guint32 *b =
			(const guint32 *)(pixels + (row + 1) * stride);
		guint8 *y0 = out + (gsize)row * width, *y1 = y0 + width;
		guint8 *uo = u + (gsize)(row / 2) * half;
		guint8 *vo = v + (gsize)(row / 2) * half;

		for (unsigned int x = 0; x < width; x++) {
			y0[x] = rgb_luma(a[x]);
			y1[x] = rgb_luma(b[x]);
		}
		for (unsigned int x = 0; x < half; x++) {
			guint32 q[4] = { a[2 * x], a[2 * x + 1], b[2 * x],
					 b[2 * x + 1] };
			unsigned int r = 0, g = 0, bl = 0;

			for (int i = 0; i < 4; i++) {
				r += (q[i] >> 16) & 0xff;
				g += (q[i] >> 8) & 0xff;
				bl += q[i] & 0xff;
			}
			r = (r + 2) / 4;
			g = (g + 2) / 4;
			bl = (bl + 2) / 4;
			/* +32896 is (128 << 8) + 128: offset and rounding. */
			uo[x] = (guint8)((112 * bl + 32896 - 38 * r - 74 * g) >>
					 8);
			vo[x] = (guint8)((112 * r + 32896 - 94 * g - 18 * bl) >>
					 8);
		}
	}
}
