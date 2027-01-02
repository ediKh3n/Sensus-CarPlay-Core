/* ring.c - see ring.h. A record is its length, the data, and zeros up to a multiple of 4; it goes on at the start of the data where it does not
 * fit. Each picture is two records: 8 bytes of time, then H.264. The writer moves `put` on after the length and after the data. */
#include "h264.h"
#include "both.h"
#include "ring.h"
#include "size.h"
#include "unit.h"

#define RING 0x70800u
typedef struct { u32 magic, put, got, used, readers, stop; u8 data[RING]; } ring_map;      /* stop: the reader is to end, once it is empty */
static volatile ring_map *ring;
static HANDLE ring_lock, ring_event, ring_news;         /* ring_news: of our own, from guard() to the thread that reads */
static u8 *picture;
static u32 at, seen, was_behind;                       /* where we are; `put` a round ago: what is before it has surely arrived in memory */
static u32 first_seen, got_before, got_moved;
static int begun;
int ring_need_key, ring_lost;
struct ring_counts ring_count;
static u32 keys_all;
u32 carplay_keys(void) { return keys_all; }
u32 picture_left;
static u32 time_left(const void *eight)                /* most likely nanoseconds, see ways.c */
{
  enum { NS = 1000000, MOST_MS = 200 };
  u32 v[2];
  memcpy(v, eight, sizeof v);
  return v[1] || v[0] / NS > MOST_MS ? 0 : v[0] / NS;
}
u32 ring_came;                                       /* when the last picture did */
static h264_sps stream_is;

/* ---- the unit's player: its decoder is set up for 748 x 480. See guard() ---- */
enum { ALL, FIRST, NONE };                             /* what it gets of the stream: all; to be seen by the first picture; nothing */
static volatile int player_gets;
static const volatile u32 *guarded;                    /* once the guard runs: how much is in the ring */

/* The unit's player is set up for 748 x 480 and its decoder fails with anything larger. So larger pictures are taken out before it sees them,
 * and it goes on waiting for its first one, as it does while nothing moves on the phone. Of the threads that wait for the ring's event only the
 * most urgent one is woken: this one. Two signals are not for it and are given back: "stop", for which the player is waited for, and pictures of
 * the unit's own size. read_on() finds the pictures all the same, as it goes by `put` only. This runs from an iPhone's connection on, as the
 * unit's own CarPlay page may be the one that asks for the pictures. */
enum { SELDOM_MS = 20, NEWS_MS = 100, LOCK_MS = 1000, AFTER_MS = 10, TIMED_OUT = 258, TIME = 16, GUARDS = 100 };      /* SELDOM: the guard has nothing to do; AFTER: less than one picture at 60 a second; TIME: 8 bytes of it, and its length before. GUARDS: its priority */
static u32 slipped;                                    /* so often the unit's player was quicker */

volatile u32 begins_with;
int ring_small(void) { return stream_is.height > 0 && stream_is.width <= UNIT_W && stream_is.height <= UNIT_H; }

static int first_is_large(void)                        /* at `got`: 8 bytes of time with their length, a picture's length, its first unit's length, that unit */
{
  u8 b[64];
  h264_sps s;
  for (u32 i = 0; i < sizeof b; i++) b[i] = ring->data[(ring->got + TIME + i) % RING];
  u32 n = (u32)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
  if (!h264_read_sps(&s, b + 4, n < 60 ? n : 60)) return 0;
  __atomic_store_n(&begins_with, (u32)s.width << 16 | (u32)s.height, __ATOMIC_RELAXED);
  return s.width > UNIT_W || s.height > UNIT_H;
}

static DWORD guard(void *unused)
{
  u32 left = 0;                                        /* where `got` was put last */
  (void)unused;
  touch_stack(2);
  for (;;) {
    if (player_gets == ALL) { Sleep(SELDOM_MS); continue; }
    DWORD r = WaitForSingleObject(ring_event, NEWS_MS);
    if (r && r != TIMED_OUT) { LOGE("[ring] its event cannot be waited for: %x", r); player_gets = ALL; continue; }
    if (!unit_locked(ring_lock, LOCK_MS)) continue;
    if (ring->used) {
      if (player_gets == FIRST) player_gets = !ring->stop && first_is_large() ? NONE : ALL;
      if (player_gets == NONE && ring->got != left) slipped++;
      if (player_gets == NONE && *(volatile u32 *)(ring->data + ring->got % RING) == 8) { ring->got = ring->put; ring->used = 0; ring_count.hidden++; }
    }
    left = ring->got;
    int others = ring->used || ring->stop;
    if (others) SetEvent(ring_event);
    ReleaseMutex(ring_lock);
    SetEvent(ring_news);                               /* what has come is whole, and can be read at once */
    if (others) Sleep(AFTER_MS);                             /* so that it is the other one that waits now */
  }
  return 0;
}

/* The ring may be made after the first phone arrives. Never rewind one
 * already opened by a request for pictures. unit_mapping briefly creates a
 * mapping when none exists, so limit these background attempts. */
static u32 tries, last;
void ring_prepare(u32 now)
{
  enum { TRIES = 5, RETRY_MS = 1000 };                 /* only while the phone is there, as the ring can come after it */
  if (ring || tries >= TRIES || (tries && now - last < RETRY_MS)) return;
  tries++; last = now;
  ring_open();
}

int ring_open(void)
{
  enum { MAGIC = 0x11435612 };
  if (!ring) {
    HANDLE mapping;
    volatile ring_map *r = unit_mapping(L"DIPOQUEUEMEM", &mapping);
    if (!r) return 0;
    if (r->magic != MAGIC) { LOGE("[ring] another form: %x", r->magic); UnmapViewOfFile((const void *)r); CloseHandle(mapping); return 0; }
    if (!ring_lock) ring_lock = CreateMutexW(0, 0, L"DIPOQUEUELOCK");
    if (!ring_event) ring_event = CreateEventW(0, 0, 0, L"DIPOQUEUEEVENT");
    if (!ring_news) ring_news = CreateEventW(0, 0, 0, 0);
    if (!ring_lock || !ring_event || !ring_news || !(picture = ihu_alloc(RING))) { UnmapViewOfFile((const void *)r); CloseHandle(mapping); return 0; }
    ring = r;
    if (thread_start("guard", guard, 0, 0, GUARDS)) {
      guarded = &r->used;
      ring_look();                                     /* the first picture can beat the next look, even while the app is hidden */
    }
  }
  at = seen = ring->put; was_behind = 0;
  got_before = ring->got; got_moved = GetTickCount();
  begun = 0; first_seen = 0; ring_need_key = 1; ring_lost = 0;
  LOG("[ring] open: put %u, got %u, used %u, %u open it", ring->put, ring->got, ring->used, ring->readers);
  return 1;
}


/* The two below are in the program twice, from this one source, each with its `way` as a constant (both.h), so the compiler leaves out of the one for a 3.2 all
 * its way does not need, and calls the decoder directly. */
#define IN_RUN static inline __attribute__((always_inline))
IN_RUN void show_picture(const picture_way *way, u32 n, u32 now)
{
  static int odd;
  h264_info i;
  if (way->lengths) h264_take_as_is(&i, picture, n); else h264_take(&i, picture, n);
  if (!i.starts || i.bad) { if (odd++ < 5) { char h[80]; LOGE("[ring] %u bytes that are no H.264: %s", n, hex_text(h, sizeof h, picture, n, 16)); } return; }
  ring_count.pictures++; ring_count.bytes += n; ring_came = now;
  if (way->traced) { trace_size(n); trace(PATH_CAME); }
  if (n > ring_count.most) ring_count.most = n;
  if (way->camera_waits && dipo.status <= SAID_CALL) return;      /* nothing is opened beside the camera there. Nor shown during a call, when an iPhone can take the screen by itself */
  if (i.sps) {
    h264_sps s;
    char h[200];
    LOG("[ring] settings in %u bytes, units %x: %s", n, i.types, hex_text(h, sizeof h, i.sps, i.sps_bytes, 40));
    if (!h264_read_sps(&s, i.sps, i.sps_bytes)) { LOGE("[ring] bad stream settings"); return; }
    if (way->middle) way->middle(s.width, s.height);                  /* 768 and 800 are wider than FULL_W */
    if (s.width > FULL_W || s.height > FULL_H) { LOGE("[ring] a picture of %dx%d cannot be shown", s.width, s.height); return; }
    if (s.width != stream_is.width || s.height != stream_is.height || !carplay_w) {
      stream_is = s;
      LOG("[ring] the phone sends %dx%d, profile %d, level %d", s.width, s.height, s.profile, s.level);
      way->start((s.width + way->block) & ~way->block, (s.height + way->block) & ~way->block, 0, 0, s.width, s.height);
      carplay_x = FULL_X + (FULL_W - s.width) / 2; carplay_y = FULL_Y + (FULL_H - s.height) / 2; carplay_h = s.height; carplay_w = s.width;
    }
    ring_need_key = 0;
  }
  if (i.types & H264_KEY) { ring_count.keys++; keys_all++; }
  if (ring_need_key) return;                                /* nothing to begin with yet */
  way->push(picture, n, now, i.types);
}

/* How long the unit's player has to have left the ring alone before it is emptied. Once is enough to know it, or if it has been ended by us: a moving
 * map fills the ring within a second on a 3.0 (96 % were seen), so there it is way->again_ms from then on. */
enum { IDLE_MS = 1000, PLAYER_MS = 2000 };             /* PLAYER_MS: so long the unit's player has for its first picture */
IN_RUN void read_on(const picture_way *way, u32 now)
{
  u32 end = seen, behind = (ring->put - at + RING) % RING;
  seen = ring->put;
  __sync_synchronize();
  if (behind < was_behind) { LOGE("[ring] overtaken by the writer"); at = seen; was_behind = 0; ring_lost = 1; return; }
  if (ring->got != got_before || !ring->used) { got_before = ring->got; got_moved = now; if (first_seen) begun = 1; }
  /* The writer has the lock from before it writes the time until after the picture is whole (DipoClient.dll, SHA-256 2486083652949008..., function at 1007C424). So if the lock can be had,
   * all up to `put` is there, and nothing has to be waited for until the next round. If not, that is so, as ever */
  if (begun && end != seen) {
    DWORD r = WaitForSingleObject(ring_lock, 0);
    if (!r) { end = seen = ring->put; behind = (end - at + RING) % RING; }
    if (!r || r == 0x80) ReleaseMutex(ring_lock);      /* 0x80: a program ended while it had it, perhaps halfway through a picture */
  }
  if (!begun) {                                        /* the unit's player goes first: it gets its decoder before we ask for one */
    was_behind = behind;
    if (behind && !first_seen) { first_seen = now; got_moved = now; LOG("[ring] something comes"); }
    /* at 60 a second the ring is full before the two seconds are over */
    if (!first_seen || (now - first_seen < PLAYER_MS && !(way->ends_player && ring->used > RING / 4 * 3))) return;
    LOG("[ring] the unit's player has taken nothing for %u ms", now - first_seen);
    begun = 1;
  }
  while (way->room() > 1) {
    if (at == RING && end != RING) at = 0;
    if (at == end || at + 4 == end) break;             /* nothing, or only its length */
    u32 n = *(volatile u32 *)(ring->data + at), from = at + 4, part = RING - from;
    if (!n || n > RING - 8) { LOGE("[ring] a length of %x at %u", n, at); at = seen; ring_lost = 1; break; }
    if (n < part) part = n;
    copy_fast(picture, (const void *)(ring->data + from), part);
    copy_fast(picture + part, (const void *)ring->data, n - part);
    u32 next = part < n ? ((n + 3) & ~3u) - part : from + ((n + 3) & ~3u);
    if ((ring->put - at + RING) % RING < behind) { LOGE("[ring] overtaken by the writer while reading"); at = ring->put; ring_lost = 1; break; }
    behind = (ring->put - next + RING) % RING;
    at = next;
    if (n != 8) { show_picture(way, n, now); if (way->timed) picture_left = 0; } else if (way->timed) { trace_stamp(picture); picture_left = time_left(picture); }
  }
  was_behind = (ring->put - at + RING) % RING;
  if (ring->used > RING / 2 && now - got_moved > (way->again_ms && (ring_count.freed || way->alone()) ? way->again_ms : IDLE_MS) && was_behind < RING / 4 && unit_locked(ring_lock, 20)) {
    ring->got = ring->put; ring->used = 0;             /* the unit's player does not read: the writer would wait for it, half a second for each picture */
    SetEvent(ring_event);
    ReleaseMutex(ring_lock);
    if (!ring_count.freed++) LOG("[ring] the unit's player does not read any more: the ring is emptied for it");
    got_moved = now;
  }
}
static const picture_way ON_32 = VIDEO_WAY, ON_30 = PLANE_WAY;
void ring_read_32(u32 now) { read_on(&ON_32, now); }
void ring_read_30(u32 now) { read_on(&ON_30, now); }
void ring_read(const picture_way *way, u32 now)
{
  if (begun && !ring->used && ring->put == at && seen == at) { got_moved = now; return; }      /* nothing has come: most rounds */
  way->read(now);
}

void ring_rest(u32 ms) { if (ring) WaitForSingleObject(ring_news, ms); else Sleep(ms); }
void ring_look(void) { if (guarded && !dipo.stream && (player_gets == ALL || !*guarded)) player_gets = FIRST; }
void ring_gone(void) { tries = 0; player_gets = ALL; __atomic_store_n(&begins_with, 0, __ATOMIC_RELAXED); }
u32 ring_used(void) { return ring->used; }
void ring_end(void)
{
  if (ring_count.hidden) LOG("[ring] the unit's player: %u pictures kept from it, %u times it was faster", ring_count.hidden, slipped);
  slipped = 0;
  memset(&stream_is, 0, sizeof stream_is); memset(&ring_count, 0, sizeof ring_count);
}
