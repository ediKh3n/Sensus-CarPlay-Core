/* convert.c - a row of a decoded picture (NV12, BT.601, 16 to 235) into blue, green, red and opaque, sixteen dots at a time with the processor's
 * vector unit: dot by dot the map behind the wheel took 23 ms for each picture. Compiled with -mfpu=neon, this file alone. From Lysview 2.0. */
#include <arm_neon.h>
#include "internal.h"

void row_mixed(u8 *to, const u8 *u, const u8 *v, int n)      /* u and v of their own, as FFmpeg has them -> in turn, as the unit's decoder does */
{
  for (; n >= 16; n -= 16, to += 32, u += 16, v += 16) { uint8x16x2_t c = { { vld1q_u8(u), vld1q_u8(v) } }; vst2q_u8(to, c); }
  for (; n > 0; n--) { *to++ = *u++; *to++ = *v++; }
}

void row_colours(u32 *to, const u8 *y, const u8 *uv, int n)      /* one u and v for two dots; what is left of n over a multiple of 16 is not done */
{
  const uint8x8_t black = vdup_n_u8(16), gain = vdup_n_u8(149);
  const int16x8_t middle = vdupq_n_s16(128);
  uint8x16x4_t out;
  out.val[3] = vdupq_n_u8(255);
  for (; n >= 16; n -= 16, to += 16, y += 16, uv += 16) {
    const uint8x16_t l = vld1q_u8(y);
    const uint8x8x2_t c = vld2_u8(uv);
    const int16x8_t u = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(c.val[0])), middle), v = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(c.val[1])), middle);
    const int16x8_t a = vreinterpretq_s16_u16(vshrq_n_u16(vmull_u8(vqsub_u8(vget_low_u8(l), black), gain), 1));      /* all in 1/64 */
    const int16x8_t b = vreinterpretq_s16_u16(vshrq_n_u16(vmull_u8(vqsub_u8(vget_high_u8(l), black), gain), 1));
    const int16x8_t blue = vmulq_n_s16(u, 129), red = vmulq_n_s16(v, 102), green = vmlaq_n_s16(vmulq_n_s16(u, -25), v, -52);
    const int16x8x2_t bb = vzipq_s16(blue, blue), gg = vzipq_s16(green, green), rr = vzipq_s16(red, red);
    out.val[0] = vcombine_u8(vqrshrun_n_s16(vqaddq_s16(a, bb.val[0]), 6), vqrshrun_n_s16(vqaddq_s16(b, bb.val[1]), 6));
    out.val[1] = vcombine_u8(vqrshrun_n_s16(vqaddq_s16(a, gg.val[0]), 6), vqrshrun_n_s16(vqaddq_s16(b, gg.val[1]), 6));
    out.val[2] = vcombine_u8(vqrshrun_n_s16(vqaddq_s16(a, rr.val[0]), 6), vqrshrun_n_s16(vqaddq_s16(b, rr.val[1]), 6));
    vst4q_u8((u8 *)to, out);
  }
}

/* Fixed point, eight fractional bits. Round once per axis. The 16-bit arithmetic
 * wraps in the middle but the final sum is between 0 and 255 * 256. */
static inline uint8x8_t blend(uint8x8_t a, uint8x8_t b, uint8x8_t weight)
{
  return vrshrn_n_u16(vmlal_u8(vmlsl_u8(vshll_n_u8(a, 8), a, weight), b, weight), 8);
}

/* Each preset repeats after 80 output bytes (88, 96 or 100 input). Each group of
 * 16 fits in a 24-byte table, including the last group's right neighbour.
 * The same five groups repeat for NV12 chroma, with pairs kept together. */
typedef struct { int start; u8 left[16], weight[16]; } group;
static void prepare(group *g, int step, int span)
{
  for (int i = 0; i < 5; i++) {
    g[i].start = i == 4 ? span - 24 : i * 16 / step * span / 80 * step;
    for (int j = 0; j < 16; j++) {
      int x = (i * 16 + j) / step, pos = ((2 * x + 1) * span * 128 + 40) / 80 - 128;
      g[i].left[j] = (u8)((pos >> 8) * step + j % step - g[i].start);
      g[i].weight[j] = (u8)pos;
    }
  }
}

static void preset_row(u8 *to, const u8 *a, const u8 *b, int step, int fy, int span)
{
  static group plan[2][5] __attribute__((aligned(64)));      /* display thread only */
  group *g = plan[step - 1];
  if (g[4].start != span - 24) prepare(g, step, span);
  uint8x8_t dy = vdup_n_u8((u8)fy), next = vdup_n_u8((u8)step);
  for (int i = 0; i < 8; i++, a += span, b += span) {
    for (int j = 0; j < 5; j++, to += 16) {
      uint8x8x3_t t;
      for (int n = 0; n < 3; n++) {
        int at = g[j].start + 8 * n;
        t.val[n] = blend(vld1_u8(a + at), vld1_u8(b + at), dy);
      }
      for (int n = 0; n < 16; n += 8) {
        uint8x8_t x = vld1_u8(g[j].left + n);
        vst1_u8(to + n, blend(vtbl3_u8(t, x), vtbl3_u8(t, vadd_u8(x, next)), vld1_u8(g[j].weight + n)));
      }
    }
  }
}

static int mix(int a, int b, int weight) { return a + (((b - a) * weight + 128) >> 8); }

/* Source and destination dimensions in luma pixels. k counts rows in this
 * plane. step is 1 for Y, 2 for UV. Never enlarge either axis. */
void row_smaller(u8 *to, const u8 *src, int w, int h, int dw, int dh, int k, int step)
{
  if (dw > 640) dw = 640;
  if ((step != 1 && step != 2) || dw < step || dh < step || w < dw || h < dh || k < 0 || k >= dh / step) return;
  int stride = w;
  h /= step; dh /= step;
  int y = ((2 * k + 1) * h * 128 + dh / 2) / dh - 128;
  int y0 = y >> 8, y1 = y0 + 1 < h ? y0 + 1 : h - 1, fy = y & 255;
  const u8 *a = src + y0 * stride, *b = src + y1 * stride;
  if (dw == 640 && (w == 704 || w == 768 || w == 800)) {
    preset_row(to, a, b, step, fy, w / 8);
    return;
  }
  /* Other decoder sizes or a smaller layer. Carry the remainder so that the
   * last sample is as accurate as the first, without dividing per pixel. */
  w /= step; dw /= step;
  int inc = w * 256 / dw, rem = w * 256 % dw;
  int pos = (w * 128 + dw / 2) / dw - 128, err = (w * 128 + dw / 2) % dw;
  for (int i = 0; i < dw; i++) {
    int x0 = pos >> 8, x1 = x0 + 1 < w ? x0 + 1 : w - 1;
    for (int j = 0; j < step; j++) {
      int l = x0 * step + j, r = x1 * step + j;
      *to++ = (u8)mix(mix(a[l], b[l], fy), mix(a[r], b[r], fy), pos & 255);
    }
    pos += inc; err += rem;
    if (err >= dw) { err -= dw; pos++; }
  }
}
