/* display32.c - the driver display of an IHU 3.2: the iPhone's map in the place of the car's own. display30.c does it on a 3.0, whose chip is another one.
 *
 * It draws into the pictures of the layers that are not on the middle screen (chip32.h). The car goes on drawing its own map. Painted over, each new one of it was
 * seen for a moment. So the layer is led to memory that the car never draws in (`aside`): the car draws and changes its two pictures as before, but neither is on
 * show. Its display driver (DTD.dll) sets the two addresses only when the unit starts; a change of picture is one bit in the layer's mode. While the car has no map it
 * hides the layer: then the output's order is written too, which says that the layer is there. No other register is written.
 *
 * From Lysview 2.0 by Zephyre195, without its other pictures; how often it draws is map.c's map_gap(). */
#include "chip32.h"

enum { MOST_BUFFERS = 12 };
#define BLACK 0xFF000000u

/* ---- drawing over the other screens ---- */
static struct { u32 at, bytes, stamp; u8 *va, *old; } buffer[MOST_BUFFERS];
static int buffers;

static int told(u32 n) { return n <= 10 || n % 100 == 0; }      /* what may come again and again goes into the log the first times, and seldom after that */

static u32 colour(int kind, int r, int g, int b)
{
  if (kind == RGB565) return (u32)(r >> 3 << 11 | g >> 2 << 5 | b >> 3);
  if (kind == ARGB1555) return 0x8000u | (u32)(r >> 3 << 10 | g >> 3 << 5 | b >> 3);
  return 0xFF000000u | (u32)(r << 16 | g << 8 | b);
}
static int byte(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

/* What a layer is to show is first made ready in memory of our own, and then goes over in one piece: the layer is on show meanwhile, so the
 * shorter that takes the less of a half new picture is seen. When the car changes to its other picture only the second step is done again. */
static u32 *ready;
static u32 ready_dots, ready_number;
static int ready_plane = -1;

static int top_of(const plane *p) { return p->h / 12; }      /* above that the display has a line of text of its own (seen in photos of one car) */
/* One drawing thread, in order, starting at row zero for each picture. The
 * two luma rows of a pair share their reduced NV12 row. */
enum { WINDOW_W = 640, WINDOW_H = 384 };
static int window_height(const plane *p, int h)
{
  int available = p->h - top_of(p);
  if (available > WINDOW_H) available = WINDOW_H;
  return (h < available ? h : available) & ~1;
}
static void row_of(u32 *row, const plane *p, int k, const u8 *y, const u8 *uv, int w, int h)      /* row k of the map, dot for dot, with black at both sides; k outside of it: all black */
{
  static u8 luma[WINDOW_W] __attribute__((aligned(64))), chroma[WINDOW_W] __attribute__((aligned(64)));
  int dw = (p->w < WINDOW_W ? p->w : WINDOW_W) & ~1, dh = window_height(p, h);
  if (dw > w) dw = w & ~1;
  if (dw && k >= 0 && k < dh && (w > dw || h > dh)) {
    row_smaller(luma, y, w, h, dw, dh, k, 1);
    if (!(k & 1)) row_smaller(chroma, uv, w, h, dw, dh, k / 2, 2);
    y = luma; uv = chroma; w = dw; k = 0;
  }
  int left = (p->w - w) / 2, in = dw && k >= 0 && k < dh, i = 0;
  int from = in && left > 0 ? left : 0, end = !in ? 0 : left + w < p->w ? left + w : p->w;
  for (; i < from; i++) row[i] = BLACK;
  if (in) {
    const u8 *l0 = y + k * w, *c0 = uv + (k / 2) * w;
    if (left >= 0) { row_colours(row + i, l0, c0, w); i += w & ~15; }
    for (; i < end; i++) {
      int x = i - left, l = (l0[x] - 16) * 298 + 128, u = c0[x & ~1] - 128, v = c0[x | 1] - 128;
      row[i] = colour(ARGB8888, byte((l + 409 * v) >> 8), byte((l - 100 * u - 208 * v) >> 8), byte((l + 516 * u) >> 8));
    }
  }
  for (; i < p->w; i++) row[i] = BLACK;
}

static int make_ready(const plane *p, const u8 *y, const u8 *uv, int w, int h)
{
  u32 dots = (u32)p->w * (u32)p->h;
  if (dots > ready_dots) {
    if (ready) ihu_free(ready);
    ready = ihu_alloc(dots * 4); ready_dots = ready ? dots : 0;
    if (!ready) return 0;
  }
  for (int j = 0; j < p->h; j++) row_of(ready + j * p->w, p, j - top_of(p), y, uv, w, h);
  return 1;
}

static void go_over(const plane *p, u8 *to)
{
  static u16 small[MOST_DOTS];
  if (!to) return;
  for (int j = 0; j < p->h; j++) {
    const u32 *row = ready + j * p->w;
    u8 *o = to + p->start + (u32)j * p->stride;
    if (p->kind == ARGB8888) { copy_large(o, (const u8 *)row, (u32)p->w * 4); continue; }
    for (int i = 0; i < p->w; i++) small[i] = (u16)colour(p->kind, row[i] >> 16 & 255, row[i] >> 8 & 255, row[i] & 255);
    copy_fast(o, small, (u32)p->w * 2);
  }
}

static int buffer_of(const plane *p, u32 at)
{
  int i = 0;
  while (i < buffers && (buffer[i].at != at || buffer[i].bytes != p->bytes)) i++;
  if (i < buffers) return i;
  if (i == MOST_BUFFERS) return -1;
  u8 *old = ihu_alloc(p->bytes), *va = old ? memory_at(at, p->bytes) : 0;
  if (!va) { if (old) ihu_free(old); return -1; }
  copy_fast(old, va, p->bytes);
  buffer[i].at = at; buffer[i].bytes = p->bytes; buffer[i].va = va; buffer[i].old = old; buffer[i].stamp = 0;
  buffers++;
  LOG("[screen] output %d, plane %d has a picture at %x", p->out, p->n, at);
  return i;
}
/* Memory for the two pictures: a piece that the unit's GraphicsLib.dll gives out, as Android Auto+ has it for its map in cars. If it gives none, the
 * first picture of layer 7, or 6, which the unit keeps ready but has never drawn in (blank in every copy from a car).
 * Behind them is noted where the layer was led to before, for a start after this program was ended by force. The library does not take such a piece back then. */
enum { NOTE = 0x4E4F5445, PAGE = 4096, SPARE_FIRST = 6, SPARE_LAST, MOST_TRIES = 20 };      /* MOST_TRIES: to show what the car hides, within WINDOW_MS */
enum { TAKEN_OVER_MS = 40 };                           /* two refreshes of a screen with 60 a second, and some more: until then the chip may still show the last picture */
/* `aside.state`: where the layer is led to.
 *   CARS    to the car's two pictures -> LED, when there is a map to show, and memory for it; -> NEVER, if there is none
 *   LED     to ours -> CARS, at the end or while the map stands still; -> LET_GO; -> NEVER, if the car keeps taking it back, or wants that memory itself
 *   LET_GO  the program has crashed, and the car's are on show again -> LED, if it goes on after all
 *   NEVER   the car's pictures are painted over, until the app starts anew */
enum { CARS, LED, LET_GO, NEVER };
static struct { volatile int state; int slot, layer, shows, tries, leads, bordered; volatile u32 *reg; void *piece; u8 *va; u32 at, room, was[2], *note, led, again; } aside;      /* layer 0: the memory is `piece`; shows: how often the layer was hidden and is shown by us; bordered: a bit for each of our two pictures, it has its black above and below */

static int ours(u32 at) { return at == aside.at || at == aside.at + aside.room; }
static void lead(volatile u32 *reg, u32 first, u32 second) { reg[0] = first; reg[1] = second; }      /* DSA0R, DSA1R: taken over by the chip between two pictures */
static int led(void) { return aside.state == LED || aside.state == LET_GO; }
void display32_crashed(void) { if (led()) { lead(aside.reg, aside.was[0], aside.was[1]); aside.state = LET_GO; } }

static int taken_back(void) { return aside.layer && plane_in_use(aside.layer); }

static int aside_from(const plane *p, u8 *va, u32 at, u32 room, int layer, void *piece)
{
  aside.va = va; aside.at = at; aside.room = room; aside.note = (u32 *)(va + room * 2); aside.layer = layer; aside.piece = piece;
  aside.slot = 0; aside.again = 0; aside.bordered = 0; aside.shows = aside.tries = aside.leads = 0; aside.led = GetTickCount();
  aside.reg = plane_reg(p->n) + PICTURE_1;
  aside.was[0] = p->at; aside.was[1] = p->also;
  aside.note[1] = p->at; aside.note[2] = p->also; aside.note[3] = p->at ^ p->also; aside.note[0] = NOTE;
  aside.state = LED;
  LOG("[screen] output %d, plane %d is led from %x, %x to %s %d, %x", p->out, p->n, p->at, p->also, layer ? "layer" : "memory of our own", layer, at);
  return 1;
}

static int led_before(const plane *p, u32 room)        /* by an earlier start that was ended by force: 1: given back */
{
  volatile u32 *reg = plane_reg(p->n) + PICTURE_1;
  for (u32 k = 1; k <= 2; k++) {                       /* its second picture is on show, or its first */
    u32 at = p->at - (2 - k) * room, all = room * 2 + 16, n[4];
    u8 *va = memory_is(at, all) ? memory_at(p->at + k * room, 16) : 0;
    if (!va) continue;
    memcpy(n, va, 16);
    memory_unmap(va);
    int is = n[0] == NOTE && n[3] == (n[1] ^ n[2]) && n[1] != n[2] && memory_is(n[1], p->bytes) && memory_is(n[2], p->bytes);
    if (!is) continue;
    LOG("[screen] the last start was ended while the layer was led aside: given back to %x, %x", n[1], n[2]);
    lead(reg, n[1], n[2]);
    Sleep(TAKEN_OVER_MS);
    if ((va = memory_at(at, all))) { memset(va, 0, all); memory_unmap(va); }
    return 1;
  }
  return 0;
}

static int aside_begin(const plane *p)
{
  if (led()) return 1;
  if (aside.state == NEVER || p->kind != ARGB8888 || !p->leads) return 0;
  u32 room = (p->bytes + PAGE - 1) & ~(u32)(PAGE - 1), all = room * 2 + 16, at = 0;
  if (!p->also && led_before(p, room)) return 0;       /* with the next look, from the car's own addresses */
  u32 about[8] = { 0 };
  pieces_lock();
  void *it = p->also ? piece_of(p->stride, all, &at, about) : 0;
  u8 *its = it ? memory_at(at, all) : 0;
  if (it && !its) piece_drop(it);
  pieces_unlock();
  if (its) return aside_from(p, its, at, room, 0, it);
  for (int layer = SPARE_LAST; layer >= SPARE_FIRST; layer--) {
    volatile u32 *r = plane_reg(layer);
    at = r[PICTURE_1] & ~15u;
    if (plane_in_use(layer) || r[WIDE] * r[HIGH] * 4 < all || r[WIDE] > MOST_DOTS || r[HIGH] > MOST_DOTS || !memory_is(at, all)) continue;
    u8 *va = memory_at(at, all);
    if (!va) continue;
    u32 *note = (u32 *)(va + room * 2);
    if (note[0] == NOTE && note[3] == (note[1] ^ note[2])) memset(va, 0, all);      /* left by such a start; the layer is not led there any more */
    if (!p->also) { memory_unmap(va); continue; }              /* what the other picture is, is not known */
    u32 some[256], used = 0;
    for (u32 i = 0; i < all && !used; i += sizeof some) {
      u32 n = all - i < sizeof some ? all - i : sizeof some;
      copy_fast(some, va + i, n);
      for (u32 k = 0; k < n / 4; k++) used |= some[k];
    }
    if (used) { LOG("[screen] layer %d has a picture: not taken", layer); memory_unmap(va); continue; }
    return aside_from(p, va, at, room, layer, 0);
  }
  aside.state = NEVER;
  LOG("[screen] no memory that is not in use: the car's pictures are painted over");
  return 0;
}

static void aside_end(void)
{
  if (!led()) return;
  if (aside.shows) for (int i = 0; i < 2; i++) {       /* the car had hidden it, and an old map of its own is not to come back */
    u8 *va = memory_at(aside.was[i], aside.room);
    if (va) { memset(va, 0, aside.room); memory_unmap(va); }
  }
  lead(aside.reg, aside.was[0], aside.was[1]);
  aside.state = CARS;
  Sleep(TAKEN_OVER_MS);                                           /* the last picture is on show until the chip has taken over the addresses */
  if (!taken_back()) memset(aside.va, 0, aside.room * 2 + 16); else memset(aside.note, 0, 16);
  memory_unmap(aside.va);
  if (aside.piece) { piece_drop(aside.piece); aside.piece = 0; }
}

/* The map goes where nothing is on show, then the layer is led there: no half picture is seen. Row by row, each from the processor's own fast memory,
 * and the black above and below only once: the whole picture made ready first, and then copied, took 20 ms beside the middle screen. */
static void aside_show(const plane *p, const u8 *y, const u8 *uv, int w, int h)
{
  static u32 row[MOST_DOTS] __attribute__((aligned(64)));
  static int was_h;
  aside.slot ^= 1;
  u8 *to = aside.va + (aside.slot ? aside.room : 0);
  int top = top_of(p), rows = window_height(p, h), all = !(aside.bordered >> aside.slot & 1);
  if (rows != was_h) { was_h = rows; aside.bordered = 0; all = 1; }
  aside.bordered |= 1 << aside.slot;
  for (int j = all ? 0 : top; j < (all ? p->h : top + rows); j++) {
    row_of(row, p, j - top, y, uv, w, h);
    copy_large(to + p->start + (u32)j * p->stride, (const u8 *)row, (u32)p->w * 4);
  }
  (void)*(volatile u32 *)(to + p->bytes - 4);          /* read back: all has arrived there */
  lead(aside.reg, aside.at + (aside.slot ? aside.room : 0), aside.at + (aside.slot ? aside.room : 0));
  aside.led = GetTickCount(); aside.leads++;
  if (p->hidden && aside.tries < MOST_TRIES && !REG(ORDER_B)) {      /* shown only now that our picture is there. A car that hides it again and again has its reason */
    aside.shows++; aside.tries++;
    if (told(aside.shows)) LOG("[screen] the car had hidden the layer: shown, time %d", aside.shows);
    REG(ORDER_B) = (u32)p->n << (p->n - 1) * 4;
  }
}

static void put_back(void)
{
  aside_end();
  while (buffers) {
    buffers--;
    copy_fast(buffer[buffers].va, buffer[buffers].old, buffer[buffers].bytes);
    memory_unmap(buffer[buffers].va);
    ihu_free(buffer[buffers].old);
  }
}

/* ---- a round ---- */
enum { ROUND_MS = 5, NO_MAP_MS = 100, WINDOW_MS = 10000, NONE_MS = 2000 };      /* NO_MAP: it stands still; WINDOW: see `aside.again`; NONE: no other screen in that time, so there is none */
enum { MOST_AGAIN = 100, SETTLED_MS = 100, MOST_WAITING = 6 };      /* SETTLED, chosen: the chip may give the old addresses until its next picture */
typedef struct { const u8 *y, *uv; int w, h; } dim_picture;
static struct {
  u32 number, shown, seen, last, cost;                 /* of the picture to show, and of the one that is, 0: none; map_pictures at the last one; when that was, and how long it took */
  u32 before[MOST_PLANES];                             /* which picture of the car's was on show, 0: not looked yet */
  u32 drawn, spent, changed, taken;                    /* for the log */
} run;

static void has_drawn(u32 since) { run.cost = GetTickCount() - since; run.drawn++; display_drawn++; run.spent += run.cost; display_ms += run.cost; }
static int car_changed(int i, u32 now) { if (run.before[i] == now) return 0; run.before[i] = now; run.changed++; return 1; }

static int set_up_again(const plane *p, u32 now)       /* the car has done that, and ours is not on show any more: after the unit has slept, say. Where it is to go back to is noted */
{
  int again = aside.state == LET_GO;
  aside.state = LED;
  if (!again && run.shown && (aside.leads > 1 || now - aside.led >= SETTLED_MS)) for (int j = 0; j < 2; j++) {      /* after the first time the old addresses are the car's, later on our own */
    u32 at = aside.reg[j] & ~15u;
    if (ours(at)) continue;
    again = 1;
    if (memory_is(at, p->bytes)) aside.note[1 + j] = aside.was[j] = at;
  }
  if (!again) return 0;
  aside.note[3] = aside.was[0] ^ aside.was[1]; aside.again++; aside.leads = 0; aside.bordered = 0;
  if (told(++run.taken)) LOG("[screen] the car has set the layer up again: %x, %x, time %u", aside.was[0], aside.was[1], run.taken);
  return 1;
}
static void draw_aside(const plane *p, int i, const dim_picture *m, u32 now)
{
  if (aside.reg != plane_reg(p->n) + PICTURE_1) return;      /* one layer is led aside; a car has no second one there */
  int again = set_up_again(p, now);
  car_changed(i, 1u + (u32)p->shown);                  /* unseen now */
  if (run.shown == run.number && !again && !(p->hidden && aside.tries < MOST_TRIES)) return;
  u32 since = GetTickCount();
  aside_show(p, m->y, m->uv, m->w, m->h);
  run.shown = run.number;
  has_drawn(since);
}
static void paint_over(const plane *p, int i, const dim_picture *m)
{
  int b = buffer_of(p, p->at), c = p->also ? buffer_of(p, p->also) : -1;
  if (b < 0 || (!car_changed(i, p->at + (u32)p->shown) && buffer[b].stamp == run.number)) return;
  u32 since = GetTickCount();
  if (ready_plane != i || ready_number != run.number) {
    ready_plane = -1;
    if (!make_ready(p, m->y, m->uv, m->w, m->h)) return;
    ready_plane = i; ready_number = run.number;
  }
  int other = c >= 0 && p->shown;                      /* the one on show first */
  go_over(p, buffer[other ? c : b].va);
  if (c >= 0) go_over(p, buffer[other ? b : c].va);
  buffer[b].stamp = run.number;
  has_drawn(since);
}
static int show_on(const plane *p, int i, const dim_picture *m, u32 now)      /* 0: what there is has to be looked at anew */
{
  if (led() && (taken_back() || p->bytes > aside.room || aside.again > MOST_AGAIN)) {
    LOG("[screen] layer %d is given back: %u bytes, set up again %u times", aside.layer, p->bytes, aside.again);
    put_back();
    aside.state = NEVER;
    return 0;
  }
  if (!led() && aside_begin(p)) run.shown = 0;
  if (led()) draw_aside(p, i, m, now);
  else if (!p->hidden && (aside.state == NEVER || p->kind != ARGB8888 || !p->leads)) paint_over(p, i, m);      /* else an earlier start's has just been given back: with the next look */
  return 1;
}

/* A forced exit can leave the layer pointing at the last map. Only before
 * the drawing thread takes over, and only with a checked pair of saved addresses. */
int display32_left(void)
{
  static plane p[MOST_PLANES];
  if (display_state > 0) return 1;                     /* aside_begin takes care of it now */
  int seen = 0, n = planes(p, 0);
  if (!chip) return 1;
  for (int i = 0; i < n; i++) if (!p[i].middle && p[i].leads && p[i].kind == ARGB8888) {
    seen = 1;
    if (!p[i].also) led_before(&p[i], (p[i].bytes + PAGE - 1) & ~(u32)(PAGE - 1));
  }
  return seen;
}

int display32_run(const volatile int *wanted, int what)
{
  static plane p[MOST_PLANES];
  u32 began = GetTickCount(), window = 0;
  int there = 0, end = DISPLAY_OFF;
  touch_stack(8);
  memset(&run, 0, sizeof run); run.number = 1; ready_plane = -1;
  planes(p, 1);
  for (; *wanted == what; Sleep(ROUND_MS)) {
    u32 now = GetTickCount(), newest = map_pictures;
    dim_picture m;
    if (now - window >= WINDOW_MS) { window = now; aside.again = 0; aside.tries = 0; }      /* only a car that does it all the time is given way to */
    if (!(m.y = map_look(&m.uv, &m.w, &m.h))) { if (buffers || led()) put_back(); Sleep(NO_MAP_MS); continue; }
    /* never more than half of the time, and not while the middle screen is behind: that comes first */
    if (run.seen != newest && now - run.last >= (u32)map_gap() && now - run.last >= 2 * run.cost && carplay_waits() < MOST_WAITING) { run.number++; run.last = now; run.seen = newest; }
    int n = planes(p, 0);
    for (int i = 0; i < n; i++) {
      if (p[i].middle || !p[i].kind || (p[i].hidden && aside.state == NEVER)) continue;      /* a hidden one painted over would show the car's own map at every change */
      there = 1;
      if (!show_on(&p[i], i, &m, now)) break;
    }
    if (!there && now - began > NONE_MS) { end = DISPLAY_NONE; break; }
  }
  put_back();
  LOG("[screen] over: drawn %u times in %u ms, the car's own picture changed %u times in %u ms; it took the layer back %u times", run.drawn, run.spent, run.changed, GetTickCount() - began, run.taken);
  return end;
}
