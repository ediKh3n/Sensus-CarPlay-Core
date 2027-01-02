#!/usr/bin/env python3
"""Native ARM NEON DIM check. --bench times unsanitized scaling and BGRA conversion on this host."""
from pathlib import Path
import subprocess
import sys
import tempfile

core = Path(__file__).resolve().parents[1] / "core"
convert = (core / "convert.c").read_text().replace('#include "internal.h"', '')
display = (core / "display32.c").read_text()
drawing = display[display.index("static u32 colour("):display.index("/* What a layer")]
drawing += display[display.index("static int top_of("):display.index("static int make_ready(")]
host = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#define BLACK 0xFF000000u
typedef uint8_t u8;
typedef uint32_t u32;
typedef struct { int w, h; } plane;
enum { RGB565, ARGB1555, ARGB8888 };
"""
test = r"""
static int blend_ref(int a, int b, int f) { return (a * (256 - f) + b * f + 128) / 256; }
static int sample(const u8 *p, int w, int h, int dw, int dh, int x, int y, int step)
{
  int dx = (int)(((x / step + .5) * (w / step) / (dw / step) - .5) * 256 + .5);
  int dy = (int)(((y + .5) * (h / step) / (dh / step) - .5) * 256 + .5);
  int l = (dx >> 8) * step + x % step, r = l + step < w ? l + step : l;
  int a = (dy >> 8) * w, b = a + w < w * (h / step) ? a + w : a;
  return blend_ref(blend_ref(p[a+l], p[b+l], dy & 255), blend_ref(p[a+r], p[b+r], dy & 255), dx & 255);
}
static void verify(int w, int h, int width, int height)
{
  plane p = {width, height};
  int dw = (width < 640 ? width : 640) & ~1, dh = (height - height / 12) & ~1;
  if (dw > w) dw = w & ~1;
  if (dh > 384) dh = 384;
  if (dh > h) dh = h & ~1;
  u8 *y = malloc(w*h), *uv = malloc(w*h/2), *out = malloc(dw);
  u32 *row = malloc(width*4);
  u32 seed = 37;
  for (int i = 0; i < w*h; i++) {
    seed = seed * 1664525 + 1013904223;
    y[i] = seed >> 24;
    if (i < w*h/2) uv[i] = seed >> 16;
  }
  for (int step = 1; step <= 2; step++) {
    const u8 *src = step == 1 ? y : uv;
    for (int j = 0; j < dh/step; j++) {
      row_smaller(out, src, w, h, width > 640 && w >= 640 ? width : dw, dh, j, step);
      for (int x = 0; x < dw; x++) assert(out[x] == sample(src,w,h,dw,dh,x,j,step));
    }
  }
  for (int j = 0; j < height; j++) {
    int k = j - height/12, left = (width-dw)/2;
    row_of(row,&p,k,y,uv,w,h);
    for (int i = 0; i < width; i++) {
      int x = i-left;
      if (k < 0 || k >= dh || x < 0 || x >= dw) { assert(row[i] == 0xff000000u); continue; }
      int l = sample(y,w,h,dw,dh,x,k,1)-16;
      int u = sample(uv,w,h,dw,dh,x&~1,k/2,2)-128, v = sample(uv,w,h,dw,dh,x|1,k/2,2)-128;
      int a = l > 0 ? l*149/2 + 32 : 32;
      u32 ref = x < (dw & ~15) ?
        colour(ARGB8888,byte((a+102*v)>>6),byte((a-25*u-52*v)>>6),byte((a+129*u)>>6)) :
        colour(ARGB8888,byte((l*298+128+409*v)>>8),byte((l*298+128-100*u-208*v)>>8),byte((l*298+128+516*u)>>8));
      assert(row[i] == ref);
    }
  }
  printf("ok   %dx%d -> %dx%d on %dx%d, every Y, UV and BGRA byte\n", w,h,dw,dh,width,height);
#ifdef BENCH
  if (width == 640 && height == 480) {
    volatile u32 check = 0;
    double times[7];
    for (int n = 0; n < 7; n++) {
      clock_t begin = clock();
      for (int frame = 0; frame < 150; frame++) {
        for (int k = 0; k < dh; k++) {
          row_of(row,&p,k,y,uv,w,h);
          check ^= row[(frame+k)%dw];
        }
      }
      double ms = 1000. * (clock()-begin) / CLOCKS_PER_SEC / 150;
      int j = n;
      while (j && times[j-1] > ms) { times[j] = times[j-1]; j--; }
      times[j] = ms;
    }
    printf("median %.3f ms/frame (7 x 150, CPU time, check %u)\n", times[3], check);
  }
#endif
  free(row); free(out); free(y); free(uv);
}
int main(void)
{
  verify(640,384,640,480); verify(704,416,640,480);
  verify(768,464,640,480); verify(800,480,640,480);
  verify(1280,1024,800,512); verify(642,384,640,482);
  verify(640,386,640,482); verify(638,480,640,482);
  verify(704,416,639,403); verify(768,464,320,240);
  verify(639,385,640,480); verify(805,501,640,481);
  verify(16,16,3,3); verify(2,2,640,482);
}
"""
flags = ["-O3", "-DBENCH"] if "--bench" in sys.argv else [
    "-O1", "-g", "-fno-omit-frame-pointer", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
with tempfile.TemporaryDirectory() as folder:
    exe = Path(folder) / "scale"
    subprocess.run(["clang", "-std=c11", *flags, "-x", "c", "-", "-o", exe],
                   input="\n".join((host, convert, drawing, test)), text=True, check=True)
    subprocess.run([exe], check=True)
