/* map.c - the iPhone's own map for the driver display (DIM): has inside.c put into the unit's DiPO.exe (into.c), takes from there what the iPhone sends for a
 * second screen, and gives it to a decoder of its own (map_video.c). display.c draws what comes out. See inside.c for how the iPhone is asked.
 * From Lysview 2.0 by Zephyre195. The middle screen keeps its own 60 pictures a second, and the map is
 * turned off when the middle screen falls behind beside it (dim_watch).
 *
 * Everything runs on carplay.c's thread and is in memory only: when the unit restarts, it is as it was. The code stays in DiPO.exe when
 * the app ends, as the iPhone is connected with it; the next start finds it there. If the iPhone cannot connect with it three times, or the unit went
 * down twice right after it had connected, it is turned off by itself. Nothing of this runs before dim_map() is called. */
#include "car.h"
#include "h264.h"
#include "inside.h"

volatile int dim_state, dim_rate;                      /* DIM_..., and what was chosen last */
static volatile int on, changed, forget_adapters, looks_new; /* from the page */
enum { LOOK_STEPS = 1, LOOK_ALL };                     /* looks_new: only the zoom or the size, or the address too */
static int stream_now(void);
static int strikes, slow;                              /* see dim_watch */
/* An IHU 3.0 has one decoder, which the middle screen needs, and a weak processor: 14 to 15 a second went well in a car when 15 were asked for, and of 30 it drew 10
 * (Stormbreaker 0.1.8 and 0.1.12). Whatever is chosen counts as "on" there */
static u32 asked_rate(void)
{
  u32 fixed = dipo_at->kind->map_fps;
  return fixed ? fixed : dim_looks[LOOK_SCALE] ? 30 : (u32)dim_rate;
}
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
  if (!dipo_peek(AT(room), &room, 4)) return 0;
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
static u32 at, frames, ring_at;                        /* ring_at: the ring in DiPO.exe, which stays where it is while a stream runs */
static int need_key, running, over;                   /* need_key: only a whole picture helps; over: and none will come before the next connection */
static int wants_key, asks, asks_all, no_asking;       /* wants_key: one has to be asked for; asks: how often it was, without an answer; no_asking: that did harm */
static u32 asked_at, began_at, keys_then;
enum { MOST_ASKS = 3, MOST_ASKS_ALL = 10, ASK_EVERY = 2000 };
static h264_sps shape;

/* An iPhone sends one whole picture of the map by itself, the first, so no picture may be left out: they wait in the ring. If that one is gone, it is
 * asked for another (key_wanted in inside.c). Lysview 2.0 asked in a way that gave one of the middle screen instead, 965 times in a car, and CarPlay's
 * picture ended with that. So it is asked a few times only, and never again once it answers with the middle screen or CarPlay ends. */
static void broken(const char *why) { if (!wants_key && !over) LOG("[map] %s: a whole one is needed", why); need_key = wants_key = 1; }
static void asked_enough(const char *why)
{
  LOGE("[map] %s: no map before the iPhone's next connection", why);
  over = 1; wants_key = 0;
  map_asking(0);
}
static void ask_for_key(u32 now, int session)
{
  static const u32 yes = 1;
  static int live_was;
  int live = carplay_live, ended = live_was == LIVE_YES && live != LIVE_YES;
  live_was = live;
  if (!wants_key || !stream_now() || over || slow > 1) return;
  if (session != 3 && session != 4) return;            /* the cable was pulled: that ends CarPlay too, and says nothing about the asking */
  if (asks && ended) { no_asking = 1; asked_enough("CarPlay's picture ended after it was asked for"); return; }
  if (asks && now - asked_at >= ASK_EVERY - 500 && live == LIVE_YES && carplay_keys() != keys_then) { no_asking = 1; asked_enough("the iPhone sent a picture of the middle screen instead"); return; }
  if (asks && now - asked_at < ASK_EVERY) return;
  if (no_asking || asks >= MOST_ASKS || asks_all >= MOST_ASKS_ALL) { asked_enough(no_asking ? "asking did harm before" : "no whole picture came"); return; }
  if (session != 4 || live == LIVE_ASKED || now - began_at < 1000) return;      /* not while anything connects */
  keys_then = carplay_keys(); asked_at = now; asks++; asks_all++;
  map_asking(1);
  LOG("[map] the iPhone is asked for a whole picture, time %d", asks);
  if (!dipo_poke(AT(key_wanted), &yes, 4)) asked_enough("it cannot be asked");
}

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
  if (!good || s.width < 16 || s.height < 16 || s.width > 1280 || s.height > 1024) { LOGE("[map] a stream that cannot be shown"); return; }
  if (!running || s.width != shape.width || s.height != shape.height) {
    shape = s; running = 1;
    LOG("[map] the iPhone sends %dx%d, profile %d, level %d", s.width, s.height, s.profile, s.level);
    map_start((s.width + 15) & ~15, (s.height + 15) & ~15, 0, 0, s.width, s.height);
  }
  need_key = 1;
  map_push(o, m, now, 1);
}

static void picture(u8 *p, u32 n, u32 now)
{
  h264_info i;
  if (!running) return;
  if (map_lost) { map_lost = 0; broken("a broken picture"); }
  h264_take(&i, p, n);
  if (!i.starts || i.bad) return;
  if (need_key && !(i.types & 1 << 5)) return;
  if (wants_key && asks) { LOG("[map] a whole picture came %u ms after it was asked for", now - asked_at); map_asking(0); }
  need_key = over = wants_key = asks = 0; frames++;
  map_push(p, n, now, 0);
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
  running = 0; frames = 0; need_key = over = wants_key = asks = asks_all = 0; began_at = now;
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
  u32 put;
  if (!record || !dipo_peek(AT(put), &put, 4)) return;
  while (at != put && !(running && map_room() < 2)) {
    u32 have = put - at, n = have < INSIDE_ROOM + 8 ? have : INSIDE_ROOM + 8, done = 0, then = put;
    int ok = have <= INSIDE_RING && from_ring(at, record, n) && dipo_peek(AT(put), &then, 4) && then - at <= INSIDE_RING;      /* nothing was written over it meanwhile */
    while (ok && done + 8 <= n && !(running && map_room() < 2)) {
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

static void stop(void) { if (running) map_stop(); running = 0; }

static int stream, active, told, lost;                 /* the iPhone sends; `on` has reached DiPO.exe; the rate it was told, -1: none; it was unplugged while it sent */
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
  it.left_out = 0; told = -1;
  no_map_for(it.who, 0);
}

/* ---- */
static void give_up(int why) { LOGE("[map] turned off: %d", why); stop(); on = 0; dim_state = why; map_mark(0); }

static int stream_now(void) { return stream; }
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
  as.fps = asked_rate();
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
  if (!all || !stream || over) return;
  LOG("[map] the iPhone is told what it is to look like now: %s", address);
  dipo_poke(AT(show_wanted), &yes, 4);
}
void map_look_new(int all) { if (all) looks_new = LOOK_ALL; else if (!looks_new) looks_new = LOOK_STEPS; }

int map_gap(void) { return asked_rate() > 30 ? 15 : 30; }  /* ms from one picture on the driver display to the next, at least: its chip takes over a new one 60 times a second */

/* The middle screen comes first. Step 1: the map is not drawn any more, and the car's own is there again. Step 2: it is not decoded any more
 * either, which is not to be undone before the iPhone connects anew. */
enum { GRACE_MS = 3000, CALM_MS = 10000, MOST_RETURNS = 3 };
static int returns;                                    /* in this phone session, even if the map stream restarts */
static u32 calm;                                       /* since when the middle screen has kept up without drawing the map */
static void step_aside(const char *why)
{
  strikes = 0; calm = 0;
  if (!slow++) { LOGE("[map] the middle screen falls behind beside it (%s): not drawn any more", why); display_show(0); }
  else { LOGE("[map] and still does (%s): not decoded any more either", why); stop(); over = 1; }
}
/* Pictures can arrive in a burst as the decoder opens or the camera gives the screen back.
 * LIVE_YES can stay set throughout a loan. lent == 2 already counts as time after it. */
static void look_at_middle(u32 now)
{
  static u32 live_since, full_since;
  if (!stream || slow > 1 || carplay_live != LIVE_YES || carplay_lent == 1) {
    live_since = full_since = calm = 0; strikes = 0;
    return;
  }
  if (!live_since) live_since = now | 1;
  int grace = (int)(now - live_since) < GRACE_MS;
  if (grace && !slow) { full_since = 0; return; }
  int waiting = carplay_waits();
  /* After step 1 decoding continues. Start over on any sign of trouble, even a short queue. */
  if (slow && returns < MOST_RETURNS) {
    if (strikes || waiting > 4) calm = 0;
    else if (!calm) calm = now | 1;
    else if ((int)(now - calm) >= CALM_MS) {
      calm = 0; slow = 0; returns++;
      LOG("[map] the middle screen has kept up for %d s: drawn again, time %d", CALM_MS / 1000, returns);
    }
  }
  if (grace || waiting <= 10) { full_since = 0; return; }
  if (!full_since) full_since = now | 1;
  if ((int)(now - full_since) >= (slow ? 300 : 100)) { full_since = 0; step_aside("its pictures wait"); }
}
/* and every five seconds, how it does on the whole: two bad times in a row are one too many */
void dim_watch(u32 came, u32 decoded, u32 drawn)
{
  int bad = (came >= 10 && decoded * 100 < came * 85) || (came >= 30 && drawn < 20);
  if (!on || !stream || slow > 1 || carplay_lent || !bad) { strikes = 0; return; }
  LOG("[map] the middle screen does badly beside it: a second, %u came, %u decoded, %u drawn", came, decoded, drawn);
  if (++strikes == 2) step_aside("on the whole");
}

static void numbers(u32 now)                           /* every five seconds: what it does and what it takes */
{
  static u32 from, frames_then, pictures_then, drawn_then, ms_then, drawing_then;
  u32 t = now - from;
  if (from && t < 5000) return;
  if (from && t < 8000 && stream && frames > frames_then)
    LOG("[map] a second: %u came, %u ready, %u drawn; the processor was at it for %u ms, drawing took %u ms; %d places free", (frames - frames_then) * 1000 / t, (map_pictures - pictures_then) * 1000 / t,
        (display_drawn - drawn_then) * 1000 / t, (map_ms - ms_then) * 1000 / t, (display_ms - drawing_then) * 1000 / t, map_room());
  from = now | 1; frames_then = frames; pictures_then = map_pictures; drawn_then = display_drawn; ms_then = map_ms; drawing_then = display_ms;
}

int map_idle(void) { return !on && !changed && !active && !look_back && display_state != DISPLAY_MAP; }

void map_beat(u32 now, int session)                    /* session: 3, 4: an iPhone is connected with CarPlay */
{
  static u32 looked, taken, drawn_at, tries_at, held, since;
  static int tries, phone_was;
  static u32 looked_back;
  if (look_back && now - looked_back >= 1000) { looked_back = now; look_back = dipo_at->kind->map_restore && !dipo_at->kind->map_restore(); }
  if (changed) {
    changed = 0; calm = 0; tries = 0; slow = slow > 1 ? slow : 0; strikes = 0;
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
  if (!on) {                                           /* what the iPhone sends already is decoded on, unseen: turned on again, it needs every picture */
    if (display_state == DISPLAY_MAP) display_show(0);
    if (!active || now - taken < 8) return;
    taken = now;
    if (!dipo_peek(AT(infos), &is, sizeof is) || is.came != was.came || is.came == is.ended) { if (is.ended != was.ended) say_end(); stop(); active = stream = 0; return; }
    if (stream && slow < 2) take(now);
    return;
  }
  if (!there) {
    int r = ready(now);
    if (r < 0) { give_up(r); return; }
    if (!r) return;
    active = 0;
  }
  into_ready(now);
  if (!active) {
    if (!dipo_peek(AT(infos), &is, sizeof is) || !tell(1)) { map_gone(); return; }
    if (!dipo_peek(AT(who), &it, sizeof it)) return;
    if (is.sessions != was.sessions) returns = 0;
    was = is; active = 1; since = now; lost = !is.port;      /* no port: whoever sent what is there has gone, and the phone that is there now has asked for no map */
    stream = is.came != is.ended && !lost;             /* turned on again, or the app was started anew, while it is sent */
    told = stream ? (int)is.sent_fps : -1;
    if (stream) begin(now);
  }
  static u32 here_at;
  if (now - here_at >= 1000) { here_at = now; here(1); }
  if (looks_new) { look_anew(); if (!there) return; }
  int phone = session == 3 || session == 4;
  if (phone_was && !phone) {                           /* a pulled cable does not end the stream inside: it waits on */
    static const u32 no = 0;
    lost = 1;
    dipo_poke(AT(key_wanted), &no, 4);                 /* the session that it would be asked with is gone */
    map_asking(0);
  }
  phone_was = phone;
  if (now - looked >= 100) {
    looked = now;
    if (!dipo_peek(AT(infos), &is, sizeof is)) return;
    if (memcmp(&is, &was, sizeof is))
      LOG("[map] told %u times, connected %u, asked for streams %u, for the map %u; the stream has come %u, ended %u; port %u, kind of key %u, bad %u, error %x", is.infos, is.sessions, is.setups, is.asked, is.came, is.ended, is.port, is.sealed, is.bad, is.error);
    if (is.ended != was.ended) say_end();
    if (is.sessions != was.sessions) { returns = 0; calm = 0; }
    if (is.sessions != was.sessions || is.setups != was.setups) {
      u32 then = it.who;
      if (dipo_peek(AT(who), &it, sizeof it) && (it.who != then || is.sessions != was.sessions))
        LOG("[map] who connects is %x: words %x, numbers %u %u %u%s%s", it.who, it.has, it.number[0], it.number[1], it.number[2], it.from_mac ? ", an address as Linux makes it" : "",
            it.left_out ? ": known to mix up the two screens, so it is told of one" : "");
    }
    if (is.asked != was.asked) asks_for_map = it.who;
    if (is.infos != was.infos) {
      told = (int)is.sent_fps; since = now;
      map_trying(1);
      if (!phone && (!tries_at || now - tries_at > 5000)) { tries_at = now | 1; tries++; }
    }
    if (!phone) held = 0; else if (!held) held = now | 1; else if (now - held > 20000 && now - held < 21000) { tries = 0; map_trying(0); }
    if (tries > 3) { was = is; tell(0); active = 0; give_up(DIM_GIVEN_UP); return; }
    if (is.came != was.came) { stop(); begin(now); lost = 0; calm = 0; slow = strikes = 0; }
    stream = is.came != is.ended && !lost;
    if (!stream) stop();
    was = is;
    int live = stream && frames && !need_key && !map_failed && !slow;
    if (live && phone) tries = 0;                      /* it connects with the map: that a wireless adapter keeps losing it is no reason to turn the map off for good */
    int replug = told != (int)asked_rate() || is.sent_w != next.width || is.sent_h != next.height || is.sent_mm != next.wide_mm;
    dim_state = phone && ((it.who && it.left_out) || mixes()) ? DIM_NOT_THIS : stream && map_failed ? DIM_NO_DECODER : slow ? DIM_TOO_SLOW : !phone && !stream ? DIM_WAITS : replug || (stream && over) ? DIM_REPLUG : live ? DIM_LIVE : (stream && wants_key) || now - since < 20000 ? DIM_ASKED : DIM_NONE;
    if (live && display_state <= 0 && (display_state != DISPLAY_NONE || !drawn_at || now - drawn_at > 10000)) { drawn_at = now | 1; display_show(1); }
    if (!live && display_state == DISPLAY_MAP) display_show(0);
    numbers(now);
  }
  look_at_middle(now);
  if (stream && slow < 2 && now - taken >= 8) { taken = now; take(now); }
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
  tell(0); active = 0;
  give_up(DIM_MIXED_UP);
}

void map_gone(void) { stop(); calm = 0; returns = 0; stream = active = 0; there = before = asks_for_map = 0; if (on) dim_state = DIM_WAITS; }      /* DiPO.exe has ended, and with it all that was in it */
/* An orderly end: the unit did not go down, so no mark may tell the next start that it did. The map's decoder takes its own away as it closes, and
 * map_closed() waits for that only if it has been stopped. */
void map_end(void) { stop(); map_trying(0); map_asking(0); }
void dim_map(int rate)
{
  if (rate && !on) forget_adapters = 1;                /* explicit off to on, never map_was_on() or a rate change */
  if (rate) dim_rate = rate > 30 ? 60 : 30;
  on = rate != 0; map_mark(rate ? dim_rate : 0); changed = 1;
  no_asking = 0; keep_mark(L"key-bad", 0);             /* chosen anew: it may be tried again */
}
void dim_way(int chip) { dim_chip = chip != 0; keep_mark(L"map-chip", dim_chip); }      /* from the next connection on: another decoder would need a whole picture */
void map_was_on(int rate) { look_back = 1; no_asking = has_mark(L"key-bad"); dim_rate = rate; dim_state = DIM_WAITS; on = 1; changed = 1; }
