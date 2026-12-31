/* car32.c - how DiPO.exe of an IHU 3.2 is dealt with, where it is more than a place or a number (those are in BUILDS, dipo.c), and how its pictures are shown: video.c and screen.c */
#include "turn.h"
#include "size.h"
#include "ring.h"
#include "touch.h"

static struct { u32 at, first, newest; } listed;       /* where the library keeps its list, the first one in it, and the newest at that time. 0: not known yet, or DiPO.exe is another one */
/* DipoClient.dll makes a screen for each connection, adds it to a list (its 0x572B4) and never takes one out. What it tells an iPhone is always the first one's
 * (0x576B4), while the client leads to the newest. So from the second connection on, what is written to the client's reaches nobody. Read in the DipoClient.dll
 * that belongs to 4971FD1F; the one of 0F5D5C05 is the same file.
 * As none is ever taken out, the first one stays the first: the list is only gone through when a new connection has brought a new screen. */
static u32 told_32(u32 client)
{
  enum { UI = 0x730E8, SCREENS = 0xA24FC, ARRAY = 0x156, COUNT = 0x1C / 4, ITEMS = 0x20 / 4 };      /* UI: see map.c. An array: its kind, ..., how many, where they are */
  u32 newest = client ? dipo_word(client + dipo_at->told) : 0, array[ITEMS + 1], size[4];
  if (listed.first && (!newest || newest == listed.newest)) return listed.first;
  if (!listed.at) {
    u32 ui = dipo_at->ui ? dipo_word(dipo_at->ui) : 0;
    if (ui <= UI || (ui - UI) & 0xFFF) return newest;
    listed.at = ui - UI + SCREENS;
  }
  u32 list = dipo_word(listed.at);
  if (!list || !dipo_peek(list, array, sizeof array) || (array[0] & 0xFFFF) != ARRAY || !array[COUNT]) return newest;
  u32 first = dipo_word(array[ITEMS]);
  if (!first || !dipo_peek(first + 0x18, size, sizeof size) || size_known(size, 4) < 0) return newest;      /* nothing is written to what does not look like a screen of ours */
  if (newest && newest != listed.newest) {
    u32 own[2] = { 0 };
    dipo_peek(newest + 0x18, own, sizeof own);
    LOG("[car] DipoClient.dll keeps %u screens (list %x). The first, which iPhones are told, %x: %ux%u. The client's own, %x: %ux%u",
        array[COUNT], list, first, size[0], size[1], newest, own[0], own[1]);
  }
  listed.newest = newest; listed.first = first;
  return first;
}
static int told_forget(int all)
{
  int had = listed.first != 0;
  listed.first = 0;
  if (all) listed.at = 0;
  return had;
}

static int taken_32(u32 in)
{
  if (in == SAID_CARPLAY) dipo_poke_word(dipo_at->status, turn_said);
  /* The camera or a call may have come in between. Its word may be the one that was just written over, but who has the screen was noted before that. */
  dipo.status = dipo_word(dipo_at->status); dipo.owner = dipo_word(dipo.screen + 0x1C);
  if (turn_is_lent()) {
    if (dipo.status == turn_said || dipo.status == SAID_CARPLAY) dipo.status = dipo.owner == 2 ? SAID_CAMERA : SAID_OFF;
    LOG("[car] the car took the screen at the same moment");
    dipo_poke(dipo_at->ask, &turn_no, 1);                          /* if DiPO.exe comes to our word only now, the phone must not be asked */
    turn_lend();
    if (in != SAID_CARPLAY && menu_ours_is_last(SAID_CARPLAY)) turn_ours_comes();     /* the car's word came before ours. The other way round, its word is the last one in the queue */
    return TAKE_DONE;
  }
  return in == SAID_CARPLAY ? TAKE_DONE : TAKE_FAILED;
}

static unsigned drawn(void) { return screen_drawn; }
enum { END_ROUNDS = 250 };                             /* 5 s. More than menu_call() needs to take a call back: if the app is gone before, DiPO.exe waits for its second signal for ever */
static int waits(void) { return VIDEO_SLOTS - video_room(); }
const picture_way video_way = { 0, 15, 3000, 0, END_ROUNDS, video_start, video_push, video_room, video_stop, video_closed, waits, drawn, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
const car car_32 = { "IHU 3.2", &video_way, 1, 1, 0, told_32, told_forget, 0, taken_32, 0, 0, 0 };

/* ---- one that does not wait to be asked ----
 * An iPhone's first word after it has connected is that the car has the screen, and then it waits to be asked. An adapter in its place, for CarPlay without
 * a cable, takes the screen by itself: in a car no later than a quarter of a second after it had connected. DiPO.exe has the menu switch to its own CarPlay page
 * at that word, and 0.6 seconds later this app was ended. So while one connects and this page is on the screen, the screen is noted as the phone's already, as
 * take() does it, and that word is no news. An iPhone's first word takes the note back. It is put there again until the phone is asked, as an adapter may say the
 * same before it takes the screen. Which of the two it is, the stream tells: it runs only while the phone has the screen. */
static u32 noted_at, left_at;                          /* since when; 0: it is not. left_at: when it was taken back though one was connected */
static u32 shown;                                      /* since when it sends a picture that the page has not asked for yet */
static int said_so, over;                              /* over: the page has not asked for this one's picture */
static u32 again_at;                                   /* since when it has let go of the screen, see adapter_again() */
static int over_then;                                  /* and the stream that it had before has ended */
static int took;                                       /* its stream ran then already */
static int quiet;                                      /* nobody waits for its picture, see adapter_hush() */
int adapter_stream(void) { return noted_at && !quiet && dipo.session == 4 && dipo.stream && (!again_at || over_then); }      /* it has not waited */
static void say_again(void)                            /* the car's own page is opened. DiPO.exe has not asked the phone for it, as that had the screen by our note */
{
  u32 owner = dipo_word(dipo.screen + 0x1C);                  /* the car's: the phone's first word has taken the note back since. Lent: the menu's next word is still to come */
  if (dipo.stream || (owner != OWNER_PHONE && owner != OWNER_CAR)) return;
  LOG("[car] the car's own CarPlay is opened meanwhile: its word is said once more, for the phone to be asked");
  if (dipo_poke_word(dipo.screen + 0x1C, OWNER_CAR) && dipo_poke_word(dipo_at->status, SAID_OTHER)) menu_say(SAID_CARPLAY, 0);
}
static void unshown(void)                              /* it has taken the screen by itself, and this app does not show it */
{
  LOG("[car] it has taken the screen by itself, and nobody here shows it: an adapter, which keeps it");
  turn_adapter = 1; noted_at = again_at = left_at = shown = quiet = 0;
}
static void not_shown(void)                            /* the app ends, and it may be about to take the screen under our note */
{
  left_at = 0; turn_said = dipo.status;
  if (dipo_poke_word(dipo.screen + 0x1C, OWNER_PHONE)) turn_car_takes();
}
enum { AFTER_MS = 3000 };                              /* so long after_it() looks on */
void adapter_end(int why)
{
  int hushed = quiet;
  if (!noted_at) return;
  noted_at = again_at = quiet = 0;
  if (!dipo.screen) return;
  took = dipo.session == 4 && dipo.stream;
  if (!took && dipo_word(dipo.screen + 0x1C) == OWNER_PHONE) dipo_poke_word(dipo.screen + 0x1C, dipo.owner = OWNER_CAR);      /* first of all: what the menu or the phone says from now on is news again */
  if (why == NOTE_ASKED) return;
  if (dipo_word(dipo_at->status) == SAID_CARPLAY) say_again();      /* perhaps since the last look only */
  else if (dipo.session == 4 && why == NOTE_ENDS) { if (!took && !hushed) not_shown(); }
  else if (dipo.session == 4) left_at = (GetTickCount() - (hushed ? AFTER_MS - 500 : 0)) | 1;      /* nobody has shown it for a while then */
}
/* What takes the place of this page may be the car's own CarPlay page. The menu's word for that comes a moment later. And an adapter may have taken the screen just before this page went, though its
 * stream begins only now: then the note was true, and is put there again */
static void after_it(u32 now)
{
  int t = (int)(now - left_at);
  u32 owner = dipo.screen ? dipo_word(dipo.screen + 0x1C) : OWNER_CAR;
  if (dipo.status == SAID_CARPLAY) { left_at = 0; if (dipo.screen && owner == OWNER_CAR) say_again(); }      /* it had come just before the note was taken back */
  else if (dipo.session != 4 || !dipo.screen || t > AFTER_MS || (dipo.status != SAID_MEDIA && dipo.status != SAID_OTHER)) left_at = 0;
  else if (took || owner != OWNER_CAR) left_at = 0;    /* its word came after that, and DiPO.exe has the menu open its own page, as without this app */
  else if (dipo.stream && dipo_poke_word(dipo.screen + 0x1C, OWNER_PHONE)) unshown();
}
/* At first such an adapter shows a picture of its own. Once its iPhone has come, 2 to 4 seconds later in a car, it lets go of the screen and takes it again for the iPhone's
 * picture (after 1.26 to 1.30 seconds on a Mini Ultra). That word too has the menu open its own page. So when it lets go, the screen is noted as the phone's at once, until its next
 * stream comes. An iPhone lets go when the user leaves CarPlay by the car's symbol there. Then nobody comes, and this page has its button after a moment. One that was connected
 * before this app came may be either */
enum { AGAIN_MS = 5000, UNKNOWN_AGAIN_MS = 2500, HUSH_MS = 1200 };
int adapter_takes_back(void) { return turn_adapter >= 0 && dipo.owner == OWNER_CAR && dipo.session == 4 && (turn_said == SAID_MEDIA || turn_said == SAID_OTHER); }
void adapter_again(u32 now)
{
  noted_at = again_at = now | 1; left_at = shown = quiet = 0; over_then = !dipo.stream;
}
/* The car has just taken the screen, or gets it now, and nobody here wants the phone's picture. An adapter takes it again all the same, see adapter_keeps(), and one that was connected before this app
 * came may be an adapter. So the screen is noted as the phone's for a moment. If a stream begins by itself in that time it is an adapter's, and it keeps the screen */
static u32 quiet_word;                                 /* what the menu said then: each new word begins that moment anew, as the car takes the screen again with it */
void adapter_hush(u32 now)
{
  if (dipo_at->kind->way->under || carplay_ending || size_theirs || turn_adapter < 0 || !dipo.screen || dipo.session != 4 || (dipo.status != SAID_MEDIA && dipo.status != SAID_OTHER)) return;
  if (!quiet) LOG("[car] an adapter may take the screen again by itself: that would be no news for a moment");
  noted_at = again_at = now | 1; quiet = 1; quiet_word = dipo.status; left_at = shown = 0; over_then = !dipo.stream;
}
int adapter_early(u32 now)      /* in each round until the phone is asked */
{
  if (!noted_at && !left_at && !turn_car_has && (dipo.session < 3 || !carplay_where)) { over = 0; return 1; }      /* nearly always */
  if (again_at && !dipo.stream) over_then = 1;
  if (quiet && dipo.status != quiet_word) adapter_hush(now);
  if (again_at && (dipo.session != 4 || (int)(now - again_at) >= (turn_adapter ? AGAIN_MS : quiet ? HUSH_MS : UNKNOWN_AGAIN_MS))) {
    if (!quiet) { LOG("[car] it has not taken the screen again"); adapter_end(NOTE_LEFT); return 0; }      /* as after any phone that gives it back */
    adapter_end(NOTE_LEFT);
    return 1;
  }
  if (!noted_at && turn_car_has) { if ((int)(now - turn_car_has) < HUSH_MS && !(carplay_wants && carplay_where)) adapter_hush(now); turn_car_has = 0; }
  int connects = dipo.session == 3 || (dipo.session == 4 && (again_at || (turn_connected && (int)(now - turn_connected) < 5000))), other = dipo.status == SAID_MEDIA || dipo.status == SAID_OTHER;
  if (!noted_at) {
    if (left_at) after_it(now);
    if (!connects) over = 0;
    if (!connects || over || !other || dipo.stream || !carplay_wants || !carplay_where || !dipo.screen || dipo_word(dipo.screen + 0x1C) != OWNER_CAR) return 1;
    LOG("[car] one connects while this app is on the screen: that is noted as the phone's, as it may take it by itself");
    if (!ring_open()) return 1;                                       /* its stream begins with the only whole picture */
    noted_at = now | 1; left_at = shown = 0; said_so = 0;
  }
  if (dipo.status == SAID_CARPLAY) { adapter_end(NOTE_LEFT); return 1; }
  if (dipo.stream && dipo.session == 4 && (!again_at || over_then)) {      /* run() goes on from here as soon as the page asks, which it does by itself */
    if (!shown) shown = now | 1;
    if (quiet || !carplay_where || (int)(now - shown) > 3000) { over = carplay_where; unshown(); }
    return 1;
  }
  if (!quiet && turn_adapter > 0 && (!carplay_wants || !carplay_where)) adapter_hush(now);      /* this page has gone meanwhile */
  if (!connects || !other || (!quiet && (!carplay_wants || !carplay_where))) { adapter_end(NOTE_LEFT); return 1; }
  if (dipo_word(dipo.screen + 0x1C) != OWNER_CAR) return 1;
  if (dipo.session == 4 && turn_connected && !said_so++) LOG("[car] its word is that the car has the screen, %u ms after it had connected", now - turn_connected);
  dipo_poke_word(dipo.screen + 0x1C, OWNER_PHONE);
  return 1;
}

/* Between being asked and taking the screen an iPhone may say once more that the car has it: seen once in a car, within 44 ms after it was asked, where a route had just gone on. That takes back
 * the note of take(): then its taking the screen is news, the menu switches to the car's own CarPlay page, and this app is ended. So the note is put there again until its stream runs, in each
 * round. If it is the car itself that takes the screen, the menu has just said something else. One that takes the screen by itself: see adapter_again() */
void adapter_on(u32 asked, u32 now)
{
  enum { ANSWER_MS = 2000 };                           /* its stream has begun within half a second, each time */
  static u32 told;
  if (dipo.stream || turn_adapter > 0 || (int)(now - asked) > ANSWER_MS || dipo_word(dipo.screen + 0x1C) != OWNER_CAR || dipo_word(dipo_at->status) != turn_said || menu_says_else(turn_said)) return;
  if (told != asked) { told = asked; LOG("[car] once more its word is that the car has the screen, %u ms after it was asked: that stays noted as the phone's", now - asked); }
  dipo_poke_word(dipo.screen + 0x1C, OWNER_PHONE);
}

/* When the camera or a call is over, or the stream has to begin anew, the phone is asked half a second after the car has taken the screen. An adapter may take it again by itself just before
 * that. So it is noted as the phone's all the time, and if the next stream begins without the phone having been asked, run() goes on with that one */
void adapter_wait(u32 now)      /* WAITING, in each round */
{
  if (again_at && !over_then && !dipo.stream) over_then = ring_need_key = 1;      /* the next stream begins with a whole picture */
  if (turn_adapter < 0 || dipo.session != 4 || !dipo.screen || turn_is_lent()) { noted_at = again_at = 0; return; }
  if (dipo.status != SAID_MEDIA && dipo.status != SAID_OTHER) { adapter_end(NOTE_LEFT); return; }
  if (!noted_at) { noted_at = again_at = now | 1; quiet = left_at = shown = 0; over_then = !dipo.stream; if (over_then) ring_need_key = 1; }
  if (dipo_word(dipo.screen + 0x1C) == OWNER_CAR && dipo_word(dipo_at->status) == dipo.status && !menu_says_else(dipo.status)) dipo_poke_word(dipo.screen + 0x1C, OWNER_PHONE);
}

/* 1: the phone keeps the screen, though nobody shows its picture any more. An adapter for CarPlay without a cable takes the screen again by itself, 0.52 and 0.55 s after this app had given it
 * back (in a car, both times that it was closed on the home screen). For DiPO.exe that is news: the menu switched to the car's own CarPlay page, and this app was ended. If nobody takes the
 * screen from the adapter, there is no news. The guard keeps large pictures from the unit's player as before, and small ones that player reads along, so the car's own page has them when it is opened */
int adapter_keeps(void)
{
  return !dipo_at->kind->way->under && turn_phase == OURS && turn_adapter > 0 && dipo.session == 4 && (turn_said == SAID_MEDIA || turn_said == SAID_OTHER) && dipo_word(dipo_at->status) == turn_said && dipo_word(dipo.screen + 0x1C) == OWNER_PHONE;
}

void adapter_taken(void) { noted_at = again_at = 0; }
int adapter_busy(void) { return noted_at || left_at || turn_adapter > 0; }
int adapter_waiting(void) { return again_at && noted_at && !quiet; }
void adapter_gone(void) { noted_at = again_at = left_at = turn_car_has = quiet = turn_adapter = 0; }
void adapter_asked(void)
{
  if (noted_at && turn_connected && (int)(noted_at - turn_connected) < 300 && turn_word_came()) {
    turn_adapter = -1;
    map_iphone();
  }
  adapter_end(NOTE_ASKED);
}
int adapter_accept(u32 now)
{
  turn_said = dipo.status;
  int told = menu_say(SAID_CARPLAY, turn_as_seen);
  if (told == SAY_NOT) return 0;
  LOG("[car] it has taken the screen by itself, no more than %u ms after it had %s: that is CarPlay; size %d", now - (again_at ? again_at : turn_connected), again_at ? "let go of it" : "connected", carplay_size);
  noted_at = again_at = turn_connected = 0;
  turn_adapter = 1;
  turn_to(OURS, "the adapter took the screen");
  if (told == SAY_DONE) dipo_at->kind->taken(turn_wait_status(SAID_CARPLAY, turn_said));
  return 1;
}
