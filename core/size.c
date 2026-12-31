/* size.c - the larger picture. The first iPhone after the unit's start is told the size in the settings, which is then noted down for all that follow. From
 * then on the settings only scale touches, so they have to be what the connected iPhone has. */
#include "turn.h"
#include "marks.h"
#include "touch.h"
#include "size.h"

volatile int size_wish;
int size_between;
static const u32 unit_size[6] = { UNIT_W, UNIT_H, 134, 86, 8, 60 };
static u32 our_size[6] = { FULL_W, FULL_H, 134, 153, 8, 60 };      /* 748 pixels are 134 mm. The last one becomes car_places.fps */
void size_rate(u32 fps) { our_size[5] = fps; }
int size_known(const u32 *v, int n)
{
  if (!memcmp(v, our_size, 4u * (u32)(n < 5 ? n : 5)) && (n < 6 || v[5] == our_size[5] || (dipo_at->kind->way->fps && (v[5] == 30 || v[5] == 60)))) return 1;      /* another version, or this one before it changed its mind, may have asked for another number */
  return !memcmp(v, unit_size, 4u * (u32)n) ? 0 : -1;
}
int size_settings(int ours)
{
  const u32 *to = ours ? our_size : unit_size;
  LOG("[car] picture size in the settings: %ux%u", to[0], to[1]);
  log_sync();
  return dipo_poke(dipo.settings, to, sizeof our_size);
}

/* is.told looked for anew, and what is there is a size that we know. So before each write: a place that is only remembered may be somebody else's by now */
static int told_sure(void)
{
  u32 t[4];
  if (dipo_at->kind->told_forget) dipo_at->kind->told_forget(0);
  dipo.told = dipo_at->kind->told(dipo_word(dipo_at->client));
  return dipo.told && dipo_peek(dipo.told + 0x18, t, sizeof t) && size_known(t, 4) >= 0;
}
static int tell(int ours)                          /* 0: it cannot be written; -1: nothing was, as it is not to be found */
{
  static int said_so;
  if (!told_sure()) { if (!said_so++) LOG("[car] what the next iPhone is told is not where it was: nothing is written"); return -1; }
  const u32 *to = ours ? our_size : unit_size;
  LOG("[car] the next iPhone is told %ux%u", to[0], to[1]);
  log_sync();
  return dipo_poke(dipo.told + 0x18, to, 16) && dipo_poke_word(dipo.told + 0x10, to[5]);
}

static int told_ours(void) { u32 t[4]; return dipo.told && dipo_peek(dipo.told + 0x18, t, sizeof t) && size_known(t, 4) == 1; }

int size_keep(void)
{
  u32 v[6], t[4];
  int wish = size_wish, alone = dipo.session <= 1 || !dipo.told || size_between;      /* no iPhone, or none has been told a size yet, though the first may be connecting */
  if (!dipo.settings || !dipo_peek(dipo.settings, v, sizeof v)) return 0;
  if (dipo_at->kind->told_late && dipo.told && dipo_peek(dipo.told + 0x18, t, sizeof t) && size_known(t, 4) < 0) {      /* nothing has been written there yet: it may be anything */
    static u32 unknown;
    if (unknown != dipo.told) { unknown = dipo.told; LOGE("[car] what iPhones are told is not a size we know, left alone: %x: %x %x %x %x", dipo.told, t[0], t[1], t[2], t[3]); }
    size_wish = 0;                                      /* no iPhone would get the size that is wished for */
    return size_known(v, 6) > 0 ? 3 : 0;
  }
  int has = size_known(v, 6), next = dipo.told && dipo_peek(dipo.told + 0x18, t, sizeof t) ? size_known(t, 4) : has;      /* this iPhone, the next one */
  if (next < 0 && dipo_at->kind->told_forget && dipo_at->kind->told_forget(0) && told_sure() && dipo_peek(dipo.told + 0x18, t, sizeof t)) next = size_known(t, 4);      /* the library has another list */
  if (has < 0 || next < 0) {
    if (!wish) return 0;
    LOGE("[car] not the size that was expected, left alone: %ux%u, %ux%u mm, %x, %u a second; next %d", v[0], v[1], v[2], v[3], v[4], v[5], next);
    return -1;
  }
  if (wish) {
    int done = dipo.told && (next != (wish > 0) || (wish > 0 && dipo_at->kind->way->fps && dipo_word(dipo.told + 0x10) != our_size[5])) ? tell(wish > 0) : 1;
    if (!done) return -1;
    if (done < 0) return carplay_size;                 /* at the next look */
    if (dipo.told || dipo.session <= 1) size_wish = 0;      /* or the first iPhone is just connecting: once more when it is noted down */
    next = wish > 0;
  }
  int to = alone ? next : carplay_w != FULL_W ? has : carplay_h == FULL_H ? 1 : carplay_h == (int)unit_size[1] ? 0 : has;
  if ((to != has || (to && v[5] != our_size[5])) && !size_settings(to)) return -1;
  return to ? next ? 2 : 3 : next ? 1 : 0;
}

static void size_put_back(int size)
{
  if (dipo_at->kind->told_late ? told_ours() : dipo.told != 0) tell(0);      /* the next one is told so even if none is there now */
  if (size && dipo.settings) size_settings(0);
  log_sync();
}

volatile int size_theirs;
static int mark_again;
void size_gone(u32 elapsed)
{
  /* Discard pending writes for the old process. Only retry after a stable
   * run with our size. A short run still needs a tap: a wireless disconnect
   * alone cannot distinguish a user unplugging from a crash loop. */
  mark_again = !size_theirs && carplay_size == 2 && !marks_trying && elapsed > SETTLE_MS;
  size_wish = mark_again;
}

void size_restore(void)
{
  int size = carplay_size;
  if ((!size && !dipo_at->kind->told_late) || !carplay_look()) return;
  if (dipo_at->kind->again) dipo_at->kind->again->closing();
  size_put_back(size);
}

/* The car's own CarPlay page cannot show our size, and this app may go on running behind it. Every iPhone that connected then was told ours, so that page stayed
 * dead however often the iPhone was unplugged. So the unit gets its own size back as soon as that page is opened, as at the app's end, and ours comes again when
 * this app is opened or in full view: an iPhone gets the size of the page that was used last. data\\theirs keeps that for the app's next start. The tile counts
 * only as it comes, since the app's page then waits for an iPhone and shows it by itself. After that it may stay open behind the other page.
 * An iPhone that connects while this app is closed comes up on the car's own page, by itself. So once this app has had one and it is unplugged, the page that is open counts: closed, the next one gets
 * the unit's size too. Not before the first one, which may come late after the car's start, and not while the camera or a call covers this app. That is not kept for the next start. */
void size_page(u32 now)      /* after each look */
{
  enum { LEAVES_MS = 1000, CLOSED_MS = 1000 };         /* when full view is left, the menu's word for what comes instead may be a little late */
  static int counts, was_here, seen;                   /* counts: a "CarPlay" that was there when the app started is out of date. seen: the menu says it, and this app is not in full view */
  static int old;                                      /* the tile, or full view before it, has counted already */
  static int had, kept;                                /* an iPhone was there while this app was open; data\\theirs is */
  static u32 since, wait, closed;                      /* closed: since when this app is, with no iPhone there */
  int here = carplay_where == PLACE_FULL, opened = carplay_where == PLACE_TILE && !old && dipo.status != SAID_CARPLAY;
  old = here || opened || (old && carplay_where);
  if (here || dipo.status != SAID_CARPLAY) counts = 1;
  if (here || dipo.status != SAID_CARPLAY || turn_phase == LENT) seen = 0;      /* while the screen is lent that is our own note */
  else if (counts && !seen) { seen = 1; since = now; wait = was_here ? LEAVES_MS : 0; }
  was_here = here;
  if (carplay_where && dipo.session == 4) had = 1;
  if (carplay_where || !had || dipo.session > 1 || (dipo.status != SAID_MEDIA && dipo.status != SAID_OTHER)) closed = 0; else if (!closed) closed = now | 1;
  int page = seen && now - since >= wait, none = closed && (int)(now - closed) >= CLOSED_MS;
  if (size_theirs && (here || opened)) {
    LOG("[car] this app is %s again after the car's own CarPlay", here ? "in full view" : "opened");
    if (size_theirs == 2) size_wish = 1;
    size_theirs = kept = 0;
    keep_mark(L"theirs", 0);
  } else if (!size_theirs && (page || none)) {
    LOG("[car] %s: iPhones get the size for that", page ? "the car's own CarPlay has been opened" : "this app is closed and the iPhone unplugged, so the next one comes up on the car's own CarPlay page");
    size_theirs = carplay_size || size_wish > 0 ? 2 : 1;
    size_wish = mark_again = 0;
    size_restore();
    marks_trying = 0; keep_mark(L"full-try", 0);                  /* our size is not there any more, so nothing can go down with it */
  }
  /* DiPO.exe may have gone because the unit is shutting down. Start the
   * new trial minute only with the next phone, not at shutdown. */
  if (mark_again && dipo.session > 1) {
    mark_again = 0;
    if (!size_theirs && (carplay_size || size_wish > 0)) marks_size_may();
  }
  if (page && !kept) { keep_mark(L"theirs", 1); kept = 1; }
}
