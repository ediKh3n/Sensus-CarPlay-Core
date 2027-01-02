/* page.c - see page.h
 *
 * `page`: whose page CarPlay is on (PAGE_...). page_to() and page_look() change it.
 *   STARTED  this app's, since it has started: a "CarPlay" of the menu is from before that, and says nothing -> OURS, once the menu says something else or this app is in full view
 *   OURS     this app's -> THEIRS, when the menu says "CarPlay" and full view was not left just now
 *   THEIRS   the car's own -> OURS, when this app is opened, in full view, or its size is asked for
 *   BEFORE   the car's own was used last, before this app started -> THEIRS, once the menu says something else; or as from there, but to STARTED when only the size is asked for
 * `here`: what of this app is on the screen: NOTHING, or only a tile behind the car's own page; its TILE; FULL view. Only page_look() changes it. */
#include "car.h"
#include "marks.h"
#include "menu.h"
#include "page.h"
#include "size.h"
#include "turn.h"

static enum { PAGE_STARTED, PAGE_OURS, PAGE_THEIRS, PAGE_BEFORE } page;
static int ours(int p) { return p == PAGE_STARTED || p == PAGE_OURS; }
static int mark_again;                                 /* after a stable run, only when a phone comes */
static int large;                                      /* the car's own: the large size is to come again after it */

void page_remembered(void)
{
  if (!has_mark(L"theirs")) return;
  LOG("[car] the car's own CarPlay was used last: the large size waits until this app is on the screen");
  page = PAGE_BEFORE; large = size_wish > 0; size_wish = 0;      /* not large if the last start went down with that */
  if (marks_trying) marks_settle(GetTickCount(), 1);
}

static void page_to(int next, const char *why)          /* from this app's to the car's own, or back */
{
  int from_ours = ours(page), to_ours = ours(next);
  page = next; mark_again = 0;
  keep_mark(L"theirs", !to_ours);
  if (from_ours) large = carplay_size == 1 || carplay_size == 2;
  if (size_wish > 0) large = 1;                        /* not done yet, or asked for just now */
  LOG("[car] %s: the next iPhone gets the %s size", why, to_ours && large ? "large" : "car's");
  if (large && to_ours && (size_wish > 0 || marks_size_may())) size_wish = 1;      /* as at the app's start: if the unit goes down with that, the next start leaves the size alone */
  if (large && from_ours) size_wish = -1;
  if (marks_trying && from_ours) marks_settle(GetTickCount(), 1);      /* nothing can go down with the large size any more */
}

/* The menu's own word. "CarPlay" is noted by this app too, while the screen is lent, and when it gives the screen back until DiPO.exe has come to the word for that: see turn_car_takes() */
static int menu_says_carplay(void)
{
  if (dipo.status != SAID_CARPLAY || turn_phase == LENT) return 0;
  int last = menu_word();
  return last < 0 || last == SAID_CARPLAY;
}

/* A stable run with our size may be resumed when DiPO.exe starts again.
 * An early failure still needs a tap. Start the new trial minute with a phone,
 * since DiPO.exe can also restart as the unit shuts down. */
void page_gone(u32 elapsed)
{
  mark_again = ours(page) && carplay_size == 2 && !marks_trying && elapsed > SETTLE_MS;
  size_wish = mark_again;
}

void page_look(int place)
{
  if (mark_again && dipo.session > NO_PHONE) {
    mark_again = 0;
    if (ours(page) && (carplay_size == 2 || size_wish > 0)) marks_size_may();
  }
  enum { LEAVES_MS = 1000 };                           /* the menu's word for what comes instead of full view may be that late */
  static enum { NOTHING, TILE, FULL } here;
  static u32 left;                                     /* when full view was left; 0: that is over */
  if (place == PLACE_FULL) {
    here = FULL;
    if (!ours(page)) page_to(PAGE_OURS, "this app is in full view");
    page = PAGE_OURS;
    return;
  }
  if (here == FULL) { here = TILE; left = GetTickCount() | 1; }
  else if (left && (int)(GetTickCount() - left) >= LEAVES_MS) left = 0;
  int says = menu_says_carplay(), opened = place && here == NOTHING && !says;      /* a tile counts only as it comes: it may stay open behind the car's own page */
  if (!place) here = NOTHING; else if (opened) here = TILE;
  if (!says) page = ours(page) ? PAGE_OURS : PAGE_THEIRS;
  if (!ours(page) && opened) page_to(PAGE_OURS, "this app is opened");
  else if (!ours(page) && size_wish > 0) page_to(page == PAGE_BEFORE ? PAGE_STARTED : PAGE_OURS, "it is asked for");
  else if (page == PAGE_OURS && says && !left) page_to(PAGE_THEIRS, "the car's own CarPlay has been opened");
}
