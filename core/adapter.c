/* adapter.c - see adapter.h */
#include "adapter.h"
#include "marks.h"
#include "menu.h"
#include "ring.h"
#include "turn.h"

static int met;                                        /* an adapter has been in this car: data\adapter. Before that nothing is noted for one, so a car with a cable only is dealt with as ever */

/* What is connected. Only what it does tells: one that takes the screen by itself is an adapter, one that waits to be asked is an iPhone. UNKNOWN: it has done neither yet, or was there before this app */
enum { UNKNOWN, IPHONE, ADAPTER };
static struct {
  int is;
  int sent;                                            /* it has sent pictures since it connected */
  int cars;                                            /* not met: the car has had the screen since it connected, and nobody has asked for it since */
} phone;

/* What may come next. In all but NOTHING the screen is noted as the phone's: turn_ahead()
 *   NOTHING
 *   CONNECTS  one is connecting or has just connected, and the page waits for its picture
 *   RETURNS   the car has the screen, and it may take that again by itself
 *   LET_GO    the same, but it has given the screen away itself, so it is not asked meanwhile
 * NOTHING -> CONNECTS or RETURNS; any -> LET_GO; and back to NOTHING: its picture comes, or has not come in time, or the phone is asked for it, or the menu shows something that needs the screen, or it is unplugged. */
enum { NOTHING, CONNECTS, RETURNS, LET_GO };
static struct {
  int state;
  u32 since;                                           /* in this state */
  u32 comes;                                           /* since when its picture comes, which nobody has asked for yet; 0: it does not */
  int ran;                                             /* the stream that it had before has not ended yet */
} next;
int adapter_wakes;

static int calm(void) { return dipo.status == SAID_MEDIA || dipo.status == SAID_OTHER; }      /* neither the camera nor a call, and not the car's own CarPlay page */
static void next_to(int state, u32 now)
{
  next.state = state; next.since = now; next.comes = 0; next.ran = dipo.stream != 0;
  adapter_wakes = state ? 2 : 0;
}
static void not_ahead(void) { next_to(NOTHING, 0); turn_not_ahead(1); }
static void ahead(int state, u32 now, const char *why)
{
  LOG("[car] %s: the screen is noted as the phone's, as an adapter takes it without being asked", why);
  next_to(state, now);
  turn_ahead();
}

static void is_adapter(const char *how)
{
  if (phone.is != ADAPTER) LOG("[car] this is no iPhone but an adapter: %s", how);
  phone.is = ADAPTER;
  if (!met) keep_mark(L"adapter", met = 1);
}
void adapter_remembered(void) { met = has_mark(L"adapter"); }
/* The first one in this car: the screen goes from the car to the phone, though neither this app nor the menu has asked for that. The car's own page comes up this once */
static void meets(void)
{
  if (dipo.session < 3 || !calm() || (menu_was_last() && menu_word() != (int)dipo.status)) phone.cars = 0;
  else if (dipo.owner == OWNER_CAR) phone.cars = 1;
  else if (phone.cars && dipo.owner == OWNER_PHONE) is_adapter("it has taken the screen by itself, for the first time in this car");
}

/* ---- what carplay.c asks and tells ---- */
int adapter_has_it(void) { return next.state && !next.ran && dipo.session == STARTED && dipo.stream; }
int adapter_comes(void) { return next.state == LET_GO; }
void adapter_waited(void)
{
  if (phone.is != UNKNOWN || phone.sent) return;
  phone.is = IPHONE;
  map_iphone();                                        /* an iPhone may have the same SETUP fingerprint as an excluded adapter */
}
int adapter_known(void) { return phone.is == ADAPTER; }
void adapter_asked(int had) { if (had) is_adapter("it has taken the screen by itself, and is not asked"); next_to(NOTHING, 0); }
void adapter_gone(int ends) { next_to(NOTHING, 0); turn_not_ahead(ends); if (!ends) phone.is = UNKNOWN; }

static int may_return(void) { return met && phone.is != IPHONE && dipo.session == STARTED && calm(); }
void adapter_returns(u32 now) { if (may_return()) ahead(RETURNS, now, "the car has taken the screen"); }
int adapter_lets_go(u32 now, int seen)
{
  if (!may_return() || (phone.is == UNKNOWN && !seen)) return 0;
  ahead(LET_GO, now, "it has let go of the screen");
  return 1;
}
int adapter_stays(void)
{
  if (phone.is != ADAPTER || dipo.session != 4 || !dipo.stream || !turn_leave()) return 0;
  LOG("[car] the adapter keeps the screen: given back, it would take that again by itself, and call up the car's own CarPlay page");
  return 1;
}

/* ---- the steps of adapter_beat() ---- */
/* NOTHING: 1 if one may take the screen from now on */
static int begins(u32 now, int here)
{
  enum { FRESH_MS = 5000 };                            /* it has connected no longer ago */
  adapter_wakes = dipo.session == 2 && here;
  if (dipo.session < 3 || !calm()) return 0;
  if (turn_phase == WAITING) {
    if (!may_return()) return 0;
    ahead(RETURNS, now, "the phone is to be asked");
    return 1;
  }
  int connects = dipo.session == COMING || (turn_connected && (int)(now - turn_connected) < FRESH_MS);
  if (phone.is != UNKNOWN || !here || !connects || dipo.stream || dipo.owner != OWNER_CAR || !ring_open()) return 0;      /* the ring: a stream begins with its only whole picture */
  ahead(CONNECTS, now, "one connects while this app is on the screen");
  return 1;
}
/* Its picture is there: carplay.c goes on from here as soon as the page asks. If it does not, the note is right all the same */
static void nobody_asks(u32 now, int here)
{
  enum { UNSEEN_MS = 3000 };
  if (!next.comes) next.comes = now | 1;
  if (here && (int)(now - next.comes) <= UNSEEN_MS) return;
  is_adapter("it has taken the screen by itself, and nobody here shows it");
  next_to(NOTHING, now);
}
/* Mini Ultra let go, then took the screen again after 1261 and 1294 ms (view-0029/0030).
 * Allow 2.5 s for that second stream even when it was plugged in before this app.
 * The shorter note after the car takes the screen (RETURNS) is unchanged. */
static u32 waited_for(void)
{
  enum { CONNECTS_MS = 5000, ADAPTER_MS = 5000, RETURNS_MS = 1200, LET_GO_MS = 2500 };
  if (next.state == CONNECTS) return CONNECTS_MS;
  if (phone.is == ADAPTER) return ADAPTER_MS;
  return next.state == LET_GO ? LET_GO_MS : RETURNS_MS;
}
void adapter_beat(u32 now, int fresh, int here)
{
  if (!dipo_at->kind->unasked) return;
  if (dipo.session < 3) { phone.is = UNKNOWN; phone.sent = 0; }
  if (dipo.stream) phone.sent = 1; else next.ran = 0;
  if (turn_phase >= OURS) {                            /* what is noted there is for turn.c */
    if (next.state) next_to(NOTHING, now);
    phone.cars = 0;
    return;
  }
  if (!met) { meets(); return; }
  if (!next.state && !begins(now, here)) return;
  if (dipo.session < 3 || !calm()) { not_ahead(); return; }
  if (adapter_has_it()) { nobody_asks(now, here); return; }
  if (!fresh || now - next.since <= waited_for()) { turn_ahead(); return; }      /* fresh: it may have taken the screen since the last look */
  if (next.state == CONNECTS) adapter_waited();
  not_ahead();
}
