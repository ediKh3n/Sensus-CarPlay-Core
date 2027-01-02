/* map.c - the iPhone's own map for the driver display (DIM): has inside.c put into the unit's DiPO.exe (into.c), takes from there what the iPhone sends for a
 * second screen, and gives it to a decoder of its own (map_video.c). display.c draws what comes out. See inside.c for how the iPhone is asked.
 * From Lysview 2.0 by Zephyre195. Changed for this core: 60 pictures a second can be asked for, the middle screen keeps its own 60, and the map is
 * turned off when the middle screen falls behind beside it (dim_watch).
 *
 * Everything runs on carplay.c's thread and is in memory only: when the unit restarts, it is as it was. The code stays in DiPO.exe when
 * the app ends, as the iPhone is connected with it; the next start finds it there. If the iPhone cannot connect with it three times, or the unit went
 * down twice right after it had connected, it is turned off by itself. Nothing of this runs before dim_map() is called. */
#include "car.h"
#include "h264.h"
#include "inside.h"

volatile int dim_state, dim_rate;                      /* DIM_..., and what was chosen last */
/* What the page asks for, one word each: the map is wanted; that was said anew; what it looks like was. give_up() takes `on` back */
static volatile int on, changed, forget_adapters, looks_new;
enum { LOOK_STEPS = 1, LOOK_ALL };                     /* looks_new: only the zoom or the size, or the address too */

/* There are three states, each changed in one place. All of it is carplay.c's thread's.
 *
 * `part`: our part in DiPO.exe.
 *   IDLE      no iPhone is told of a map -> FOLLOWED, once our code is there and the page wants the map
 *   FOLLOWED  the next iPhone is told, and what it sends is taken, decoded and shown -> UNSEEN, when the page does not want it any more; -> IDLE, if it is given up
 *   UNSEEN    the iPhone goes on sending, and it is decoded on: turned on again, it needs every picture -> FOLLOWED; -> IDLE, when the stream ends
 *   all -> IDLE, if DiPO.exe ends.
 * `stream`: what comes of the iPhone's map.
 *   NONE      nothing
 *   BEGUN     there is a stream, and its settings have not come -> FIRST
 *   FIRST     only a whole picture helps, and the iPhone sends the first one by itself -> FLOWS
 *   FLOWS     pictures come and are decoded -> FIRST, with new settings; -> BROKEN
 *   BROKEN    one is missing: a whole one has to be asked for -> ASKED
 *   ASKED     that has been done -> FLOWS, when it comes; once more after a while; -> OVER, if it does not come or does harm
 *   OVER      none will come before the iPhone's next connection
 *   all -> NONE, when the stream ends or the cable is pulled; -> BEGUN, when a new one comes.
 * `aside.state`: how far the map makes way for the middle screen: NOT; UNDRAWN: the car's own is shown again; UNDECODED: nor is it decoded any more, which is not to be
 * undone before the iPhone connects anew. */
enum { IDLE, FOLLOWED, UNSEEN };
enum { NONE, BEGUN, FIRST, FLOWS, BROKEN, ASKED, OVER };
enum { ASIDE_NOT, UNDRAWN, UNDECODED };
static int part, stream;
static struct { int state, strikes, returns; u32 live_since, full_since, calm; } aside;      /* strikes: bad times in a row; since when CarPlay is live, and its pictures wait */
static int look_back;
static map_offer next;                                 /* last successful write, not necessarily what this phone was told */
/* what one that connects may say of itself, see who_is() in inside.c. Of the first three their number counts too */
static const char *const WORDS[INSIDE_WORDS] = { "sourceVersion", "osVersion", "osBuildVersion", "model", "name", "osName", "deviceID", "macAddress", "sessionUUID", "timingPort", "timingProtocol", "timingPeerInfo",
  "ekey", "eiv", "et", "features", "extendedFeatures", "enabledFeatures", "supportedFeatures", "groupUUID", "sessionCorrelationUUID", "statsCollectionEnabled", "keepAliveLowPower", "isScreenMirroringSession" };

static u32 there;                                      /* where our memory is in DiPO.exe (into.c), once it is ready for the map */
static struct { u32 infos, sessions, setups, asked, came, ended, bad, port, error, sealed, sent_w, sent_h, sent_mm, sent_fps; } is, was;
#define AT(what) (there + (u32)__builtin_offsetof(inside, what))
typedef char counters_check[__builtin_offsetof(inside, sent_fps) - __builtin_offsetof(inside, infos) + 4 == sizeof is ? 1 : -1];

/* what the map needs of what into.c puts there. 1: it is ready; 0: not yet; below 0: DIM_... */
static int ready(u32 now)
{
  int r = !dipo_map ? INTO_OTHER : into_ready(now);
  if (r == INTO_OTHER || (r > 0 && !into_has_map)) return DIM_OTHER;
  if (r <= 0) return r ? DIM_CLOSED : 0;
  there = into_at;
  u32 room = 0;
  if (!dipo_peek(AT(room), &room, 4)) { there = 0; return 0; }
  if (!room) {                                         /* 1.5 MB, so not before it is wanted */
    inside *p = ihu_alloc(sizeof *p);
    u32 texts = __builtin_offsetof(inside, key_url), text_bytes = __builtin_offsetof(inside, on) - texts;
    u32 at = into_room(INSIDE_ROOM + INSIDE_RING), ring = at + INSIDE_ROOM;
    if (!p || !at) { LOGE("[map] no memory in DiPO.exe, error %u", GetLastError()); if (p) ihu_free(p); return DIM_CLOSED; }
    for (int i = 0; i < INSIDE_WORDS; i++) fmt(p->words[i], sizeof p->words[i], "%s", WORDS[i]);
    fmt(p->key_url, sizeof p->key_url, "initialURL"); fmt(p->key_features, sizeof p->key_features, "enabledFeatures"); fmt(p->alt, sizeof p->alt, "altScreen");
    fmt(p->areas, sizeof p->areas, "viewAreas"); fmt(p->key_first, sizeof p->key_first, "initialViewArea"); fmt(p->key_safe, sizeof p->key_safe, "safeArea");
    fmt(p->key_x, sizeof p->key_x, "originXPixels"); fmt(p->key_y, sizeof p->key_y, "originYPixels"); fmt(p->show, sizeof p->show, "showUI"); fmt(p->extended, sizeof p->extended, "extendedFeatures");
    fmt(p->zoom, sizeof p->zoom, "changeMapZoomLevel"); fmt(p->key_zoom, sizeof p->key_zoom, "zoomDirection");
    fmt(p->id, sizeof p->id, "b8000000-5056-4d41-8000-0000000000b8");
    int ok = dipo_poke(AT(words), p->words, sizeof p->words) && dipo_poke(AT(key_url), p->key_url, text_bytes) && dipo_poke(AT(ring), &ring, 4) && dipo_poke(AT(room), &at, 4);      /* room is last: with it, all is there */
    ihu_free(p);
    if (!ok) return DIM_CLOSED;
    LOG("[map] %u KB for its pictures at %x", (INSIDE_ROOM + INSIDE_RING) >> 10, at);
  }
  return 1;
}

/* How the map's connection ended, as only the code inside sees it: whether the iPhone, the network or we ended it. With the time in the log's own numbers, it can be compared
 * with when the middle screen's stream was over ("iPhone 4, ..., stream 0", at most a look later). Three times both ended at once while CarPlay ran, and nothing said why */
static void say_end(void)
{
  struct { u32 how, what, part, at; } end;
  if (!dipo_peek(AT(end_how), &end, sizeof end)) return;
  char why[96];
  if (end.how == END_CLOSED) fmt(why, sizeof why, "the iPhone has closed it, %u bytes of a piece had come", end.part);
  else if (end.how == END_ERROR) fmt(why, sizeof why, "the network's error %u, %u bytes of a piece had come", end.what, end.part);
  else if (end.how == END_OURS) fmt(why, sizeof why, "we closed it, as the iPhone asked for the next one");
  else if (end.how == END_PIECE) fmt(why, sizeof why, "we closed it: a piece of %u bytes, of kind %u", end.what, end.part);
  else fmt(why, sizeof why, "we closed it: a picture could not be opened, %u bytes", end.what);
  LOG("[map] its connection ended at %d.%03d: %s", end.at / 1000, end.at % 1000, why);
}

/* ---- the stream ---- */
static u8 *record;
static u32 at, frames, ring_at, began_at;              /* ring_at: the ring in DiPO.exe, which stays where it is while a stream runs */
static h264_sps shape;                                 /* what the decoder is open for; width 0: it is not */
static struct { int tries, all, harm, live; u32 at, keys; } ask;      /* since the last answer; since the stream began; harm: it has done some before; carplay_live at the last round; when; carplay_keys() then */
enum { MOST_ASKS = 3, MOST_ASKS_ALL = 10, ASK_EVERY = 2000, ANSWER_MS = 1500, CONNECTS_MS = 1000 };      /* ANSWER: a picture of the middle screen that comes within that is no answer to it. CONNECTS: not asked while anything still connects */

static void stream_to(int next)
{
  if (stream == ASKED && next != ASKED) map_asking(0);
  stream = next;
}
static void decoder_end(void) { if (shape.width) map_stop(); shape.width = 0; }
static void stream_ends(void) { decoder_end(); stream_to(NONE); }

/* An iPhone sends one whole picture of the map by itself, the first, so no picture may be left out: they wait in the ring. If that one is gone, it is
 * asked for another (key_wanted in inside.c). Lysview 2.0 asked in a way that gave one of the middle screen instead, 965 times in a car, and CarPlay's
 * picture ended with that. So it is asked a few times only, and never again once it answers with the middle screen or CarPlay ends. */
static void broken(const char *why)
{
  if (stream == BROKEN || stream == ASKED || stream == OVER) return;
  LOG("[map] %s: a whole one is needed", why);
  stream_to(BROKEN);
}
static void asked_enough(const char *why)
{
  LOGE("[map] %s: no map before the iPhone's next connection", why);
  stream_to(OVER);
}
static void ask_for_key(u32 now, int session)
{
  static const u32 yes = 1;
  int live = carplay_live, ended = ask.live == LIVE_YES && live != LIVE_YES;
  ask.live = live;
  if (stream != BROKEN && stream != ASKED) return;
  if (session != COMING && session != STARTED) return;            /* the cable was pulled: that ends CarPlay too, and says nothing about the asking */
  if (stream == ASKED) {
    if (ended) { ask.harm = 1; asked_enough("CarPlay's picture ended after it was asked for"); return; }
    if (now - ask.at >= ANSWER_MS && live == LIVE_YES && carplay_keys() != ask.keys) { ask.harm = 1; asked_enough("the iPhone sent a picture of the middle screen instead"); return; }
    if (now - ask.at < ASK_EVERY) return;
  }
  if (ask.harm || ask.tries >= MOST_ASKS || ask.all >= MOST_ASKS_ALL) { asked_enough(ask.harm ? "asking did harm before" : "no whole picture came"); return; }
  if (session != STARTED || live == LIVE_ASKED || now - began_at < CONNECTS_MS) return;
  ask.keys = carplay_keys(); ask.at = now; ask.tries++; ask.all++;
  map_asking(1); stream_to(ASKED);
  LOG("[map] the iPhone is asked for a whole picture, time %d", ask.tries);
  if (!dipo_poke(AT(key_wanted), &yes, 4)) asked_enough("it cannot be asked");
}

enum { BLOCK = 16, WIDEST = 1280, HIGHEST = 1024 };    /* what H.264 counts in; the most that the decoder takes, as in h264/decoder.h */
static void settings(const u8 *a, u32 n, u32 now)      /* an "avcC" record: the stream's settings, each with its length in two bytes */
{
  static u8 o[INSIDE_SETTINGS + 64];
  u32 m = 0, k = 6;
  h264_sps s;
  char h[120];
  int good = 0;
  LOG("[map] settings, %u bytes: %s", n, hex_text(h, sizeof h, a, n, 38));
  if (n < 8 || n > INSIDE_SETTINGS || a[0] != 1) return;
  for (int set = 0; set < 2; set++) {
    for (int c = set ? k < n ? a[k++] : 0 : a[5] & 31; c > 0; c--) {
      u32 l = k + 2 <= n ? (u32)a[k] << 8 | a[k + 1] : ~0u;
      if (l > n - k - 2 || k + 2 > n || m + 4 + l > sizeof o) { LOGE("[map] settings that cannot be read"); return; }
      if (!set && !good) good = h264_read_sps(&s, a + k + 2, l);
      memset(o + m, 0, 3); o[m + 3] = 1; memcpy(o + m + 4, a + k + 2, l);
      m += 4 + l; k += 2 + l;
    }
  }
  if (!good || s.width < BLOCK || s.height < BLOCK || s.width > WIDEST || s.height > HIGHEST) { LOGE("[map] a stream that cannot be shown"); return; }
  if (s.width != shape.width || s.height != shape.height) {
    shape = s;
    LOG("[map] the iPhone sends %dx%d, profile %d, level %d", s.width, s.height, s.profile, s.level);
    map_start((s.width + BLOCK - 1) & ~(BLOCK - 1), (s.height + BLOCK - 1) & ~(BLOCK - 1), 0, 0, s.width, s.height);
  }
  if (stream == BEGUN || stream == FLOWS) stream_to(FIRST);
  map_push(o, m, now, H264_SETTINGS);
}

static void picture(u8 *p, u32 n, u32 now)
{
  h264_info i;
  if (!shape.width) return;
  if (map_lost) { map_lost = 0; broken("a broken picture"); }
  h264_take(&i, p, n);
  if (!i.starts || i.bad || !(i.types & H264_PARTS)) return;
  if (stream != FLOWS && !(i.types & H264_KEY)) return;
  if (stream == ASKED) LOG("[map] a whole picture came %u ms after it was asked for", now - ask.at);
  ask.tries = 0; frames++;
  stream_to(FLOWS);
  map_push(p, n, now, i.types);
}

static int from_ring(u32 from, u8 *to, u32 n)
{
  u32 k = from & (INSIDE_RING - 1), first = INSIDE_RING - k < n ? INSIDE_RING - k : n;
  return ring_at && dipo_peek(ring_at + k, to, first) && (first == n || dipo_peek(ring_at, to + first, n - first));
}

static void begin(u32 now)                             /* a stream that runs already, or a new one */
{
  u32 n = 0, start = 0, put = 0;
  if (!record && !(record = ihu_alloc(INSIDE_ROOM + 8))) return;
  shape.width = 0; frames = 0; ask.tries = ask.all = 0; began_at = now;
  stream_to(BEGUN);
  if (!dipo_peek(AT(ring), &ring_at, 4)) ring_at = 0;
  if (!dipo_peek(AT(start), &start, 4) || !dipo_peek(AT(put), &put, 4)) return;
  at = start;
  if (put - start <= INSIDE_RING) return;              /* all of it is there still */
  at = put;
  if (dipo_peek(AT(settings_bytes), &n, 4) && n && n <= INSIDE_SETTINGS && dipo_peek(AT(settings), record, n)) settings(record, n, now);
  broken("its first picture is gone");
}

/* All that has come is read at once, and looked at here: each read of DiPO.exe's memory is a call into the system, however little is read */
static void take(u32 now)
{
  enum { LEAST_ROOM = 2 };                             /* settings and a picture */
  u32 put;
  if (!record || !dipo_peek(AT(put), &put, 4)) return;
  while (at != put && !(shape.width && map_room() < LEAST_ROOM)) {
    u32 have = put - at, n = have < INSIDE_ROOM + 8 ? have : INSIDE_ROOM + 8, done = 0, then = put;
    int ok = have <= INSIDE_RING && from_ring(at, record, n) && dipo_peek(AT(put), &then, 4) && then - at <= INSIDE_RING;      /* nothing was written over it meanwhile */
    while (ok && done + 8 <= n && !(shape.width && map_room() < LEAST_ROOM)) {
      u32 head[2], whole;
      memcpy(head, record + done, 8);
      whole = (head[0] + 3) & ~3u;
      if (head[0] > INSIDE_ROOM || whole + 8 > have - done) { ok = 0; break; }
      if (whole + 8 > n - done) break;                 /* the rest of it comes with the next read: the first one of a read always fits */
      u8 *data = record + done + 8;
      done += 8 + whole;
      if (head[1] == 1) settings(data, head[0], now); else picture(data, head[0], now);
    }
    at += done;
    if (!ok || (have != done && have - done < 8)) { at = then; broken("too late for a picture"); return; }
  }
}

/* ---- */
static volatile u32 told;                              /* this phone's rate, read by the display thread until replug; 0: none */
static u32 gone;                                       /* the stream, by is.came, that ended with a pulled cable: inside it waits on */
static void give_up(int why) { LOGE("[map] turned off: %d", why); stream_ends(); part = IDLE; on = 0; dim_state = why; map_mark(0); }

/* ---- adapters that mix up the two screens ----
 * An adapter in the iPhone's place, for CarPlay without a cable, can take the second screen for the first. It then has the iPhone draw the middle screen in the
 * map's size, whatever size that one is told, and never asks for the map: a small picture here, and a torn one on the car's own CarPlay page, which expects
 * its own size (both seen in a car). No iPhone is told that size for its middle screen. So what such an adapter says of itself is kept, and from its next connection on it
 * is told of one screen, while an iPhone, or an adapter that asks for the map, has the map as ever. */
static struct { u32 who, left_out, has, number[INSIDE_NUMBERS], from_mac, mixed, offered; } it;      /* who is connected */
typedef char it_check[__builtin_offsetof(inside, offered) - __builtin_offsetof(inside, who) + 4 == sizeof it ? 1 : -1];
static u32 before, not_for[INSIDE_KNOWN], asks_for_map;        /* those that are kept, the newest first; one that did ask for the map */
static int mixes(void) { return it.mixed && it.mixed == is.sessions; }
static void known_ones(int keep)
{
  for (int i = 0; i < INSIDE_KNOWN; i++) {
    wchar_t name[16];
    wsprintfW(name, L"map-not-%d", i);
    if (!keep) not_for[i] = noted(name, 0); else if (not_for[i]) noted(name, not_for[i]); else keep_mark(name, 0);
  }
}
static int no_map_for(u32 who, int from_now_on)        /* 0: there is nothing to know it by */
{
  int n = 0;
  u32 all[INSIDE_KNOWN + 1] = { 0 };
  if (from_now_on) all[n++] = who;
  for (int i = 0; i < INSIDE_KNOWN; i++) if (not_for[i] && not_for[i] != who) all[n++] = not_for[i];
  memcpy(not_for, all, sizeof not_for);
  known_ones(1);
  return dipo_poke(AT(not_for), not_for, sizeof not_for);
}
/* It waits to be asked for its screen, as an iPhone does, and no adapter that was seen: so it only says the same of itself as one of those.
 * `it` is the one that is connected only while the map is on: without that nobody puts our pointers into a new server, and what is there is of the one before (in a car the adapter was forgotten so) */
void map_iphone(void)
{
  if (!there || !on || !dipo_peek(AT(who), &it, sizeof it) || !it.left_out) return;
  LOG("[map] this one waits to be asked for its screen, as an iPhone: it is told of the map from its next connection on");
  it.left_out = 0; told = 0;
  no_map_for(it.who, 0);
}

static int here(u32 yes)                               /* a sign of life, without which no iPhone is told of the second screen: see heard() in inside.c */
{
  u32 time = yes ? GetTickCount() | 1 : 0;
  return dipo_poke(AT(on), &time, 4);
}
/* The app ends, and the car's own CarPlay page may come up: whoever connects from now on is told of one screen, as without this app. A phone that was told of two
 * just before is answered all the same. */
void map_leave(void) { if (there) here(0); }
static char address[sizeof ((inside *)0)->url];         /* the last one that DiPO.exe has */
static int tell(u32 want)                              /* what the next iPhone is to be told */
{
  int zoom = dim_looks[LOOK_ZOOM];
  static int read;
  if (!read) { read = 1; known_ones(0); }
  map_offer as;
#define OFFSET(f) (__builtin_offsetof(inside, f) - __builtin_offsetof(inside, width))
  _Static_assert(OFFSET(height) == 4 && OFFSET(wide_mm) == 8 && OFFSET(high_mm) == 12 &&
                 OFFSET(fps) == 16 && OFFSET(safe) == 20 && OFFSET(room) == sizeof as, "map offer layout");
#undef OFFSET
  look_size(&as);
  memset(address, 0, sizeof address);
  look_address(address, sizeof address);
  if (!dipo_poke(AT(url), address, sizeof address) || !dipo_poke(AT(zoom_to), &zoom, 4) ||
      !dipo_poke(AT(width), &as, sizeof as) || !dipo_poke(AT(not_for), not_for, sizeof not_for) || !here(want)) return 0;
  next = as;
  return 1;
}

/* Chosen anew while the map is there: the zoom goes on from where it is by itself, and for the rest the iPhone is given the address once more. In a car it
 * followed at once (klusekP/SensusCarPlay-Source, pull request 45, which did the same from a receiver of its own) */
static void look_anew(void)
{
  static const u32 yes = 1;
  int all = looks_new == LOOK_ALL;
  looks_new = 0;
  if (!tell(1)) { map_gone(); return; }
  if (!all || stream == NONE || stream == OVER) return;
  LOG("[map] the iPhone is told what it is to look like now: %s", address);
  dipo_poke(AT(show_wanted), &yes, 4);
}
void map_look_new(int all) { if (all) looks_new = LOOK_ALL; else if (!looks_new) looks_new = LOOK_STEPS; }

int map_gap(void) { enum { GAP_60 = 15, GAP_30 = 30 }; return told > 30 ? GAP_60 : GAP_30; }      /* ms from one picture on the driver display to the next, at least: its chip takes over a new one 60 times a second */

/* The middle screen comes first */
static void step_aside(const char *why)
{
  aside.strikes = aside.calm = 0;
  if (aside.state == ASIDE_NOT) { aside.state = UNDRAWN; LOGE("[map] the middle screen falls behind beside it (%s): not drawn any more", why); display_show(0); }
  else { aside.state = UNDECODED; LOGE("[map] and still does (%s): not decoded any more either", why); decoder_end(); stream_to(OVER); }
}
static int beside(void) { return stream != NONE && aside.state != UNDECODED; }      /* the map takes something from the middle screen */
/* at once: pictures of the middle screen wait for their decoder, which loses them, and with them the stream, when it has no room for more. Not at the beginning,
 * as they wait there until the decoder is open, nor while the car has the screen and for three seconds after that (carplay_lent 2): then a second's pictures come
 * at once. In an XC60 of 2019 with a 3.2 the map was taken away 0.12 s after the first of them, in two of three returns from the camera.
 * 10 are a sixth of a second: the decoder needs up to a tenth for the first one (VIDEO_SLOTS) */
static void look_at_middle(u32 now)
{
  enum { BEGINS_MS = 3000, MANY_WAIT = 10, LONG_MS = 100, LONGER_MS = 300 };      /* LONGER: once it is not drawn any more, which is to help first */
  enum { CALM_MS = 10000, FEW_WAIT = 4, MOST_RETURNS = 3 };      /* two good watch periods, with room for the next burst */
  if (carplay_live != LIVE_YES || carplay_lent || !beside()) {
    aside.live_since = aside.full_since = aside.calm = 0; aside.strikes = 0;
    return;
  }
  if (!aside.live_since) aside.live_since = now | 1;
  int waiting = carplay_waits();
  if (aside.state == UNDRAWN && aside.returns < MOST_RETURNS) {
    if (aside.strikes || waiting > FEW_WAIT) aside.calm = 0;
    else if (!aside.calm) aside.calm = now | 1;
    else if ((int)(now - aside.calm) >= CALM_MS) {
      aside.calm = 0; aside.state = ASIDE_NOT; aside.returns++;
      LOG("[map] the middle screen has kept up for %d s: drawn again, time %d", CALM_MS / 1000, aside.returns);
    }
  }
  if ((int)(now - aside.live_since) < BEGINS_MS || waiting <= MANY_WAIT) { aside.full_since = 0; return; }
  if (!aside.full_since) aside.full_since = now | 1;
  if ((int)(now - aside.full_since) >= (aside.state == UNDRAWN ? LONGER_MS : LONG_MS)) { aside.full_since = 0; step_aside("its pictures wait"); }
}
/* and every five seconds, how it does on the whole: two bad times in a row are one too many. Bad: fewer than 85 of 100 are decoded, or fewer than 20 are drawn though 30 come */
void dim_watch(u32 came, u32 decoded, u32 drawn)
{
  enum { SOME = 10, DECODED = 85, MANY = 30, LEAST_DRAWN = 20, STRIKES = 2 };
  int bad = (came >= SOME && decoded * 100 < came * DECODED) || (came >= MANY && drawn < LEAST_DRAWN);
  if (!on || !beside() || carplay_lent || !bad) { aside.strikes = 0; return; }
  LOG("[map] the middle screen does badly beside it: a second, %u came, %u decoded, %u drawn", came, decoded, drawn);
  if (++aside.strikes == STRIKES) step_aside("on the whole");
}

static void numbers(u32 now)                           /* every five seconds: what it does and what it takes */
{
  enum { EVERY_MS = 5000, STALE_MS = 8000 };           /* STALE: it has not been asked in between, so the sums are of something else */
  static u32 from, frames_then, pictures_then, drawn_then, ms_then, drawing_then;
  u32 t = now - from;
  if (from && t < EVERY_MS) return;
  if (from && t < STALE_MS && stream != NONE && frames > frames_then)
    LOG("[map] a second: %u came, %u ready, %u drawn; the processor was at it for %u ms, drawing took %u ms; %d places free", (frames - frames_then) * 1000 / t, (map_pictures - pictures_then) * 1000 / t,
        (display_drawn - drawn_then) * 1000 / t, (map_ms - ms_then) * 1000 / t, (display_ms - drawing_then) * 1000 / t, map_room());
  from = now | 1; frames_then = frames; pictures_then = map_pictures; drawn_then = display_drawn; ms_then = map_ms; drawing_then = display_ms;
}

/* ---- the iPhone: does it get connected with the map, or is that what keeps it away? ----
 *   AWAY   none is connected with CarPlay -> CAME
 *   CAME   one is -> STAYS, after STAYS_MS
 *   STAYS  it has been there for so long that the map does no harm */
enum { AWAY, CAME, STAYS };
enum { STAYS_MS = 20000, TRY_EVERY_MS = 5000, MOST_TRIES = 3 };      /* an iPhone asks several times while it connects: that is one try */
static struct { int state, tries; u32 since, tried_at; } phone;
static void phone_look(u32 now, int there_now)
{
  static const u32 no = 0;
  if (!there_now && phone.state != AWAY) {             /* a pulled cable does not end the stream inside */
    phone.state = AWAY; aside.returns = 0;
    gone = is.came;
    dipo_poke(AT(key_wanted), &no, 4);                 /* the session that it would be asked with is gone */
    stream_ends();
  } else if (there_now && phone.state == AWAY) { phone.state = CAME; phone.since = now; }
  else if (phone.state == CAME && now - phone.since > STAYS_MS) { phone.state = STAYS; phone.tries = 0; map_trying(0); }
}
static void phone_asks(u32 now)                        /* one has asked what the car has, and was told of the map */
{
  map_trying(1);
  if (phone.state != AWAY || (phone.tried_at && now - phone.tried_at <= TRY_EVERY_MS)) return;
  phone.tried_at = now | 1; phone.tries++;
}

/* ---- a round ---- */
enum { TAKE_MS = 8, LOOK_MS = 100, SHOW_AGAIN_MS = 10000, ASKED_MS = 20000 };      /* TAKE: half a picture at 60 a second. ASKED: an iPhone that has not begun to send by then does not */
static u32 taken, since;                               /* since: an iPhone was told of the map, or we have begun */
static int counters(void)                              /* what our code in DiPO.exe has counted, in `is`. 0: it cannot be read */
{
  if (!dipo_peek(AT(infos), &is, sizeof is)) return 0;
  if (is.ended != was.ended) say_end();
  return 1;
}
static int sent(void) { return is.came != is.ended && is.came != gone; }      /* the iPhone sends a map */

static void unseen(u32 now, int session)               /* UNSEEN */
{
  if (now - taken < TAKE_MS) return;
  taken = now;
  int here_now = session == COMING || session == STARTED;
  phone_look(now, here_now);
  if (!here_now || !counters() || !is.port || is.came != was.came || !sent()) { stream_ends(); part = IDLE; return; }
  if (beside()) take(now);
}

static int follow(u32 now)                             /* IDLE -> FOLLOWED. 0: not yet */
{
  if (!there) {
    int r = ready(now);
    if (r < 0) give_up(r);
    if (r <= 0) return 0;
  }
  into_ready(now);
  if (!dipo_peek(AT(infos), &is, sizeof is) || !dipo_peek(AT(who), &it, sizeof it) || !tell(1)) { map_gone(); return 0; }
  if (is.sessions != was.sessions) aside.returns = 0;
  was = is; since = now; gone = is.port ? 0 : is.came; part = FOLLOWED;
  told = is.sent_fps;
  if (sent()) begin(now); else told = 0;               /* sent: turned on again, or the app was started anew meanwhile */
  return 1;
}

static int how_it_stands(u32 now)                      /* DIM_..., the most important first */
{
  if (phone.state != AWAY && ((it.who && it.left_out) || mixes())) return DIM_NOT_THIS;
  if (stream != NONE && map_failed) return DIM_NO_DECODER;
  if (aside.state != ASIDE_NOT) return DIM_TOO_SLOW;
  if (phone.state == AWAY && stream == NONE) return DIM_WAITS;
  if (told != next.fps || is.sent_w != next.width || is.sent_h != next.height || is.sent_mm != next.wide_mm || stream == OVER) return DIM_REPLUG;
  if (stream == FLOWS) return DIM_LIVE;
  return stream == BROKEN || stream == ASKED || now - since < ASKED_MS ? DIM_ASKED : DIM_NONE;
}
static void show(u32 now)
{
  static u32 shown_at;
  int live = stream == FLOWS && !map_failed && aside.state == ASIDE_NOT;
  if (!live && display_state == DISPLAY_MAP) display_show(0);
  if (!live || display_state > 0 || (display_state == DISPLAY_NONE && shown_at && now - shown_at <= SHOW_AGAIN_MS)) return;
  shown_at = now | 1;
  display_show(1);
}
static void look(u32 now)                              /* FOLLOWED, ten times a second */
{
  if (!counters()) return;
  if (memcmp(&is, &was, sizeof is))
    LOG("[map] told %u times, connected %u, asked for streams %u, for the map %u; the stream has come %u, ended %u; port %u, kind of key %u, bad %u, error %x", is.infos, is.sessions, is.setups, is.asked, is.came, is.ended, is.port, is.sealed, is.bad, is.error);
  if (is.sessions != was.sessions) { aside.returns = aside.calm = 0; }
  if (is.sessions != was.sessions || is.setups != was.setups) {
    u32 then = it.who;
    if (dipo_peek(AT(who), &it, sizeof it) && (it.who != then || is.sessions != was.sessions))
      LOG("[map] who connects is %x: words %x, numbers %u %u %u%s%s", it.who, it.has, it.number[0], it.number[1], it.number[2], it.from_mac ? ", an address as Linux makes it" : "",
          it.left_out ? ": known to mix up the two screens, so it is told of one" : "");
  }
  if (is.asked != was.asked) asks_for_map = it.who;
  if (is.infos != was.infos) { told = is.sent_fps; since = now; phone_asks(now); }
  if (phone.tries > MOST_TRIES) { was = is; tell(0); give_up(DIM_GIVEN_UP); return; }
  if (is.came != was.came) { decoder_end(); begin(now); aside.state = ASIDE_NOT; aside.strikes = aside.calm = 0; }
  if (!sent()) stream_ends();
  was = is;
  if (stream == FLOWS && !map_failed && aside.state == ASIDE_NOT && phone.state != AWAY) phone.tries = 0;      /* it connects with the map: that a wireless adapter keeps losing it is no reason to turn the map off for good */
  dim_state = how_it_stands(now);
  show(now);
  numbers(now);
}

int map_idle(void) { return !on && !changed && part == IDLE && !look_back && display_state != DISPLAY_MAP; }

void map_beat(u32 now, int session)                    /* session: COMING, STARTED: an iPhone is there */
{
  enum { HEARTBEAT_MS = 1000 };                        /* see heard() in inside.c */
  static u32 looked, looked_back, here_at;
  if (look_back && now - looked_back >= HEARTBEAT_MS) {
    const picture_way *way = dipo_at->kind->way;
    looked_back = now; look_back = way->map_restore && !way->map_restore();
  }
  if (changed) {
    changed = 0; phone.tries = 0; aside.strikes = aside.calm = 0;
    if (aside.state == UNDRAWN) aside.state = ASIDE_NOT;
    if (forget_adapters) {                             /* only this thread owns the list and the DiPO.exe connection */
      forget_adapters = 0;
      before = asks_for_map = 0;
      memset(not_for, 0, sizeof not_for);
      known_ones(1);                                   /* tell() below also clears the copy in DiPO.exe */
    }
    if (there && !tell((u32)on)) map_gone();
    if (!on) dim_state = DIM_OFF;
    else if (dim_state <= 0) dim_state = DIM_WAITS;
  }
  if (!on && part == FOLLOWED) part = UNSEEN;
  if (on && part == UNSEEN) part = FOLLOWED;
  if (!on) {
    if (display_state == DISPLAY_MAP) display_show(0);
    if (part == UNSEEN) unseen(now, session);
    return;
  }
  if (part == IDLE) { if (!follow(now)) return; } else into_ready(now);
  if (now - here_at >= HEARTBEAT_MS) { here_at = now; if (!here(1)) { map_gone(); return; } }
  if (looks_new) { look_anew(); if (!there) return; }
  phone_look(now, session == COMING || session == STARTED);
  if (now - looked >= LOOK_MS) { looked = now; look(now); }
  if (part != FOLLOWED) return;
  look_at_middle(now);
  if (beside() && now - taken >= TAKE_MS) { taken = now; take(now); }
  ask_for_key(now, session);
}

void map_middle(int w, int h)                          /* the middle screen's picture has come, in this size: see "adapters that mix up the two screens" */
{
  /* Match the offer this phone actually received, including while a
   * different scale is pending. A normal main picture needs no reads. */
  if (!there || w == FULL_W) return;
  if (!dipo_peek(AT(infos), &is, sizeof is) || (u32)w != is.sent_w || (u32)h != is.sent_h) return;
  if (!dipo_peek(AT(who), &it, sizeof it) || mixes() || !it.offered || (!it.who && it.offered != OFFER_BLIND)) return;
  LOGE("[map] the middle screen comes in the map's size, %dx%d: an adapter that mixes up the two", w, h);
  if (on) map_trying(0);                               /* it has connected */
  const char *why = before && is.sessions == before + 1 ? "the one before it said something else" : it.who == asks_for_map ? "one that asks for the map says the same" : 0;
  for (int i = 0; i < INSIDE_KNOWN; i++) if (not_for[i] == it.who) why = "it is known already, and was told of the second screen all the same";
  /* A blind offer could not consult the list. Even a repeat is no evidence
   * against the fingerprint. Learn a new one when possible, never disable all. */
  int blind = it.offered == OFFER_BLIND;
  before = blind ? 0 : is.sessions;
  int learned = it.who && !why && no_map_for(it.who, 1);
  if (learned || blind) {
    it.mixed = is.sessions; dipo_poke(AT(mixed), &is.sessions, 4);
    if (learned) LOG("[map] %x is told of one screen from its next connection on", it.who);
    else LOG("[map] /info came before identification: skipping the map for this connection");
    return;
  }
  if (!on) return;
  LOGE("[map] what it says of itself is of no use: %s", why ? why : "could not save the adapter");
  tell(0);
  give_up(DIM_MIXED_UP);
}

void map_gone(void) { stream_ends(); part = IDLE; phone.state = AWAY; memset(&aside, 0, sizeof aside); there = before = asks_for_map = 0; if (on) dim_state = DIM_WAITS; }      /* DiPO.exe has ended, and with it all that was in it */
/* An orderly end: the unit did not go down, so no mark may tell the next start that it did. The map's decoder takes its own away as it closes, and
 * map_closed() waits for that only if it has been stopped. */
void map_end(void) { stream_ends(); map_trying(0); map_asking(0); }
void dim_map(int rate)
{
  if (rate && !on) forget_adapters = 1;                /* explicit off to on, never map_was_on() or a rate change */
  if (rate) dim_rate = rate > 30 ? 60 : 30;
  on = rate != 0; map_mark(rate ? dim_rate : 0); changed = 1;
  ask.harm = 0; keep_mark(L"key-bad", 0);             /* chosen anew: it may be tried again */
}
void dim_way(int chip) { dim_chip = chip != 0; keep_mark(L"map-chip", dim_chip); }      /* from the next connection on: another decoder would need a whole picture */
void map_was_on(int rate) { look_back = 1; ask.harm = has_mark(L"key-bad"); dim_rate = rate; dim_state = DIM_WAITS; on = 1; changed = 1; }
