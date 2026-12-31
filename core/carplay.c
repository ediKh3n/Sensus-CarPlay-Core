/* carplay.c - the phone's CarPlay picture in full view, from the unit's own programs.
 *
 * The unit's DiPO.exe talks to the iPhone. It tells the phone how large the picture may be, puts the H.264 it gets into shared memory
 * (the "ring"), from where the unit's player takes it, and hands touches on. The menu tells it with one call what is on the screen.
 * So nothing of that is done again here. This
 *   1. writes a larger picture size (the unit has 748 x 480) to where DiPO.exe takes it from when an iPhone connects,
 *   2. makes the menu's call "CarPlay is on the screen" while the app is on the screen, so that the phone sends its picture,
 *   3. reads along in the ring, gives the pictures to a decoder of our own (video.c), and keeps large ones from the unit's player, and
 *   4. tells DiPO.exe where the picture is, and which finger is meant for it.
 * An iPhone that was connected before the app was opened was told the unit's size. If the app asks for it, it is made to connect once more: rejoin30.c.
 * Everything is in memory: when the unit restarts, it is as it was. No file or setting of the unit is changed.
 *
 * All places and names below were read out of the programs of an IHU 3.2, and of a 3.0. Before anything is written, the code of the running
 * DiPO.exe is compared with those by a checksum; with one that is not in BUILDS, this does nothing. */
#include "car.h"
#include "h264.h"

volatile unsigned carplay_sum;
volatile int carplay_plane, carplay_lent, carplay_route, carplay_link, carplay_size, carplay_live, carplay_x, carplay_y, carplay_w, carplay_h;
static volatile int wanted, wants, full, new_size, presses, may_under;      /* from the page. wants: what it has said last, though the picture may have ended since */
volatile int ending;

/* ---- DiPO.exe's memory. It is always loaded at 0x10000 ---- */
enum { CODE = 0x1E000, CODE_BYTES = 0x1A000 };         /* the functions that were read */
static const car car_32;
enum { PLACES = 9 };                                   /* from status to stream: looked for in its code */
static const places BUILDS[] = {
  { 0x4971FD1F, 0xC2ADC, 0xD038C, 0xD0390, 0xD0398, 0xD03A8, 0xD03AC, 0xD03B9, 0xD03BC, 0xD03ED, 0xBF124, 0x3C, 0x2C, 6, 3, 60, &car_32 },
  { 0x0F5D5C05, 0xC2ACC, 0xD037C, 0xD0380, 0xD0388, 0xD0398, 0xD039C, 0xD03A9, 0xD03AC, 0xD03DD, 0xBF124, 0x3C, 0x2C, 6, 3, 60, &car_32 },      /* found by zengchao0215 (Lysview, pull request 2); ui is from its table of imports, where it did not move with the others */
  { 0xD9E75D0D, 0xBBA60, 0xC9150, 0xC9154, 0xC915C, 0xC916C, 0xC9170, 0xC917D, 0xC9180, 0xC91B1, 0, 0x34, 0x24, 4, 2, 30, &car_30 },      /* an IHU 3.0, found by kaamo5 */
  { 0x08B3C81F, 0xBBA60, 0xC9150, 0xC9154, 0xC915C, 0xC916C, 0xC9170, 0xC917D, 0xC9180, 0xC91B1, 0, 0x34, 0x24, 4, 2, 30, &car_30 },      /* that of 1 July 2018: mazzarin compared both, function by function, and each of these is at the same place (Stormbreaker 0.1.16, PORT-IHU30.md) */
};
const places *build = BUILDS;                          /* the right one from known() on */
static unsigned drawn(void) { return screen_drawn; }
/* video.c and screen.c: an IHU 3.2. It stands here for the compiler to see what is in it, see run() */
enum { END_ROUNDS = 250 };                             /* 5 s. More than call() needs to take a call back: if the app is gone before, DiPO.exe waits for its second signal for ever */
static int waits(void) { return VIDEO_SLOTS - video_room(); }
static const picture_way video_way = { 0, 15, 3000, 0, END_ROUNDS, video_start, video_push, video_room, video_stop, video_closed, waits, drawn, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
static const picture_way *its_way = &video_way;        /* the one of the unit that runs */
int carplay_waits(void) { return its_way->waits(); }
static const u32 unit_size[6] = { 748, 480, 134, 86, 8, 60 };
static u32 our_size[6] = { FULL_W, FULL_H, 134, 153, 8, 60 };      /* 748 pixels are 134 mm. The last one becomes places.fps */
static HANDLE dipo;
static u32 dipo_id;
u32 dipo_number(void) { return dipo_id; }
static HANDLE (*open_process)(DWORD, BOOL, DWORD);
static BOOL (*read_memory)(HANDLE, const void *, void *, DWORD, DWORD *), (*write_memory)(HANDLE, void *, const void *, DWORD, DWORD *);

int peek(u32 at, void *to, u32 n)
{
  DWORD got = 0;
  return read_memory(dipo, (const void *)at, to, n, &got) && got == n;
}
u32 word(u32 at) { u32 v = 0; return peek(at, &v, 4) ? v : 0; }
int poke(u32 at, const void *from, u32 n)
{
  DWORD put = 0;
  if (write_memory(dipo, (void *)at, from, n, &put) && put == n) return 1;
  LOGE("[car] writing %u bytes at %x failed, error %u", n, at, GetLastError());
  return 0;
}
int poke_word(u32 at, u32 v) { return poke(at, &v, 4); }
int dipo_peek(u32 at, void *to, u32 n) { return peek(at, to, n); }
int dipo_poke(u32 at, const void *from, u32 n) { return poke(at, from, n); }
HANDLE dipo_process(void) { return dipo; }
int dipo_map;

typedef struct { DWORD size, usage, id, heap, module, threads, parent; LONG priority; DWORD flags; wchar_t exe[260]; DWORD base, key; } process_entry;

static int rival;                                      /* Lysview runs: it writes the same places, and does not know of alone() */
/* which programs run: gives DiPO.exe's number, and tells the log who has come and gone */
static u32 programs(void)
{
  static HANDLE (*snapshot)(DWORD, DWORD);
  static BOOL (*done)(HANDLE), (*first)(HANDLE, void *), (*next)(HANDLE, void *);
  static process_entry p;
  static struct { u32 id; int there; wchar_t exe[32]; } have[96];
  static int n, before;
  static const wchar_t name[] = L"dipo.exe", other[] = L"lysview.exe";
  u32 id = 0;
  int i;
  if (!snapshot) {
    HANDLE t = dll_load("toolhelp.dll"), core = dll_load("coredll.dll");
    open_process = dll_function(core, "OpenProcess"); read_memory = dll_function(core, "ReadProcessMemory"); write_memory = dll_function(core, "WriteProcessMemory");
    done = dll_function(t, "CloseToolhelp32Snapshot"); first = dll_function(t, "Process32First"); next = dll_function(t, "Process32Next");
    snapshot = dll_function(t, "CreateToolhelp32Snapshot");
  }
  if (!snapshot || !done || !first || !next || !open_process || !read_memory || !write_memory) return 0;
  HANDLE h = snapshot(2 | 0x40000000, 0);              /* programs, without their heaps */
  if (h == INVALID_HANDLE_VALUE) return 0;
  for (i = 0; i < n; i++) have[i].there = 0;
  rival = 0;
  p.size = sizeof p;
  for (int ok = first(h, &p); ok; ok = next(h, &p)) {
    for (i = 0; name[i] && (p.exe[i] | 32) == (name[i] | 32); i++) ;
    if (!name[i] && !p.exe[i]) id = p.id;
    for (i = 0; other[i] && (p.exe[i] | 32) == (other[i] | 32); i++) ;
    if (!other[i] && !p.exe[i]) rival = 1;
    for (i = 0; i < n && have[i].id != p.id; i++) ;
    if (i == 96) continue;
    if (i == n) {
      n++; have[i].id = p.id;
      for (int k = 0; k < 32; k++) if (!(have[i].exe[k] = k < 31 ? p.exe[k] : 0)) break;
      if (before) LOG("[unit] %S has started", have[i].exe);
    }
    have[i].there = 1;
  }
  done(h);
  for (i = 0; i < n; ) if (have[i].there) i++; else { LOG("[unit] %S has ended", have[i].exe); have[i] = have[--n]; }
  before = 1;
  return id;
}

/* Two apps on this core must not both write. The first one has this name for as long as it runs; the unit takes it back when the app ends, however it does. */
static int alone(void)
{
  static HANDLE mine;
  if (mine) return 1;
  HANDLE unit = LoadLibraryW(L"coredll.dll");          /* asked for by name: no app that ran in a car has needed it, and an app that needs what is not there does not start */
  void (*clear)(DWORD) = unit ? GetProcAddressW(unit, L"SetLastError") : 0;
  if (!clear) return 1;                                /* an old 183 would look like another app */
  clear(0);
  HANDLE h = CreateMutexW(0, 0, L"CarPlayCoreOwner");
  if (h && GetLastError() == 183) { CloseHandle(h); return 0; }
  mine = h;
  return 1;
}

enum { PART = 1024 };
static u32 part[PART];                                 /* of the code; for the two below */
int checksum(u32 at, u32 bytes, u32 *sum)              /* FNV-1a over 32-bit words. 0: it cannot be read */
{
  *sum = 0x811C9DC5u;
  for (u32 n; bytes; at += n, bytes -= n) {
    n = bytes < sizeof part ? bytes : sizeof part;
    if (!peek(at, part, n)) { LOGE("[car] DiPO.exe cannot be read at %x, error %u", at, GetLastError()); return 0; }
    for (u32 i = 0; i < n / 4; i++) *sum = (*sum ^ part[i]) * 0x01000193u;
  }
  return 1;
}

/* Which build runs, by the checksum of its code. That does not say whether our places are right for it. But its code has the address of each of
 * them, as whole words, wherever it uses one (4 to 19 times each in 4971FD1F). So a build of which one is not there is left alone too. */
static int known(void)
{
  u32 sum, seen[PLACES] = { 0 };
  const places *b = BUILDS, *end = BUILDS + sizeof BUILDS / sizeof *BUILDS;
  if (!checksum(CODE, CODE_BYTES, &sum)) return LINK_CLOSED;
  carplay_sum = sum;
  while (b < end && b->sum != sum) b++;
  if (b == end) { LOGE("[car] this DiPO.exe is another one: %x. Nothing is changed", sum); return LINK_OTHER; }
  for (u32 at = CODE; at < CODE + CODE_BYTES; at += sizeof part) {
    if (!peek(at, part, sizeof part)) { LOGE("[car] DiPO.exe cannot be read at %x, error %u", at, GetLastError()); return LINK_CLOSED; }
    for (int i = 0; i < PART; i++) for (int k = 0; k < PLACES; k++) seen[k] += part[i] == (&b->status)[k];
  }
  LOG("[car] this DiPO.exe is %x; its code has our places %u %u %u %u %u %u %u %u %u times", sum, seen[0], seen[1], seen[2], seen[3], seen[4], seen[5], seen[6], seen[7], seen[8]);
  for (int k = 0; k < PLACES; k++) if (!seen[k]) { LOGE("[car] it does not use %x. Nothing is changed", (&b->status)[k]); return LINK_OTHER; }
  const picture_way *its = b->kind->way;
  LOG("[car] an %s", b->kind->name);
  if (its->under && !may_under) { LOGE("[car] its picture lies under the window, and this app's page is not made for that. Nothing is changed"); return LINK_OTHER; }
  build = b; dipo_map = b->ui || b->kind->way->under; our_size[5] = b->fps; its_way = its;
  if (its->found) its->found();
  if (its->fps) our_size[5] = its->fps();
  carplay_plane = its->under;
  return LINK_READY;
}

/* ---- the call that the menu makes. The menu's programs call each other through shared memory: a number of the function and its
 * arguments go into the callee's queue, and two events are set: one for a callee that is in a call already, one that wakes it. After the
 * answer it waits, without a limit, for the first event once more, and does nothing else until then: no iPhone, no touches, no menu.
 * Shared memory of theirs has its size in front, 4 bytes. ---- */
typedef struct { u32 bytes, room, put, got, state, data[4]; } queue;
enum { QUEUE_ROOM = 0x10400, FREE = 0, CALLED = 1, DONE = 4 };      /* 2: it runs, 3: its answer did not fit */
static volatile queue *calls;
static HANDLE calls_lock, calls_event, calls_wake;

static void *shared(const wchar_t *name)               /* only if it is there already */
{
  HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, 0, PAGE_READWRITE, 0, 0x100, name);
  if (h && GetLastError() != 183) { CloseHandle(h); h = 0; }
  void *p = h ? MapViewOfFile(h, 2, 0, 0, 0) : 0;
  if (!p) LOGE("[car] there is no shared memory %S", name);
  return p;
}

static int find_calls(void)
{
  static wchar_t w[80];
  const u8 *list = shared(L"UI_FUNCDB_SHAREDINFO_MEMORY");
  if (!list) return 0;
  list += 4;
  int n = *(const int *)(list + 0x80), i, mine = -1;
  for (i = 0; i < n && i < 40; i++) {
    u32 id = *(const u32 *)(list + 0x2888 + 4 * i);
    if (id == dipo_id) mine = i;
  }
  if (mine >= 0) {
    const wchar_t *wake = (const wchar_t *)(list + 0x1488 + 128 * mine);
    LOG("[car] called as %d: %S, woken by %S", mine, (const wchar_t *)(list + 0x88 + 128 * mine), wake);
    calls_wake = CreateEventW(0, 0, 0, wake);
  }
  UnmapViewOfFile(list - 4);
  if (mine < 0) { LOGE("[car] DiPO.exe is not among the %d programs that can be called", n); return 0; }
  wsprintfW(w, L"UI_FUNCDB_QUEUE_FUNCTION_%02d", mine);
  volatile queue *q = shared(w);
  if (!q) return 0;
  if (q->room != QUEUE_ROOM) { LOGE("[car] its queue has another form: %x %x", q->bytes, q->room); return 0; }
  wsprintfW(w, L"UI_FUNCDB_QUEUE_SYNC_FUNCTION_%02d", mine);
  calls_lock = CreateMutexW(0, 0, w);
  wsprintfW(w, L"UI_FUNCDB_SERVER_FUNCWAIT_%02d", mine);
  calls_event = CreateEventW(0, 0, 0, w);
  if (!calls_lock || !calls_event || !calls_wake) return 0;
  calls = q;
  return 1;
}

/* 1: the lock is ours. That is so with 0x80 too: a program ended while it had it. Taken for a failure, it would stay locked for all others. */
static int locked(HANDLE it, u32 ms) { u32 r = WaitForSingleObject(it, ms); return r == 0 || r == 0x80; }

static u32 our_word;                                   /* what say() said last */
enum { NO_WORD = 99 };
static int words_stay;                                 /* 1: a word can still be read in the queue once it is answered. Seen at our own */
int menu_was_last(void) { return words_stay && !calls->data[0] && calls->data[1] != our_word; }
static int menu_says_else(u32 noted) { return menu_was_last() && calls->data[1] != noted; }
/* 1: the menu has just said something that DiPO.exe has not come to yet: the word in the queue is neither ours nor the one that is noted. Only once
 * for each: a word that is still there at the next question has been taken in, or passed over. */
int unheard(u32 noted)
{
  static u32 passed = 99;
  if (!calls || calls->data[0]) return 0;
  u32 last = calls->data[1];
  if (last == noted || last == our_word || last == passed) { passed = 99; return 0; }
  passed = last;
  LOG("[car] the menu has just said %u, which is not noted yet", last);
  return 1;
}

/* words: the function's number, and what it is given. The menu fills the queue without its lock, so one that has just changed is left alone. */
/* before: what has to be done right before the words go into the queue, so that DiPO.exe cannot come to the menu's word in between. If it gives anything but SAY_DONE, nothing is called */
int call(const u32 *words, int n, int (*before)(void), const char *what)
{
  if (!calls && !find_calls()) return SAY_FAILED;
  for (int i = 0; i < 100; i++) {
    u32 put = calls->put, state = calls->state;
    Sleep(5);
    if (state != FREE || calls->state != FREE || calls->put != put || !locked(calls_lock, 200)) continue;
    int ours = calls->state == FREE && calls->put == put, may = ours && before ? before() : SAY_DONE;
    if (ours && may == SAY_DONE && words[0] && (calls->state != FREE || calls->put != put)) may = SAY_NOT;      /* the menu has filled it just now: a key can wait. Not our own word, as what take_notes() has noted belongs to it */
    if (ours && may == SAY_DONE) {
      calls->got = 0; for (int k = 0; k < n; k++) calls->data[k] = words[k];
      if (!words[0]) our_word = words[1];
      calls->put = 4 * (u32)n;
      __sync_synchronize();
      calls->state = CALLED;
      SetEvent(calls_event); SetEvent(calls_wake);
    }
    ReleaseMutex(calls_lock);
    if (may != SAY_DONE) return may;
    if (!ours) continue;
    u32 t = GetTickCount();
    while (calls->state < 3 && GetTickCount() - t < 2000) Sleep(1);
    state = calls->state;
    if (state == DONE && !words[0] && words[1] && calls->data[1] == words[1]) words_stay = 1;
    WaitForSingleObject(calls_lock, 1000);             /* it has the lock until it has cleared the event for the wait after its answer */
    calls->state = FREE;
    ReleaseMutex(calls_lock);
    SetEvent(calls_event);
    if (state == DONE) LOG("[car] %s (%u), done after %u ms", what, words[1], GetTickCount() - t);
    else LOGE("[car] %s (%u), but no answer: %u", what, words[1], state);
    return state == DONE ? SAY_DONE : SAY_FAILED;
  }
  LOGE("[car] its queue does not get free: %u", calls->state);
  return SAY_FAILED;
}
int say(u32 what, int (*before)(void)) { const u32 words[] = { 0, what }; return call(words, 2, before, "said what is on the screen"); }      /* function 0 */

/* ---- what is going on in DiPO.exe ---- */
struct car_state is;
static int phase;                                      /* see turn_to() */

/* The first iPhone after the unit's start is told the size in the settings, which is then noted down for all that follow. From then on the
 * settings only scale touches, so they have to be what the connected iPhone has. */
static int size_in(const u32 *v, int n)                /* 1: ours, 0: the unit's, -1: neither */
{
  if (!memcmp(v, our_size, 4u * (u32)(n < 5 ? n : 5)) && (n < 6 || v[5] == our_size[5] || (its_way->fps && (v[5] == 30 || v[5] == 60)))) return 1;      /* another version, or this one before it changed its mind, may have asked for another number */
  return !memcmp(v, unit_size, 4u * (u32)n) ? 0 : -1;
}
int set_settings(int ours)
{
  const u32 *to = ours ? our_size : unit_size;
  LOG("[car] picture size in the settings: %ux%u", to[0], to[1]);
  log_sync();
  return poke(is.settings, to, sizeof our_size);
}
/* see told_32() */
static struct { u32 at, first, newest; } listed;       /* where the library keeps its list, the first one in it, and the newest at that time. 0: not known yet, or DiPO.exe is another one */
/* is.told looked for anew, and what is there is a size that we know. So before each write: a place that is only remembered may be somebody else's by now */
static int told_sure(void)
{
  u32 t[4];
  listed.first = 0;
  is.told = build->kind->told(word(build->client));
  return is.told && peek(is.told + 0x18, t, sizeof t) && size_in(t, 4) >= 0;
}
static int set_told(int ours)                          /* 0: it cannot be written; -1: nothing was, as it is not to be found */
{
  static int said_so;
  if (!told_sure()) { if (!said_so++) LOG("[car] what the next iPhone is told is not where it was: nothing is written"); return -1; }
  const u32 *to = ours ? our_size : unit_size;
  LOG("[car] the next iPhone is told %ux%u", to[0], to[1]);
  log_sync();
  return poke(is.told + 0x18, to, 16) && poke_word(is.told + 0x10, to[5]);
}

static int told_ours(void) { u32 t[4]; return is.told && peek(is.told + 0x18, t, sizeof t) && size_in(t, 4) == 1; }

static int between;                                    /* the iPhone's session has been ended by rejoin30.c, and the next one has not begun */
static int sizes(void)                                 /* does what the page has asked for; gives carplay_size, or -1: out of reach */
{
  u32 v[6], t[4];
  int wish = new_size, alone = is.session <= 1 || !is.told || between;      /* no iPhone, or none has been told a size yet, though the first may be connecting */
  if (!is.settings || !peek(is.settings, v, sizeof v)) return 0;
  if (build->kind->told_late && is.told && peek(is.told + 0x18, t, sizeof t) && size_in(t, 4) < 0) {      /* nothing has been written there yet: it may be anything */
    static u32 unknown;
    if (unknown != is.told) { unknown = is.told; LOGE("[car] what iPhones are told is not a size we know, left alone: %x: %x %x %x %x", is.told, t[0], t[1], t[2], t[3]); }
    new_size = 0;                                      /* no iPhone would get the size that is wished for */
    return size_in(v, 6) > 0 ? 3 : 0;
  }
  int has = size_in(v, 6), next = is.told && peek(is.told + 0x18, t, sizeof t) ? size_in(t, 4) : has;      /* this iPhone, the next one */
  if (next < 0 && listed.first && told_sure() && peek(is.told + 0x18, t, sizeof t)) next = size_in(t, 4);      /* the library has another list */
  if (has < 0 || next < 0) {
    if (!wish) return 0;
    LOGE("[car] not the size that was expected, left alone: %ux%u, %ux%u mm, %x, %u a second; next %d", v[0], v[1], v[2], v[3], v[4], v[5], next);
    return -1;
  }
  if (wish) {
    int done = is.told && (next != (wish > 0) || (wish > 0 && its_way->fps && word(is.told + 0x10) != our_size[5])) ? set_told(wish > 0) : 1;
    if (!done) return -1;
    if (done < 0) return carplay_size;                 /* at the next look */
    if (is.told || is.session <= 1) new_size = 0;      /* or the first iPhone is just connecting: once more when it is noted down */
    next = wish > 0;
  }
  int to = alone ? next : carplay_w != FULL_W ? has : carplay_h == FULL_H ? 1 : carplay_h == (int)unit_size[1] ? 0 : has;
  if ((to != has || (to && v[5] != our_size[5])) && !set_settings(to)) return -1;
  return to ? next ? 2 : 3 : next ? 1 : 0;
}

/* ---- the unit's player: its decoder is set up for 748 x 480. See guard() ---- */
enum { ALL, FIRST, NONE };                             /* what it gets of the stream: all; to be seen by the first picture; nothing */
static volatile int player_gets;
static const volatile u32 *guarded;                    /* once the guard runs: how much is in the ring */

/* An iPhone that has connected tells DiPO.exe who has the screen: the car. Until that has come, nothing may be noted or asked: DiPO.exe would take our
 * note back, and have the menu switch to its own CarPlay page at the phone's next word. DiPO.exe keeps something of each such word at input + 0x40: 0, 1
 * or 2. Only its keys use it, and look for 1 and 2. So a 3 put there while the iPhone connects is gone once its first word has come. */
#define NOT_YET 3u
static u32 connected;                                  /* since when; 0: it was when the app started, or it has been asked since */
static int adapter;                                    /* the one that is connected: 1 it has taken the screen by itself, -1 it waited to be asked, as an iPhone does, 0 not known. See note_again() */
static void await_word(void)                           /* at each look, whether or not the page wants the picture just then */
{
  static int put, before = -1;
  if (is.session == 4 && before != 4) connected = before >= 0 ? GetTickCount() | 1 : 0;
  before = (int)is.session;
  if (is.session < 3) adapter = 0;
  if (is.session != 2 && is.session != 3) { if (is.session != 4) put = 0; return; }
  if (!put && is.input && build->kind->words) put = poke_word(is.input + 0x40, NOT_YET);
}
static int word_came(void) { return !is.input || word(is.input + 0x40) != NOT_YET; }

/* DipoClient.dll makes a screen for each connection, adds it to a list (its 0x572B4) and never takes one out. What it tells an iPhone is always the first one's
 * (0x576B4), while the client leads to the newest. So from the second connection on, what is written to the client's reaches nobody. Read in the DipoClient.dll
 * that belongs to 4971FD1F; the one of 0F5D5C05 is the same file.
 * As none is ever taken out, the first one stays the first: the list is only gone through when a new connection has brought a new screen. */
static u32 told_32(u32 client)
{
  enum { UI = 0x730E8, SCREENS = 0xA24FC, ARRAY = 0x156, COUNT = 0x1C / 4, ITEMS = 0x20 / 4 };      /* UI: see map.c. An array: its kind, ..., how many, where they are */
  u32 newest = client ? word(client + build->told) : 0, array[ITEMS + 1], size[4];
  if (listed.first && (!newest || newest == listed.newest)) return listed.first;
  if (!listed.at) {
    u32 ui = build->ui ? word(build->ui) : 0;
    if (ui <= UI || (ui - UI) & 0xFFF) return newest;
    listed.at = ui - UI + SCREENS;
  }
  u32 list = word(listed.at);
  if (!list || !peek(list, array, sizeof array) || (array[0] & 0xFFFF) != ARRAY || !array[COUNT]) return newest;
  u32 first = word(array[ITEMS]);
  if (!first || !peek(first + 0x18, size, sizeof size) || size_in(size, 4) < 0) return newest;      /* nothing is written to what does not look like a screen of ours */
  if (newest && newest != listed.newest) {
    u32 own[2] = { 0 };
    peek(newest + 0x18, own, sizeof own);
    LOG("[car] DipoClient.dll keeps %u screens (list %x). The first, which iPhones are told, %x: %ux%u. The client's own, %x: %ux%u",
        array[COUNT], list, first, size[0], size[1], newest, own[0], own[1]);
  }
  listed.newest = newest; listed.first = first;
  return first;
}

static u32 car_has;                                    /* since when the car has the screen, or the menu has said another word since; 0: it does not have it, or that was seen to */
static void who_has(void)                              /* what the menu said last, and who has the screen */
{
  u32 had = is.owner, heard = is.status;
  is.status = word(build->status); is.owner = is.screen ? word(is.screen + 0x1C) : 0;
  if (is.owner != OWNER_CAR) car_has = 0; else if (had != OWNER_CAR || heard != is.status) car_has = GetTickCount() | 1;
  if (build->kind->left_over && phase != OURS) build->kind->left_over();      /* the screen is not left over from a loan while it is ours: that is the camera, whose word comes in a moment */
}

int look(void)                                         /* 0: DiPO.exe is not there any more */
{
  static u32 told[4] = { 99, 99, 99, 99 };
  static int refused;                                  /* this DiPO.exe cannot be written: the page says that it is out of reach */
  u32 client;
  u8 stream = 0;
  if (!peek(build->client, &client, 4)) { refused = 0; memset(&listed, 0, sizeof listed); return 0; }      /* the next one may be written, and has a list of its own */
  is.client = client; is.settings = client ? word(client + build->settings) : 0; is.told = build->kind->told(client);
  if (is.settings) is.settings += 0x60;
  is.screen = word(build->screen); is.input = word(build->input);
  is.session = word(build->session); who_has();
  peek(build->stream, &stream, 1); is.stream = stream;
  u32 turns = build->kind->guides ? word(build->input + 4) : 0, route = turns ? word(turns + 8) : 0;      /* DiPOAppAppState: who guides. A route in the car's own navigation ends the iPhone's, and the other way round. */
  if (route <= 2 && (int)route != carplay_route) LOG("[car] a route is guided by %s", !route ? "nobody" : route == 1 ? "the iPhone" : "the car's own navigation, which ends one of the iPhone's");
  if (route <= 2) carplay_route = (int)route;
  if (guarded && !is.stream && (player_gets == ALL || !*guarded)) player_gets = FIRST;
  if (told[0] != is.session && is.session > 1) {       /* beside what it then sends, this says whether an iPhone, or an adapter in its place, keeps to it */
    u32 next[2] = { 0 }, now_is[2] = { 0 };
    if (is.told) peek(is.told + 0x18, next, sizeof next);
    if (is.settings) peek(is.settings, now_is, sizeof now_is);
    LOG("[car] an iPhone connects: it is told %ux%u, the settings say %ux%u", next[0], next[1], now_is[0], now_is[1]);
  }
  if (told[0] != is.session || told[1] != is.status || told[2] != is.owner || told[3] != is.stream)
    LOG("[car] iPhone %u, on the screen %u, owner %u, stream %u", told[0] = is.session, told[1] = is.status, told[2] = is.owner, told[3] = is.stream);
  await_word();
  int phone = is.session == 3 || is.session == 4;
  int size = refused ? 0 : sizes();
  if (size < 0) refused = 1;
  if (refused) size = new_size = 0;
  carplay_size = size;
  carplay_link = refused ? LINK_CLOSED : phone ? LINK_PHONE : LINK_READY;
  return 1;
}

int wanted_full(void) { return !ending && wanted && full == PLACE_FULL; }
void between_sessions(void) { between = 1; if (ending) new_size = -1; look(); between = 0; }

/* ---- the picture's place, for touches ---- */
int touch_place(u32 *p)                                /* its corner on the screen, and how large it is for touches; 0: not known */
{
  return is.input && is.settings && peek(is.input + 0xC, p, 8) && peek(is.settings, p + 2, 8);
}
static u32 area_was[4];
static void place_touches(const u32 *a)
{
  u32 v[4], thread = word(is.input + 8);
  if (is.input && peek(is.input + 0xC, v, 16) && memcmp(v, a, 16)) {
    if (!area_was[2]) memcpy(area_was, v, 16);
    LOG("[car] touches: from %u,%u %ux%u to %u,%u %ux%u", v[0], v[1], v[2], v[3], a[0], a[1], a[2], a[3]);
    poke(is.input + 0xC, a, 16);
  }
  if (thread && peek(thread + 0xF0, v, 16) && memcmp(v, a, 16)) poke(thread + 0xF0, a, 16);
}

/* ---- taking the screen for the phone, and giving it back ---- */
/* Who has the screen, for us. One variable, and it changes only in turn_to():
 *   IDLE     not to be shown, or no iPhone
 *   CONNECTING  to be shown, and the iPhone's connection is not complete yet
 *   WAITING  to be shown, and the car has the screen: the phone is asked as soon as the menu says something that allows it
 *   OURS     the phone has the screen and its picture is here
 *   LENT     it was ours or about to be, and the car has it for the camera, a call or while the screen is dark. On a 3.0 also while the page is not in full view
 * IDLE -> CONNECTING -> WAITING -> OURS -> LENT -> WAITING; WAITING -> LENT if the car needs the screen before the phone was asked; OURS -> WAITING where the menu takes the screen for good; from all to IDLE at the end.
 * What leads from one to the next is what DiPO.exe has noted. That stays until the next word, so it does not matter when it is read. */
void turn_to(int next)
{
  static const char *const names[] = { "idle", "connecting", "waiting", "ours", "lent" };
  if (next == phase) return;
  LOG("[car] the screen: %s -> %s", names[phase], names[next]);
  phase = next;
}
static const u8 no = 0;
u32 said;
static int lent_to_car(u32 owner) { return owner >= OWNER_LENT && owner < build->phone; }

u32 wait_status(u32 v, u32 from)                       /* a call is only noted down; its one thread for all of this comes to it later. Gives v or NOT_TAKEN_IN, or what the menu said meanwhile, if that is not `from` and nothing else would tell of it */
{
  u32 t = GetTickCount();
  for (; GetTickCount() - t < 3000; Sleep(5)) {
    if (v == SAID_CARPLAY && !build->kind->wiped && lent_to_car(word(is.screen + 0x1C))) return NOT_TAKEN_IN;      /* the camera or a call was quicker: take() goes on from there */
    u32 now = word(build->status);
    if (now == v) { LOG("[car] %u taken in after %u ms", v, GetTickCount() - t); return v; }
    if (build->kind->wiped && now != from) { LOG("[car] the menu said %u just before our %u", now, v); return now; }
  }
  LOGE("[car] %u is not taken in", v);
  return NOT_TAKEN_IN;
}

int car_takes(void)                                    /* the menu says that something else is on the screen; that is news, as CarPlay is noted as what it said last */
{
  if (!poke_word(build->status, SAID_CARPLAY) || !say(SAID_OTHER, 0)) return 0;
  u32 now = wait_status(SAID_OTHER, SAID_CARPLAY);
  if (now == SAID_OTHER && word(build->status) == SAID_OTHER) poke_word(build->status, said);      /* anything else is the menu's own word, and stays. Not taken in yet: it has to be news still when it is */
  if (now != SAID_OTHER && now != NOT_TAKEN_IN) build->kind->wiped(SAID_OTHER, now);
  return now == SAID_OTHER;
}

/* While the camera, a call or a dark screen has the screen that was ours, it is lent to the car. If the menu says "CarPlay" at the end, DiPO.exe asks
 * the phone, and when that answers, has the menu switch to its own CarPlay page, which ends this app. Nothing done after that word would be sure to
 * come before the answer. But DiPO.exe passes over a word that it has noted already. So "CarPlay" is noted while the screen is still lent: then only
 * another word gives the screen back, and of "CarPlay" there remains the mark at input + 0x38, which stays. Both can be read at any later time. */
static int ours_to_come;                               /* our own "CarPlay" is still on its way to DiPO.exe: the next mark is that one's */
static u32 lent_word, lent_over;                       /* what the menu said; since when it is over */
static int is_lent(void) { return lent_to_car(is.owner); }
static void lend(void)
{
  turn_to(LENT); lent_word = is.status; carplay_lent = 1; ours_to_come = 0;
  if (is.input) poke_word(is.input + 0x38, 0);         /* DiPO.exe does the same, but only after it has noted the word: until then the mark is an old one */
  LOG("[car] the screen is lent; \"CarPlay\" is noted meanwhile: %d", poke_word(build->status, SAID_CARPLAY));
}

/* As the screen is already noted as the phone's, DiPO.exe asks the phone but does not ask the menu to switch to its own CarPlay page,
 * which would end this one. Then its note of what the menu said is put back, so that the menu's next word counts as news. */
static int as_seen(void) { return word(build->status) != said || word(is.screen + 0x1C) != is.owner || unheard(said) ? SAY_NOT : SAY_DONE; }      /* what look() saw may be 40 ms old, and the camera's word would be lost */
static u8 it_asks;                                     /* 0: the phone has the screen already, and DiPO.exe only gets the touches ready with our word */
static int take_notes(void)                            /* see say(): all that DiPO.exe is to find when it comes to our word */
{
  if (as_seen() != SAY_DONE) return SAY_NOT;
  return poke_word(is.screen + 0x1C, OWNER_PHONE) && poke_word(build->ask_kind, 0) && poke(build->ask_not, &no, 1) && poke(build->ask, &it_asks, 1) ? SAY_DONE : SAY_FAILED;
}
static int take(u32 no_after, int back)                /* TAKE_... see car.allow */
{
  said = is.status;
  if (!is.screen) return TAKE_FAILED;
  u32 had = is.owner;
  int may = build->kind->allow ? build->kind->allow(no_after, back) : TAKE_DONE;
  if (may != TAKE_DONE && may != TAKE_HAS) return may;
  it_asks = may != TAKE_HAS;
  if (!it_asks) had = OWNER_PHONE;
  LOG(it_asks ? "[car] asking the phone for its screen; the menu said %u" : "[car] the phone has its screen already; the menu said %u", said);
  log_sync();
  int done = say(SAID_CARPLAY, take_notes);
  if (done != SAY_DONE) {
    if (done == SAY_FAILED) poke(build->ask, &no, 1);
    if (word(is.screen + 0x1C) == OWNER_PHONE) poke_word(is.screen + 0x1C, had);      /* allow() may have noted it, too */
    return done == SAY_NOT ? TAKE_AGAIN : TAKE_FAILED;
  }
  turn_to(OURS);
  return build->kind->taken(wait_status(SAID_CARPLAY, said));
}

static int taken_32(u32 in)
{
  if (in == SAID_CARPLAY) poke_word(build->status, said);
  /* The camera or a call may have come in between. Its word may be the one that was just written over, but who has the screen was noted before that. */
  is.status = word(build->status); is.owner = word(is.screen + 0x1C);
  if (is_lent()) {
    if (is.status == said || is.status == SAID_CARPLAY) is.status = is.owner == 2 ? SAID_CAMERA : SAID_OFF;
    LOG("[car] the car took the screen at the same moment");
    poke(build->ask, &no, 1);                          /* if DiPO.exe comes to our word only now, the phone must not be asked */
    lend();
    ours_to_come = in != SAID_CARPLAY && calls->data[1] == SAID_CARPLAY;     /* the car's word came before ours. The other way round, its word is the last one in the queue */
    return TAKE_DONE;
  }
  return in == SAID_CARPLAY ? TAKE_DONE : TAKE_FAILED;
}
static const car car_32 = { "IHU 3.2", &video_way, 1, 1, 0, told_32, 0, taken_32, 0, 0, 0 };

static int give_back(void)                             /* 1: the car has taken it */
{
  if (phase != OURS) return 0;
  turn_to(WAITING);
  is.status = word(build->status); is.owner = word(is.screen + 0x1C);
  LOG("[car] giving the screen back; the menu said %u, owner %u", is.status, is.owner);
  if (is.status != said) return 0;                     /* the menu has done it */
  poke(build->ask, &no, 1);                                   /* if it has not asked yet, it must not: the phone's answer would bring up the unit's own CarPlay */
  return is.owner >= build->phone && car_takes();
}

/* The menu said "CarPlay" at the end of the loan, which was passed over: the car takes the screen, and then the phone is asked as ever */
static int not_on_again(void) { return word(build->status) != SAID_CARPLAY || unheard(SAID_CARPLAY) ? SAY_NOT : SAY_DONE; }      /* the camera may be on once more, and our word would wipe that out */
static u32 not_before;                                 /* the menu has just said something else, which DiPO.exe is to note first; 0: no */
static int loan_ends(void)                             /* 0: DiPO.exe could not be told, or the menu has just said something else */
{
  int wipes = build->kind->wiped != 0;
  int done = say(SAID_OTHER, wipes ? not_on_again : 0);
  if (done == SAY_NOT) not_before = (GetTickCount() + NOTED_MS) | 1;
  if (done != SAY_DONE) return 0;
  u32 now = wait_status(SAID_OTHER, SAID_CARPLAY);
  if (wipes && now != SAID_OTHER && now != NOT_TAKEN_IN) build->kind->wiped(SAID_OTHER, now);
  return 1;
}

/* The iPhone's connection can end and come back while the camera or a call has the screen (seen in a car by mazzarin, Mjolnir 0.1.30). DiPO.exe notes the car as the owner then, though the camera is still there, and the
 * "CarPlay" at its end would bring up the car's own page, which ends this app. So a loan goes on until the menu says something else, with an iPhone or without: its last word is still in the queue's memory. */
static int menu_word(void) { return words_stay && calls && !calls->data[0] ? (int)calls->data[1] : -1; }      /* -1: not known */
static int without_phone;                              /* it was away during the loan: it may be too soon to ask it afterwards */
static int loan_stays(void)                            /* LENT, and the iPhone is away: lent_look() finds out when the loan is over. 0: it could not */
{
  if (ending || menu_word() < 0) return 0;
  if (!without_phone) LOG("[car] the iPhone is gone; the screen stays lent until the menu says something else");
  without_phone = 1;
  return 1;
}

/* LENT, after each look() */
static void lent_look(u32 now)
{
  int marked = is.input && word(is.input + 0x38) == 1, w = menu_word();
  if (marked && ours_to_come) { ours_to_come = marked = 0; poke_word(is.input + 0x38, 0); }
  if (is_lent() && is.status != SAID_CARPLAY) { lend(); return; }      /* a call during the camera, or the like */
  if (is.owner == OWNER_CAR && is.status == SAID_CARPLAY && !marked && w >= 0 && w <= SAID_CALL) {      /* another session has begun or ended */
    poke_word(is.screen + 0x1C, is.owner = build->phone - 1); is.status = lent_word;
    return;
  }
  if (not_before && (int)(now - not_before) >= 0) not_before = 0;
  static int ended;                                    /* at the last look, too: by now DiPO.exe has come to it */
  int ends = without_phone && !ours_to_come && w > SAID_CALL, over = marked || (ends && ended);      /* without an iPhone DiPO.exe leaves no mark, and one may have come since */
  ended = ends;
  if (is_lent() && (!over || not_before)) { is.status = lent_word; return; }
  turn_to(WAITING); carplay_lent = 2; lent_over = now;
  LOG("[car] no longer lent; the menu says %u, owner %u, \"CarPlay\" %d", is.status, is.owner, marked);
  if (is_lent()) { if (!loan_ends()) { turn_to(LENT); carplay_lent = 1; is.status = lent_word; return; } }      /* the menu's "CarPlay" still has to be passed over: at the next look */
  else if (is.status == SAID_CARPLAY && !marked) poke_word(build->status, SAID_OTHER);      /* our note came just after the menu's word */
  who_has();
}

/* the app ends meanwhile: DiPO.exe is to take in the menu's next word, or the one that it passed over */
static void lent_end(void)
{
  if (phase == LENT && word(build->status) == SAID_CARPLAY) {
    int marked = is.input && word(is.input + 0x38) == 1;
    poke_word(build->status, lent_word);
    if (marked) say(SAID_CARPLAY, 0);
  }
  carplay_lent = 0;
}

/* ---- the ring. A record is its length, the data, and zeros up to a multiple of 4; it goes on at the start of the data where it does not
 * fit. Each picture is two records: 8 bytes of time, then H.264. The writer moves `put` on after the length and after the data. */
#define RING 0x70800u
typedef struct { u32 magic, put, got, used, readers, stop; u8 data[RING]; } ring_map;      /* stop: the reader is to end, once it is empty */
static volatile ring_map *ring;
static HANDLE ring_lock, ring_event;
static u8 *picture;
static u32 at, seen, was_behind;                       /* where we are; `put` a round ago: what is before it has surely arrived in memory */
static u32 first_seen, got_before, got_moved;
static int begun, need_key, lost;
static struct { u32 pictures, bytes, keys, most, freed; } count;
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
static u32 came;                                       /* when the last picture did */
static h264_sps stream_is;

/* The unit's player is set up for 748 x 480 and its decoder fails with anything larger. So larger pictures are taken out before it sees them,
 * and it goes on waiting for its first one, as it does while nothing moves on the phone. Of the threads that wait for the ring's event only the
 * most urgent one is woken: this one. Two signals are not for it and are given back: "stop", for which the player is waited for, and pictures of
 * the unit's own size. read_ring() finds the pictures all the same, as it goes by `put` only. This runs from an iPhone's connection on, as the
 * unit's own CarPlay page may be the one that asks for the pictures. */
static struct { u32 hidden, slipped; } gate;

static volatile u32 begins_with;                       /* the size of a stream that has just begun, whichever page it is for: width << 16 | height. 0: seen to */
static int first_is_large(void)                        /* at `got`: 8 bytes of time with their length, a picture's length, its first unit's length, that unit */
{
  u8 b[64];
  h264_sps s;
  for (u32 i = 0; i < sizeof b; i++) b[i] = ring->data[(ring->got + 16 + i) % RING];
  u32 n = (u32)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
  if (!h264_read_sps(&s, b + 4, n < 60 ? n : 60)) return 0;
  begins_with = (u32)s.width << 16 | (u32)s.height;
  return s.width > (int)unit_size[0] || s.height > (int)unit_size[1];
}

static DWORD guard(void *unused)
{
  u32 left = 0;                                        /* where `got` was put last */
  (void)unused;
  touch_stack(2);
  for (;;) {
    if (player_gets == ALL) { Sleep(20); continue; }
    DWORD r = WaitForSingleObject(ring_event, 100);
    if (r && r != 258) { LOGE("[ring] its event cannot be waited for: %x", r); player_gets = ALL; continue; }
    if (!locked(ring_lock, 1000)) continue;
    if (ring->used) {
      if (player_gets == FIRST) player_gets = !ring->stop && first_is_large() ? NONE : ALL;
      if (player_gets == NONE && ring->got != left) gate.slipped++;
      if (player_gets == NONE && *(volatile u32 *)(ring->data + ring->got % RING) == 8) { ring->got = ring->put; ring->used = 0; gate.hidden++; }
    }
    left = ring->got;
    int others = ring->used || ring->stop;
    if (others) SetEvent(ring_event);
    ReleaseMutex(ring_lock);
    if (others) Sleep(10);                             /* so that it is the other one that waits now */
  }
  return 0;
}

static int open_ring(void)
{
  if (!ring) {
    volatile ring_map *r = shared(L"DIPOQUEUEMEM");
    if (!r) return 0;
    if (r->magic != 0x11435612) { LOGE("[ring] another form: %x", r->magic); return 0; }
    ring_lock = CreateMutexW(0, 0, L"DIPOQUEUELOCK"); ring_event = CreateEventW(0, 0, 0, L"DIPOQUEUEEVENT");
    if (!(picture = ihu_alloc(RING)) || !ring_lock || !ring_event) return 0;
    ring = r;
    if (thread_start("guard", guard, 0, 0, 100)) guarded = &r->used;
  }
  at = seen = ring->put; was_behind = 0;
  got_before = ring->got; got_moved = GetTickCount();
  begun = 0; first_seen = 0; need_key = 1; lost = 0;
  LOG("[ring] open: put %u, got %u, used %u, %u open it", ring->put, ring->got, ring->used, ring->readers);
  return 1;
}

/* what is done for each picture or in each round is given its way by run() */
#define IN_RUN static inline __attribute__((always_inline))
IN_RUN void show_picture(const picture_way *way, u32 n, u32 now)
{
  static int odd;
  h264_info i;
  h264_take(&i, picture, n);
  if (!i.starts || i.bad) { if (odd++ < 5) { char h[80]; LOGE("[ring] %u bytes that are no H.264: %s", n, hex_text(h, sizeof h, picture, n, 16)); } return; }
  count.pictures++; count.bytes += n; came = now;
  if (way->under) { trace_size(n); trace(PATH_CAME); }
  if (n > count.most) count.most = n;
  if (way->under && is.status <= SAID_CALL) return;    /* nothing is opened beside the camera there: it has the same video surface. Nor shown during a call, when an iPhone can take the screen by itself */
  if (i.sps) {
    h264_sps s;
    char h[200];
    LOG("[ring] settings in %u bytes, units %x: %s", n, i.types, hex_text(h, sizeof h, i.sps, i.sps_bytes, 40));
    if (!h264_read_sps(&s, i.sps, i.sps_bytes)) { LOGE("[ring] bad stream settings"); return; }
    if (!way->under) map_middle(s.width, s.height);    /* a 3.2 adapter can echo the map here, wider than FULL_W */
    if (s.width > FULL_W || s.height > FULL_H) { LOGE("[ring] a picture of %dx%d cannot be shown", s.width, s.height); return; }
    if (s.width != stream_is.width || s.height != stream_is.height || !carplay_w) {
      stream_is = s;
      LOG("[ring] the phone sends %dx%d, profile %d, level %d", s.width, s.height, s.profile, s.level);
      way->start((s.width + way->block) & ~way->block, (s.height + way->block) & ~way->block, 0, 0, s.width, s.height);
      carplay_x = FULL_X + (FULL_W - s.width) / 2; carplay_y = FULL_Y + (FULL_H - s.height) / 2; carplay_h = s.height; carplay_w = s.width;
    }
    need_key = 0;
  }
  if (i.types & 1 << 5) { count.keys++; keys_all++; }
  if (need_key) return;                                /* nothing to begin with yet */
  way->push(picture, n, now, i.body == ~0u);          /* settings alone go in front of the next picture */
}

/* How long the unit's player has to have left the ring alone before it is emptied. Once is enough to know it, or if it has been ended by us: a moving
 * map fills the ring within a second on a 3.0 (96 % were seen), so there it is way->again_ms from then on. */
enum { IDLE_MS = 1000 };
IN_RUN void read_ring(const picture_way *way, u32 now)
{
  u32 end = seen, behind = (ring->put - at + RING) % RING;
  seen = ring->put;
  __sync_synchronize();
  if (behind < was_behind) { LOGE("[ring] overtaken by the writer"); at = seen; was_behind = 0; lost = 1; return; }
  if (ring->got != got_before || !ring->used) { got_before = ring->got; got_moved = now; if (first_seen) begun = 1; }
  if (!begun) {                                        /* the unit's player goes first: it gets its decoder before we ask for one */
    was_behind = behind;
    if (behind && !first_seen) { first_seen = now; got_moved = now; LOG("[ring] something comes"); }
    /* on a 3.0 that player is ended for our picture anyway, and at 60 a second the ring is full before the two seconds are over */
    if (!first_seen || (now - first_seen < 2000 && !(way->under && ring->used > RING / 4 * 3))) return;
    LOG("[ring] the unit's player has taken nothing for %u ms", now - first_seen);
    begun = 1;
  }
  while (way->room() > 1) {
    if (at == RING && end != RING) at = 0;
    if (at == end || at + 4 == end) break;             /* nothing, or only its length */
    u32 n = *(volatile u32 *)(ring->data + at), from = at + 4, part = RING - from;
    if (!n || n > RING - 8) { LOGE("[ring] a length of %x at %u", n, at); at = seen; lost = 1; break; }
    if (n < part) part = n;
    copy_fast(picture, (const void *)(ring->data + from), part);
    copy_fast(picture + part, (const void *)ring->data, n - part);
    u32 next = part < n ? ((n + 3) & ~3u) - part : from + ((n + 3) & ~3u);
    if ((ring->put - at + RING) % RING < behind) { LOGE("[ring] overtaken by the writer while reading"); at = ring->put; lost = 1; break; }
    behind = (ring->put - next + RING) % RING;
    at = next;
    if (n != 8) { show_picture(way, n, now); if (way->under) picture_left = 0; } else if (way->under) { trace_stamp(picture); picture_left = time_left(picture); }
  }
  was_behind = (ring->put - at + RING) % RING;
  if (ring->used > RING / 2 && now - got_moved > (way->under && (count.freed || way->alone()) ? way->again_ms : IDLE_MS) && was_behind < RING / 4 && locked(ring_lock, 20)) {
    ring->got = ring->put; ring->used = 0;             /* the unit's player does not read: the writer would wait for it, half a second for each picture */
    SetEvent(ring_event);
    ReleaseMutex(ring_lock);
    if (!count.freed++) LOG("[ring] the unit's player does not read any more: the ring is emptied for it");
    got_moved = now;
  }
}

static u32 free_memory(void)                           /* in MB, of the whole unit */
{
  static void (*status)(u32 *);
  u32 m[8] = { sizeof m };
  if (!status) status = dll_function(dll_load("coredll.dll"), "GlobalMemoryStatus");
  if (status) status(m);
  return m[3] >> 20;
}

/* ---- the full size is set as soon as the unit has started the app, as the iPhone connects at about the same time. data\\full-try is there for
 * the first minute of that: if a start finds it, the last one ended badly, and this one leaves the size alone. ---- */
enum { SETTLE_MS = 60000 };
static u32 trying;                                     /* since when; 0: not */
static const wchar_t *kept(wchar_t *w, const wchar_t *name) { wsprintfW(w, L"%s%s", core->data, name); return w; }      /* from several threads: the room is the caller's */
static int there(const wchar_t *name) { wchar_t w[300]; return GetFileAttributesW(kept(w, name)) != 0xFFFFFFFFu; }
static void no_mark(const wchar_t *name) { wchar_t w[300]; DeleteFileW(kept(w, name)); }
static int leave_mark(const wchar_t *name)
{
  wchar_t w[300];
  HANDLE h = CreateFileW(kept(w, name), GENERIC_WRITE, 0, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
  if (h == INVALID_HANDLE_VALUE) { LOGE("[car] %S cannot be written, error %u", name, GetLastError()); return 0; }
  CloseHandle(h);
  return 1;
}
int has_mark(const wchar_t *name) { return there(name); }
u32 noted(const wchar_t *name, u32 v)
{
  wchar_t w[300];
  DWORD n = 0;
  HANDLE h = CreateFileW(kept(w, name), v ? GENERIC_WRITE : GENERIC_READ, 0, 0, v ? CREATE_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, 0);
  if (h == INVALID_HANDLE_VALUE) return 0;
  int ok = v ? WriteFile(h, &v, 4, &n, 0) : ReadFile(h, &v, 4, &n, 0);
  CloseHandle(h);
  return ok && n == 4 ? v : 0;
}
void keep_mark(const wchar_t *name, int on) { if (on) leave_mark(name); else no_mark(name); }

/* the map for the driver display: whether it was on, and whether the unit went down with it (map.c) */
void map_mark(int rate) { keep_mark(L"dim-30", rate == 30); keep_mark(L"dim-60", rate == 60); }
void map_trying(int on) { if (on) leave_mark(L"map-try"); else { no_mark(L"map-try"); no_mark(L"map-try-2"); } }
void map_asking(int on) { static int is; if (is != on) keep_mark(L"key-try", is = on); }
static void map_remembered(void)
{
  if (there(L"key-try")) { LOGE("[map] the last start ended while the iPhone was asked for a whole picture of the map: not asked any more"); no_mark(L"key-try"); leave_mark(L"key-bad"); }
  int rate = there(L"dim-60") ? 60 : there(L"dim-30") ? 30 : 0;
  dim_chip = there(L"map-chip");                       /* up to 0.3.0 the page had a choice, in dim-chip: not read any more */
  if (there(L"soft-try")) { LOGE("[map] the last start ended while the processor's decoder began: the unit's own is used"); no_mark(L"soft-try"); dim_chip = 1; leave_mark(L"map-chip"); }
  if (!rate) return;
  if (there(L"map-try-2") && there(L"map-try")) { LOGE("[map] twice the unit went down while the iPhone connected: it is left off"); map_trying(0); map_mark(0); dim_state = DIM_GIVEN_UP; return; }
  if (there(L"map-try")) { LOG("[map] the unit went down while the iPhone connected"); leave_mark(L"map-try-2"); no_mark(L"map-try"); }
  LOG("[map] it was on, %d a second", rate);
  map_was_on(rate);
}

static int theirs;                                     /* the car's own page was the last one to show CarPlay, see whose_page(). 2: and our size is to come again after it */
static void first_size(void)
{
  if (there(L"theirs")) { LOG("[car] the car's own CarPlay was used last: the full size waits until this app is on the screen"); theirs = 2; return; }
  if (there(L"full-try")) { LOG("[car] the last start ended within a minute, so the size is left alone this time"); no_mark(L"full-try"); return; }
  if (!leave_mark(L"full-try")) return;
  trying = GetTickCount() | 1;                         /* perhaps one ahead of the clock */
  new_size = 1;
}

/* ---- the place of a picture that lies under the window, which has to be known before the first picture can come: from the page's thread, when the app's
 * place changes, and from ours, when the picture's does ---- */
static lock placing;
static void place_under(void)
{
  static int x, y, w, h;
  if (!its_way->under) return;
  lock_in(&placing);
  int to_w = full == PLACE_FULL && carplay_live > 0 && !ending ? carplay_w : 0, to_h = to_w ? carplay_h : 0, to_x = to_w ? carplay_x : 0, to_y = to_w ? carplay_y : 0;
  if (to_x != x || to_y != y || to_w != w || to_h != h) its_way->place(x = to_x, y = to_y, w = to_w, h = to_h);
  lock_out(&placing);
}

/* ---- the thread that does all this ---- */
/* 1: this page is gone, and "CarPlay" was the menu's last word before the phone was asked and is it still. So the car's own CarPlay page may be what
 * comes now, and DiPO.exe would pass over the menu's "CarPlay" for it: if the car took the screen here, that page would stay black. Only with a picture
 * that it can show. Not on a 3.0: our picture has ended the unit's own player there, and DiPO.exe loads that only before a stream's first picture (see
 * graph30.c). The phone's stream would go on without that player, so the page would stay black all the same, and the ring would fill up. NOT seen in a
 * car, only in the emulator with a stand-in that was changed to do that: the one in the tests lets the player live on */
static int for_its_page(void)
{
  int small = stream_is.height > 0 && stream_is.width <= (int)unit_size[0] && stream_is.height <= (int)unit_size[1];
  return !its_way->under && phase == OURS && said == SAID_CARPLAY && small && (full != PLACE_FULL || ending) && word(build->status) == SAID_CARPLAY;
}
/* 1: the phone keeps the screen, though nobody shows its picture any more. An adapter for CarPlay without a cable takes the screen again by itself, 0.52 and 0.55 s after this app had given it
 * back (in a car, both times that it was closed on the home screen). For DiPO.exe that is news: the menu switched to the car's own CarPlay page, and this app was ended. If nobody takes the
 * screen from the adapter, there is no news. The guard keeps large pictures from the unit's player as before, and small ones that player reads along, so the car's own page has them when it is opened */
static int keeps_it(void)
{
  return !its_way->under && phase == OURS && adapter > 0 && is.session == 4 && (said == SAID_MEDIA || said == SAID_OTHER) && word(build->status) == said && word(is.screen + 0x1C) == OWNER_PHONE;
}
static void hush(u32 now);
static __attribute__((noinline)) void end_live(int how)
{
  LOG("[car] end (%d): %u pictures, %u key pictures, %u kB, the largest %u bytes, emptied %u times; decoded %u, drawn %u", how, count.pictures, count.keys, count.bytes >> 10, count.most, count.freed, video_pictures, its_way->shown());
  if (gate.hidden) LOG("[ring] the unit's player: %u pictures kept from it, %u times it was faster", gate.hidden, gate.slipped);
  gate.hidden = gate.slipped = 0;
  lent_end();
  if (for_its_page()) LOG("[car] the menu says \"CarPlay\" as before: the phone keeps the screen, for the car's own page");
  else if (keeps_it()) LOG("[car] an adapter, which would take the screen again by itself: it keeps it");
  else if (give_back()) hush(GetTickCount());
  without_phone = 0;
  if (area_was[2]) place_touches(area_was);
  if (its_way->under) { carplay_w = 0; place_under(); }  /* before the filters go: an opening one would still put the picture up */
  its_way->stop();
  carplay_w = 0; memset(&stream_is, 0, sizeof stream_is); memset(&count, 0, sizeof count);
  turn_to(IDLE);
  carplay_live = how;
}

/* how many pictures a second come, are decoded and are drawn, every five seconds: whether the decoder and the screen keep up */
IN_RUN void speed(const picture_way *way, u32 now)
{
  static u32 from, came_then, decoded_then, drawn_then;
  static int least;
  int room = way->room();
  u32 t = now - from;
  if (!from || t > 8000 || count.pictures < came_then) { from = now | 1; came_then = count.pictures; decoded_then = video_pictures; drawn_then = way->shown(); least = room; return; }
  if (room < least) least = room;
  if (t < 5000) return;
  LOG("[speed] a second: %u came, %u decoded, %u drawn; the decoder's queue had at least %d places free", (count.pictures - came_then) * 1000 / t, (video_pictures - decoded_then) * 1000 / t, (way->shown() - drawn_then) * 1000 / t, least);
  dim_watch((count.pictures - came_then) * 1000 / t, ((way->under ? count.pictures : video_pictures) - (way->under ? came_then : decoded_then)) * 1000 / t, (way->shown() - drawn_then) * 1000 / t);
  from = now | 1; came_then = count.pictures; decoded_then = video_pictures; drawn_then = way->shown(); least = room;
}

/* OURS and LENT: whether DiPO.exe has noted another word of the menu's; it does so after it has done what belongs to it. The menu's call goes through
 * memory that is open here too: only after a call is there anything to read in DiPO.exe */
static int menu_news(u32 now)
{
  static u32 last_call, called;
  if (calls && calls->data[1] != last_call) { last_call = calls->data[1]; called = now | 1; }
  if (!called) return 0;
  if ((int)(now - called) > 100) called = 0;
  return word(build->status) != (phase == OURS ? said : SAID_CARPLAY);
}

enum { RETURNS = 2 };                                  /* so often in a row ANSWER_BACK is waited for */
enum { SILENT_MS = 3000, OPENING_MOST_MS = 30000 };    /* pictures come and none is decoded (the first one: way->first_ms); one that is opening is waited for */
/* ---- one that does not wait to be asked ----
 * An iPhone's first word after it has connected is that the car has the screen, and then it waits to be asked. An adapter in its place, for CarPlay without
 * a cable, takes the screen by itself: in a car no later than a quarter of a second after it had connected. DiPO.exe has the menu switch to its own CarPlay page
 * at that word, and 0.6 seconds later this app was ended. So while one connects and this page is on the screen, the screen is noted as the phone's already, as
 * take() does it, and that word is no news. An iPhone's first word takes the note back. It is put there again until the phone is asked, as an adapter may say the
 * same before it takes the screen. Which of the two it is, the stream tells: it runs only while the phone has the screen. */
static u32 noted_at, left_at;                          /* since when; 0: it is not. left_at: when it was taken back though one was connected */
static u32 shown;                                      /* since when it sends a picture that the page has not asked for yet */
static int said_so, over;                              /* over: the page has not asked for this one's picture */
static u32 again_at;                                   /* since when it has let go of the screen, see note_again() */
static int over_then;                                  /* and the stream that it had before has ended */
static int took;                                       /* its stream ran then already */
static int quiet;                                      /* nobody waits for its picture, see hush() */
static int has_it(void) { return noted_at && !quiet && is.session == 4 && is.stream && (!again_at || over_then); }      /* it has not waited */
static void say_again(void)                            /* the car's own page is opened. DiPO.exe has not asked the phone for it, as that had the screen by our note */
{
  u32 owner = word(is.screen + 0x1C);                  /* the car's: the phone's first word has taken the note back since. Lent: the menu's next word is still to come */
  if (is.stream || (owner != OWNER_PHONE && owner != OWNER_CAR)) return;
  LOG("[car] the car's own CarPlay is opened meanwhile: its word is said once more, for the phone to be asked");
  if (poke_word(is.screen + 0x1C, OWNER_CAR) && poke_word(build->status, SAID_OTHER)) say(SAID_CARPLAY, 0);
}
static void unshown(void)                              /* it has taken the screen by itself, and this app does not show it */
{
  LOG("[car] it has taken the screen by itself, and nobody here shows it: an adapter, which keeps it");
  adapter = 1; noted_at = again_at = left_at = shown = quiet = 0;
}
static void not_shown(void)                            /* the app ends, and it may be about to take the screen under our note */
{
  left_at = 0; said = is.status;
  if (poke_word(is.screen + 0x1C, OWNER_PHONE)) car_takes();
}
enum { AFTER_MS = 3000 };                              /* so long after_it() looks on */
enum { LEFT, ASKED, ENDS };                            /* this page is not on the screen any more; the phone is asked now, which notes the same; the app ends */
static void note_ends(int why)
{
  int hushed = quiet;
  if (!noted_at) return;
  noted_at = again_at = quiet = 0;
  if (!is.screen) return;
  took = is.session == 4 && is.stream;
  if (!took && word(is.screen + 0x1C) == OWNER_PHONE) poke_word(is.screen + 0x1C, is.owner = OWNER_CAR);      /* first of all: what the menu or the phone says from now on is news again */
  if (why == ASKED) return;
  if (word(build->status) == SAID_CARPLAY) say_again();      /* perhaps since the last look only */
  else if (is.session == 4 && why == ENDS) { if (!took && !hushed) not_shown(); }
  else if (is.session == 4) left_at = (GetTickCount() - (hushed ? AFTER_MS - 500 : 0)) | 1;      /* nobody has shown it for a while then */
}
/* What takes the place of this page may be the car's own CarPlay page. The menu's word for that comes a moment later. And an adapter may have taken the screen just before this page went, though its
 * stream begins only now: then the note was true, and is put there again */
static void after_it(u32 now)
{
  int t = (int)(now - left_at);
  u32 owner = is.screen ? word(is.screen + 0x1C) : OWNER_CAR;
  if (is.status == SAID_CARPLAY) { left_at = 0; if (is.screen && owner == OWNER_CAR) say_again(); }      /* it had come just before the note was taken back */
  else if (is.session != 4 || !is.screen || t > AFTER_MS || (is.status != SAID_MEDIA && is.status != SAID_OTHER)) left_at = 0;
  else if (took || owner != OWNER_CAR) left_at = 0;    /* its word came after that, and DiPO.exe has the menu open its own page, as without this app */
  else if (is.stream && poke_word(is.screen + 0x1C, OWNER_PHONE)) unshown();
}
/* At first such an adapter shows a picture of its own. Once its iPhone has come, 2 to 4 seconds later in a car, it lets go of the screen and takes it again within half a
 * second, for the iPhone's picture (six times of six). That word too has the menu open its own page. So when it lets go, the screen is noted as the phone's at once, until its next
 * stream comes. An iPhone lets go when the user leaves CarPlay by the car's symbol there. Then nobody comes, and this page has its button after a moment. One that was connected
 * before this app came may be either */
enum { AGAIN_MS = 5000, PERHAPS_MS = 1200 };           /* its next stream has begun within a second, each time */
static int lets_go(void) { return adapter >= 0 && is.owner == OWNER_CAR && is.session == 4 && (said == SAID_MEDIA || said == SAID_OTHER); }
static void note_again(u32 now)
{
  LOG("[car] it has let go of the screen: that stays noted as the phone's, as it may take it again by itself");
  turn_to(WAITING);                                    /* so nothing is given back */
  poke_word(is.screen + 0x1C, OWNER_PHONE);
  end_live(LIVE_ASKED);
  open_ring();                                         /* the next stream begins with the only whole picture */
  noted_at = again_at = now | 1; left_at = shown = quiet = 0; over_then = !is.stream;
}
/* The car has just taken the screen, or gets it now, and nobody here wants the phone's picture. An adapter takes it again all the same, see keeps_it(), and one that was connected before this app
 * came may be an adapter. So the screen is noted as the phone's for a moment. If a stream begins by itself in that time it is an adapter's, and it keeps the screen */
static u32 quiet_word;                                 /* what the menu said then: each new word begins that moment anew, as the car takes the screen again with it */
static void hush(u32 now)
{
  if (its_way->under || ending || theirs || adapter < 0 || !is.screen || is.session != 4 || (is.status != SAID_MEDIA && is.status != SAID_OTHER)) return;
  if (!quiet) LOG("[car] an adapter may take the screen again by itself: that would be no news for a moment");
  noted_at = again_at = now | 1; quiet = 1; quiet_word = is.status; left_at = shown = 0; over_then = !is.stream;
}
static __attribute__((noinline)) void note_early(u32 now)      /* in each round until the phone is asked */
{
  if (!noted_at && !left_at && !car_has && (is.session < 3 || !full)) { over = 0; return; }      /* nearly always */
  if (again_at && !is.stream) over_then = 1;
  if (quiet && is.status != quiet_word) hush(now);
  if (again_at && (is.session != 4 || (int)(now - again_at) >= (adapter ? AGAIN_MS : PERHAPS_MS))) {
    if (!quiet) { LOG("[car] it has not taken the screen again"); wanted = 0; }      /* as after any phone that gives it back */
    note_ends(LEFT);
    return;
  }
  if (!noted_at && car_has) { if ((int)(now - car_has) < PERHAPS_MS && !(wants && full)) hush(now); car_has = 0; }
  int connects = is.session == 3 || (is.session == 4 && (again_at || (connected && (int)(now - connected) < 5000))), other = is.status == SAID_MEDIA || is.status == SAID_OTHER;
  if (!noted_at) {
    if (left_at) after_it(now);
    if (!connects) over = 0;
    if (!connects || over || !other || is.stream || !wants || !full || !is.screen || word(is.screen + 0x1C) != OWNER_CAR) return;
    LOG("[car] one connects while this app is on the screen: that is noted as the phone's, as it may take it by itself");
    open_ring();                                       /* its stream begins with the only whole picture */
    noted_at = now | 1; left_at = shown = 0; said_so = 0;
  }
  if (is.status == SAID_CARPLAY) { note_ends(LEFT); return; }
  if (is.stream && is.session == 4 && (!again_at || over_then)) {      /* run() goes on from here as soon as the page asks, which it does by itself */
    if (!shown) shown = now | 1;
    if (quiet || !full || (int)(now - shown) > 3000) { over = full; unshown(); }
    return;
  }
  if (!quiet && adapter > 0 && (!wants || !full)) hush(now);      /* this page has gone meanwhile */
  if (!connects || !other || (!quiet && (!wants || !full))) { note_ends(LEFT); return; }
  if (word(is.screen + 0x1C) != OWNER_CAR) return;
  if (is.session == 4 && connected && !said_so++) LOG("[car] its word is that the car has the screen, %u ms after it had connected", now - connected);
  poke_word(is.screen + 0x1C, OWNER_PHONE);
}

/* Between being asked and taking the screen an iPhone may say once more that the car has it: seen once in a car, within 44 ms after it was asked, where a route had just gone on. That takes back
 * the note of take(): then its taking the screen is news, the menu switches to the car's own CarPlay page, and this app is ended. So the note is put there again until its stream runs, in each
 * round of 4 ms. If it is the car itself that takes the screen, the menu has just said something else. One that takes the screen by itself: see note_again() */
static __attribute__((noinline)) void note_on(u32 asked, u32 now)
{
  enum { ANSWER_MS = 2000 };                           /* its stream has begun within half a second, each time */
  static u32 told;
  if (is.stream || adapter > 0 || (int)(now - asked) > ANSWER_MS || word(is.screen + 0x1C) != OWNER_CAR || word(build->status) != said || menu_says_else(said)) return;
  if (told != asked) { told = asked; LOG("[car] once more its word is that the car has the screen, %u ms after it was asked: that stays noted as the phone's", now - asked); }
  poke_word(is.screen + 0x1C, OWNER_PHONE);
}

/* When the camera or a call is over, or the stream has to begin anew, the phone is asked half a second after the car has taken the screen. An adapter may take it again by itself just before
 * that. So it is noted as the phone's all the time, and if the next stream begins without the phone having been asked, run() goes on with that one */
static __attribute__((noinline)) void note_wait(u32 now)      /* WAITING, in each round */
{
  if (again_at && !over_then && !is.stream) over_then = need_key = 1;      /* the next stream begins with a whole picture */
  if (adapter < 0 || is.session != 4 || !is.screen || is_lent()) { noted_at = again_at = 0; return; }
  if (is.status != SAID_MEDIA && is.status != SAID_OTHER) { note_ends(LEFT); return; }
  if (!noted_at) { noted_at = again_at = now | 1; quiet = left_at = shown = 0; over_then = !is.stream; if (over_then) need_key = 1; }
  if (word(is.screen + 0x1C) == OWNER_CAR && word(build->status) == is.status && !menu_says_else(is.status)) poke_word(is.screen + 0x1C, OWNER_PHONE);
}

static __attribute__((noinline)) void put_back(void)   /* the app ends: the unit gets its own size. noinline: it is rare */
{
  int size = carplay_size, late = build->kind->told_late;
  if ((!size && !late) || !look()) return;
  if (build->kind->again) build->kind->again->closing();
  if (late ? told_ours() : is.told != 0) set_told(0);  /* the next one is told so even if none is there now */
  if (size && is.settings) set_settings(0);
  log_sync();
}

/* A message of the car's takes full view away too: the one that comes as something is plugged in has put this app on the home screen eight times of eight (in a car with an IHU 3.2), and
 * CarPlay then came up in the small tile. So the page is told of it as of a loan, and goes back to full view by itself. The app's place changed while the message was there, each time */
static void message(u32 now)                           /* after each look */
{
  static int seen;
  if (carplay_lent == 2 && now - lent_over > 3000) carplay_lent = 0;
  if (phase == LENT) { seen = 0; return; }
  if (is.status == SAID_POPUP) { if (full == PLACE_FULL) seen = carplay_lent = 1; return; }
  if (!seen || is.status == SAID_CAMERA || is.status == SAID_CALL || is.status == SAID_OFF) return;      /* the next one has the screen already: it is not over yet */
  seen = 0; carplay_lent = is.status == SAID_CARPLAY ? 0 : 2;      /* the car's own CarPlay page was opened: that stays */
  lent_over = now - 2000;                              /* a second is enough for this. Home, pressed within it, would lead back here too */
}

/* The car's own CarPlay page cannot show our size, and this app may go on running behind it. Every iPhone that connected then was told ours, so that page stayed
 * dead however often the iPhone was unplugged. So the unit gets its own size back as soon as that page is opened, as at the app's end, and ours comes again when
 * this app is opened or in full view: an iPhone gets the size of the page that was used last. data\\theirs keeps that for the app's next start. The tile counts
 * only as it comes, since the app's page then waits for an iPhone and shows it by itself. After that it may stay open behind the other page.
 * An iPhone that connects while this app is closed comes up on the car's own page, by itself. So once this app has had one and it is unplugged, the page that is open counts: closed, the next one gets
 * the unit's size too. Not before the first one, which may come late after the car's start, and not while the camera or a call covers this app. That is not kept for the next start. */
static __attribute__((noinline)) void whose_page(u32 now)      /* after each look */
{
  enum { LEAVES_MS = 1000, CLOSED_MS = 1000 };         /* when full view is left, the menu's word for what comes instead may be a little late */
  static int counts, was_here, seen;                   /* counts: a "CarPlay" that was there when the app started is out of date. seen: the menu says it, and this app is not in full view */
  static int old;                                      /* the tile, or full view before it, has counted already */
  static int had, kept;                                /* an iPhone was there while this app was open; data\\theirs is */
  static u32 since, wait, closed;                      /* closed: since when this app is, with no iPhone there */
  int here = full == PLACE_FULL, opened = full == PLACE_TILE && !old && is.status != SAID_CARPLAY;
  old = here || opened || (old && full);
  if (here || is.status != SAID_CARPLAY) counts = 1;
  if (here || is.status != SAID_CARPLAY || phase == LENT) seen = 0;      /* while the screen is lent that is our own note */
  else if (counts && !seen) { seen = 1; since = now; wait = was_here ? LEAVES_MS : 0; }
  was_here = here;
  if (full && is.session == 4) had = 1;
  if (full || !had || is.session > 1 || (is.status != SAID_MEDIA && is.status != SAID_OTHER)) closed = 0; else if (!closed) closed = now | 1;
  int page = seen && now - since >= wait, none = closed && (int)(now - closed) >= CLOSED_MS;
  if (theirs && (here || opened)) {
    LOG("[car] this app is %s again after the car's own CarPlay", here ? "in full view" : "opened");
    if (theirs == 2) new_size = 1;
    theirs = kept = 0;
    no_mark(L"theirs");
  } else if (!theirs && (page || none)) {
    LOG("[car] %s: iPhones get the size for that", page ? "the car's own CarPlay has been opened" : "this app is closed and the iPhone unplugged, so the next one comes up on the car's own CarPlay page");
    theirs = carplay_size || new_size > 0 ? 2 : 1;
    new_size = 0;
    put_back();
    trying = 0; no_mark(L"full-try");                  /* our size is not there any more, so nothing can go down with it */
  }
  if (page && !kept) kept = leave_mark(L"theirs") | 1;
}

/* 1: DiPO.exe has been found, and is one that is known */
static int find(u32 now)
{
  static u32 searched;
  static int may;                                      /* the page may come after us */
  int retry = may != may_under;
  if (!retry && searched && now - searched < 2000) return 0;
  may = may_under;
  searched = now | 1;
  if ((carplay_link < 0 && carplay_link != LINK_RIVAL && !retry) || !(dipo_id = programs())) return 0;
  if (rival || !alone()) { if (carplay_link != LINK_RIVAL) LOG("[car] another app shows CarPlay in this way already: nothing is changed"); carplay_link = LINK_RIVAL; return 0; }
  dipo = open_process(0, 0, dipo_id);
  if (!dipo) dipo = open_process(0x1F0FFF, 0, dipo_id);
  LOG("[car] DiPO.exe is process %x, handle %x, error %u", dipo_id, (u32)dipo, dipo ? 0 : GetLastError());
  carplay_link = dipo ? known() : LINK_CLOSED;
  if (carplay_link > 0 && build->kind->again) { our_word = NO_WORD; build->kind->again->found(); }      /* 0 would be the camera, which can come before we have said anything */
  return carplay_link > 0;
}

static void settle(u32 now) { if (ending || (int)(now - trying) > SETTLE_MS) { trying = 0; no_mark(L"full-try"); } }

/* All that is done while DiPO.exe is there, every 4 ms. 1: the app ends; 0: DiPO.exe has ended.
 * It is in the program twice, from this one source: worker() gives each its `way` as a constant, so the compiler leaves out of the one for a 3.2 all
 * that asks for way->under, and calls the decoder directly: a round costs a 3.2 no more than without a 3.0. */
IN_RUN int run(const picture_way *way, u32 looked)
{
  u32 no_after = 0, listed = 0, changed = 0, since = 0, tries = 0, decoded = 0, decoded_at = 0, given = 0, reported = 0;
  static u32 connecting;                               /* since when the iPhone that is still connecting is waited for; 0: none is */
  static int back, returned;                           /* the last answer was ANSWER_BACK; so often in a row */
  static u32 asked_at;                                 /* static: rarely needed, and the loop is short of registers */
  const rejoin_way *again = way->under ? build->kind->again : 0;
  /* Idle: there is no ring to drain. Keep the 4 ms watch while a phone connects
   * or might reclaim the screen. Even an unseen map needs a look every 8 ms. */
  for (;; Sleep(!way->under && phase == IDLE && !noted_at && !left_at && (is.session < 2 || (adapter <= 0 && !full && is.session == 4)) ? 8 : 4)) {
    u32 now = GetTickCount();
    if (trying) settle(now);
    if (ending) return 1;
    if (now - listed > 2000) { listed = now; programs(); }
    if (!way->under && is.session == 2 && word(build->session) != 2) looked = now - 1000;      /* it connects: note_early() has to be there before its first word */
    int go = full && wanted && (full == PLACE_FULL || !way->under), once_more = 0;
    if (way->under) trace_watch(now, 0);
    if (phase && way->under) { way->round(0); place_under(); }
    int news = phase >= OURS && menu_news(now);
    if (again && phase == OURS && decoded_at == since && is.owner == OWNER_PHONE && word(is.screen + 0x1C) == OWNER_CAR) news = 1;      /* asked, and it says no: what follows on that is soon */
    /* A popup can outlast the active picture. Notice its end promptly even in IDLE so the page can return to full view. */
    if (news || now - looked >= (phase || noted_at || left_at || adapter > 0 || carplay_lent == 1 ? 40u : 250u)) {
      looked = now;
      if (way->under) way->round(1);
      if (!look()) {
        LOGE("[car] DiPO.exe has ended");
        map_gone(); pinch_gone(); into_gone();
        calls = 0; area_was[2] = 0; player_gets = ALL; begins_with = 0; carplay_link = LINK_NONE; carplay_size = 0;      /* its handle stays open: the other thread may be using it */
        noted_at = again_at = left_at = quiet = adapter = 0;
        if (phase >= WAITING) { turn_to(WAITING); end_live(LIVE_NO); }      /* there is nobody to give it back to */
        return 0;
      }
      whose_page(now);
      if (again) once_more = again->due() == DUE_NOW;             /* the connected iPhone has the small size, and can connect once more */
      message(now);
    }
    map_beat(now, (int)is.session);
    if (!way->under && begins_with) { u32 size = begins_with; begins_with = 0; map_middle((int)(size >> 16), (int)(size & 0xFFFF)); }      /* the car's own page may show it, and this app be closed */
    if (pinch_wakes) pinch_beat(now, (int)is.session);
    static int opened;
    if (!opened && carplay_link == LINK_PHONE) { opened = 1; open_ring(); }
    /* the camera was there before the iPhone */
    if (phase < WAITING && looked == now && go && carplay_link == LINK_PHONE && is_lent() && is.status <= SAID_CALL) { without_phone = 1; lend(); carplay_live = LIVE_ASKED; }
    if (!way->under && phase < OURS) { if (phase < WAITING) note_early(now); else note_wait(now); go = go && wanted; }
    if (phase < WAITING) {
      if (!go) { connecting = 0; if (phase) turn_to(IDLE); if (carplay_live > 0) carplay_live = LIVE_NO; continue; }
      /* An iPhone that is still connecting (3) is not asked yet: its connection then takes the screen anew, and DiPO.exe has the menu switch to its
       * own CarPlay page, which ends this app (seen once in a car). The same after it has connected (4), three of eight times in cars, until its first
       * word has come: see await_word. That it was asked a second after connecting has always been well in cars, so it is not asked before that either.
       * After 5 seconds it is asked all the same. */
      if (carplay_link != LINK_PHONE) { if (phase) turn_to(IDLE); connecting = 0; if (carplay_live > 0) carplay_live = LIVE_NO; continue; }
    }
    if (!way->under && phase < OURS && go && carplay_link == LINK_PHONE && has_it()) {
      /* DiPO.exe is told that CarPlay is on the screen, as the menu does it after its own page has come. Its thread for touches begins with the first such
       * word, and only after that a popup of the car leaves the phone its screen. The phone is asked for nothing, as the screen is noted as its own */
      said = is.status;
      int told = say(SAID_CARPLAY, as_seen);
      if (told == SAY_NOT) continue;                 /* the menu says something at this moment. note_early() knows how long that may go on */
      LOG("[car] it has taken the screen by itself, no more than %u ms after it had %s: that is CarPlay; size %d", now - (again_at ? again_at : connected), again_at ? "let go of it" : "connected", carplay_size);
      noted_at = again_at = connecting = connected = 0; adapter = 1;
      if (!ring && !open_ring()) { wanted = 0; end_live(LIVE_NO_RING); continue; }
      if (phase < WAITING) { tries = 0; need_key = 1; } else tries++;      /* in WAITING read_ring() may have come to its first picture already */
      video_failed = 0; carplay_live = LIVE_ASKED;
      turn_to(OURS);
      if (told == SAY_DONE) build->kind->taken(wait_status(SAID_CARPLAY, said));
      if (tries > 3) { LOGE("[car] given up after %u tries", tries); wanted = 0; end_live(LIVE_NO_PICTURE); continue; }
      since = decoded_at = asked_at = now; decoded = video_pictures; lost = 0; given = count.pictures;
      continue;
    }
    if (phase < WAITING) {
      if (again_at && noted_at && !quiet) { carplay_live = LIVE_ASKED; continue; }      /* it comes by itself, and is asked for nothing */
      if (is.session != 4) {
        if (!connecting) { connecting = now | 1; LOG("[car] the iPhone is still connecting: it is asked after that"); }
        turn_to(CONNECTING); carplay_live = LIVE_ASKED;
        if ((int)(now - connecting) < 5000) continue;
      } else if (connected) {
        u32 t = now - connected;
        if ((int)t < 1000 || (t < 5000 && !word_came())) { turn_to(CONNECTING); carplay_live = LIVE_ASKED; continue; }
        LOG("[car] connected for %u ms; the iPhone's first word has come: %d", t, word_came());
        if (!way->under && noted_at && (int)(noted_at - connected) < 300 && word_came()) { adapter = -1; map_iphone(); }      /* the screen was open to it all the time */
      }
      connecting = connected = 0;
      note_ends(ASKED);
      int due = again ? again->due() : DUE_NOT;
      if (due == DUE_NOW) { carplay_live = again->go(); looked = 0; continue; }
      if (due) { carplay_live = LIVE_NOT_BACK; continue; }      /* until it is unplugged: the next look is in time for that */
      LOG("[car] CarPlay is to be shown; size %d", carplay_size);
      tries = 0; changed = now - 1000; returned = 0;
      video_failed = 0;                                /* a failure of the last try does not end this one */
      if (way->anew) way->anew();
      carplay_live = LIVE_ASKED;
      if (!open_ring()) { wanted = 0; end_live(LIVE_NO_RING); continue; }
      turn_to(WAITING);
      if (!way->under && is.stream && is.owner == OWNER_PHONE && (is.status == SAID_MEDIA || is.status == SAID_OTHER)) {      /* see keeps_it(), or this app was ended by force */
        LOG("[car] its stream runs already, and the only whole picture has gone by: it has to begin anew");
        said = is.status; turn_to(OURS); give_back(); changed = now;
      }
    }
    /* Full view is left while the screen is lent, by the key for the home screen for one. The menu says "CarPlay" at the end all the same, and that still
     * has to be passed over. So only the picture ends here, and the rest when the loan is over and the page has had time to see that. In a tile (a 3.2) the
     * picture goes on anyway */
    int waits = way->under && !go && carplay_lent && carplay_link == LINK_PHONE;
    if (waits && carplay_live > 0) { LOG("[car] not in full view any more: the end of the loan is waited for"); carplay_live = LIVE_NO; }
    int away = phase == LENT && carplay_link != LINK_PHONE && (go || way->under) && loan_stays();
    if (way->under && go && !away && carplay_live == LIVE_NO) carplay_live = LIVE_ASKED;
    if (away && carplay_live > 0) carplay_live = LIVE_NO;
    if (!waits && !away && (!go || carplay_link != LINK_PHONE)) { LOG("[car] %s", !wanted ? "stopped" : !full ? "not on the screen any more" : "the iPhone is gone"); end_live(LIVE_NO); continue; }
    if (once_more) { LOG("[car] the iPhone's picture is small, and it may connect once more now"); end_live(LIVE_ASKED); continue; }      /* it had to wait: a call, the camera */

    if (phase == OURS && is.status != said) {          /* the menu shows something else: a call, the camera, a message. It has taken the screen back itself */
      LOG("[car] the menu now says %u, it said %u", is.status, said);
      tries = 0; changed = now;
      if (is_lent()) lend(); else turn_to(WAITING);
      if (way->under) { way->stop(); carplay_w = 0; need_key = 1; carplay_live = LIVE_ASKED; }      /* the picture is away before the camera comes, and new filters are made for it afterwards */
    } else if (phase == WAITING && is_lent()) lend();      /* the camera once more, before the phone was asked: "CarPlay" at its end would end this app just the same */
    else if (phase == LENT && looked == now) {
      lent_look(now);
      if (phase != LENT) { tries = 0; changed = now; }
      if (phase != LENT && without_phone) { without_phone = 0; if (!go) carplay_lent = 0; turn_to(IDLE); continue; }      /* it is asked as after any connection */
    }
    if (waits && phase == WAITING) { if (is_lent()) lend(); changed = now; continue; }      /* the phone is not asked before the page is in full view again */
    int covered = way->under && way->covered();  /* the camera, though the menu may say nothing of it: nothing is asked of the phone or the menu meanwhile */
    if (covered) changed = now;
    /* if the menu said "CarPlay" last and this page is there all the same for three seconds, that is out of date */
    int at_once = no_after && phase == WAITING && !covered;      /* the iPhone has said no, and a yes may be right behind it: see phone_took_it() in car30.c */
    if (phase == WAITING && (at_once ? 1 : is.status == SAID_MEDIA || is.status == SAID_OTHER ? now - changed > 500 : is.status == SAID_CARPLAY && full == PLACE_FULL && now - changed > 3000)) {
      int took = tries++ < 3 ? take(at_once ? no_after : 0, back) : TAKE_FAILED;
      no_after = 0; back = 0;
      if (took == TAKE_AGAIN) { tries--; changed = GetTickCount(); looked = changed - 1000; continue; }      /* that was no try: the menu's new word is looked at first */
      if (took) noted_at = again_at = 0;               /* it is take()'s own note now */
      if (!took) { LOGE("[car] given up after %u tries", tries); int how = tries > 3 ? LIVE_NO_PICTURE : LIVE_NO_ANSWER; wanted = 0; end_live(how); continue; }
      since = decoded_at = asked_at = GetTickCount(); decoded = video_pictures; need_key = 1; lost = 0; given = count.pictures;
      continue;
    }
    if (is.status == SAID_CAMERA || is.status == SAID_CALL) changed = now;      /* half a second after it ends */
    if (!way->under && phase == OURS && decoded_at == since) note_on(since, now);
    read_ring(way, now);
    if (phase != OURS) continue;
    if (covered) { since = decoded_at = now; decoded = video_pictures; given = count.pictures; continue; }
    if (way->under && way->opening() && now - asked_at < OPENING_MOST_MS) { since = decoded_at = now; given = count.pictures; }
    speed(way, now);

    if (way->under && video_pictures != decoded) returned = 0;
    if (video_pictures != decoded) { decoded = video_pictures; decoded_at = now; given = count.pictures; carplay_live = LIVE_YES; if (now - since > 20000) tries = 0; }
    if (carplay_w) {
      const u32 a[4] = { (u32)carplay_x, (u32)carplay_y, (u32)carplay_w, (u32)carplay_h };
      if (looked == now) { place_touches(a); if (is.input && !word(is.input + 0x38)) poke_word(is.input + 0x38, 1); }
    }
    if (now - reported > (now - since < 20000 ? 1000u : 10000u)) {
      reported = now;
      LOGD("[ring] %u pictures, %u kB, the largest %u; decoded %u, drawn %u; used %u, %u kept from the unit's player; %u MB free", count.pictures, count.bytes >> 10, count.most, video_pictures, way->shown(), ring->used, gate.hidden, free_memory());
    }
    if (video_failed) { wanted = 0; end_live(LIVE_NO_DECODER); continue; }
    if (again && looked == now && decoded_at == since) {
      int said_no = again->answer(now - since, carplay_w || way->opening());
      if (said_no == ANSWER_NO) { turn_to(WAITING); tries = 0; changed = now; no_after = (now - since) | 1; continue; }
      /* a few times only: an iPhone that never sends more is given up by the tries below */
      if (said_no == ANSWER_BACK && returned < RETURNS) {
        returned++; back = 1; no_after = (now - asked_at) | 1;
        way->stop(); carplay_w = 0; need_key = 1;      /* what the decoder holds is of the old stream */
        turn_to(WAITING); changed = now; continue;
      }
      if (said_no == ANSWER_NEVER) { wanted = 0; end_live(LIVE_NOT_BACK); continue; }
    }
    int gone = decoded_at != since && now - since > 1500;
    if (!way->under && looked == now && (gone || adapter > 0) && lets_go()) { note_again(now); continue; }
    if (is.owner == OWNER_CAR && gone) { LOG("[car] the phone has given the screen back"); wanted = 0; end_live(LIVE_NO); continue; }
    /* it begins anew where a key picture is needed: the phone sends one only at the start */
    const char *why = lost ? "a piece is missing" : decoded_at != since && !is.stream && is.owner == OWNER_PHONE ? "the stream has ended, though nobody else wants the screen" : decoded_at == since && now - since > 12000 ? "no picture came"
      : way->under && carplay_w && way->wants_key() && now - decoded_at > (tries > 1 ? 3000u : 300u) ? "the decoder waits for a whole picture"
      : count.pictures - given > 20 && now - decoded_at > (decoded_at == since ? way->first_ms : SILENT_MS) ? "pictures come, but none can be decoded" : 0;
    if (why) {
      LOGE("[car] once more: %s; the last picture came %u ms ago, %u MB free", why, now - came, free_memory());
      if (count.pictures - given > 20 && now - decoded_at > SILENT_MS) video_sorted = 1;      /* perhaps it is that */
      if (way->under) way->stop();                     /* what still waits for the decoder is of the old stream */
      give_back(); changed = now; carplay_w = 0; carplay_live = LIVE_ASKED;
    }
  }
}

static __attribute__((noinline)) int run_32(u32 now) { return run(&video_way, now); }
static __attribute__((noinline)) int run_30(u32 now) { return run(&plane_way, now); }

static DWORD worker(void *unused)
{
  int ready = 0;
  (void)unused;
  touch_stack(8);
  for (;; Sleep(100)) {
    u32 now = GetTickCount();
    if (trying) settle(now);
    if (ending) break;
    if (its_way->under) its_way->round(1);             /* DiPO.exe has ended, and the display may not be as it was yet */
    if (find(now) && (ready = its_way->under ? run_30(now) : run_32(now))) break;
  }
  map_leave();                                         /* first of all: an adapter can connect again at once, and the rest may take seconds */
  note_ends(ENDS);
  /* the unit's own CarPlay page comes next, perhaps: it needs the unit's size */
  if (ready) put_back();
  if (its_way->under) trace_watch(GetTickCount(), 1);
  map_end();
  if (phase >= WAITING) end_live(LIVE_NO);
  if (ready) pinch_end();
  ending = 2;                                          /* not before: carplay_end() then waits for the decoder, which end_live() stops */
  return 0;
}

/* ---- fingers. DiPO.exe gets all touches itself, keeps the last 60 of them, and passes on those of one finger: which, the menu tells it, by the
 * number of the finger and the time from when it counts. We take both from what it keeps. ---- */
typedef struct { u32 finger, time, down, x, y; } touch;

/* IPILib needs its one IPI_ExternalInterface in the process and does not look whether it is there; without it the program ends at the first tap. */
static int (*finger_call(void))(BYTE, const u32 *, u32)
{
  static u32 room[512];                                /* 0x600 bytes are enough for it */
  HANDLE ipi = dll_load("IPILib.dll");
  void *(*have)(void) = dll_function(ipi, "?GetInstance@IPI_ExternalInterface@@KAPAV1@XZ");
  void (*make)(void *) = dll_function(ipi, "??_FIPI_ExternalInterface@@QAAXXZ");
  int (*name)(BYTE, const u32 *, u32) = dll_function(ipi, "?NotifyTouchEvent@IPI_DiPO@@SA?AW4IPI_RESULT@@EPAKK@Z");
  if (!have || !make || !name) return 0;
  log_sync();
  if (!have()) make(room);
  LOG("[touch] IPILib's object: %x", (u32)have());
  return have() ? name : 0;
}

/* The times are the lowest 16 bits of the unit's clock and begin anew every 65.5 seconds: here they are made whole. Compared as they
 * are, no touch arrives any more after that. */
static u32 whole(u32 time) { u32 now = GetTickCount() + 1000; return now - (u16)(now - time); }
static int apart(u32 a, u32 b) { int d = (int)(a - b); return d < 0 ? -d : d; }

/* The touches that DiPO.exe keeps, copied only when there are new ones: this is asked 125 times a second, and mostly nobody touches the screen. A new one goes
 * behind the last, so the end of the list moves; once it has KEPT_MOST of them the end stays, and the last one is another. DiPO.exe may be at work on the list
 * during a copy, so what was found changed is copied once more the next time, and is taken as it is only then. */
enum { KEPT_MOST = 60 };
static struct { u32 first, end; int settled; touch t[64]; } fingered;      /* settled: 2 once the copy is what is there */
static int kept_now(u32 first, u32 end)                /* how many there are in fingered.t */
{
  touch last;
  int n = (int)(end - first) / (int)sizeof(touch);
  if (n < 1 || n > 64) { fingered.settled = 0; return 0; }
  if (fingered.settled && (first != fingered.first || end != fingered.end)) fingered.settled = 0;
  if (fingered.settled == 2 && n >= KEPT_MOST && (!peek(end - sizeof last, &last, sizeof last) || memcmp(&last, &fingered.t[n - 1], sizeof last))) fingered.settled = 0;
  if (fingered.settled == 2) return n;
  if (!peek(first, fingered.t, (u32)n * sizeof(touch))) { fingered.settled = 0; return 0; }
  fingered.first = first; fingered.end = end; fingered.settled++;
  return n;
}

/* A touch is passed on when the page says that it was pressed. The unit does not tell the page of every swipe, so one that begins on the
 * picture is passed on without that; a tap is not, as it may be meant for something of the unit's over the picture. */
enum { OLD_TOUCH_MS = 1500, FROM_OUTSIDE_MS = 60 };
static DWORD fingers(void *unused)
{
  const touch *t = fingered.t;
  int (*name_finger)(BYTE, const u32 *, u32) = 0;
  int done = 0, waits = 0, named = 0, tried = 0, mode = PLACE_NONE;
  u32 outside = 0, outside_at = 0;                     /* this finger came in from outside the picture; up to when that was seen */
  u32 before = 0, named_at = 0, second = 0;            /* second: another finger that was down while one was passed on */
  (void)unused;
  touch_stack(4);
  for (;; Sleep(carplay_live == LIVE_YES ? 8 : 200)) {
    u32 k[4] = { 0 }, thread, now = GetTickCount();
    int n = 0, i, from = -1;
    if (full != mode) { mode = full; fingered.settled = 0; done = presses; waits = 0; before = now | 1; }      /* what was touched in the other place is not for this one */
    if (carplay_live == LIVE_YES && !tried++) name_finger = finger_call();
    if (carplay_live != LIVE_YES || !name_finger) { fingered.settled = 0; waits = 0; done = presses; continue; }
    if (full != PLACE_FULL) { waits = 0; done = presses; continue; }      /* in the tile a tap is for the page, and a swipe for the unit */
    int pressed = done != presses;
    thread = word(is.input + 8);
    if (thread && peek(thread + 0x100, k, 16) && !k[0]) n = kept_now(k[2], k[3]);
    else fingered.settled = 0;                             /* meanwhile the list is emptied, and can come to the same length again */
    if (k[0]) {                                        /* one is being passed on, and all further ones of that number */
      touch t2;
      if (k[3] - k[2] >= sizeof t2 && k[3] - k[2] <= sizeof fingered.t && peek(k[3] - sizeof t2, &t2, sizeof t2) && t2.down) second = t2.finger;
      done = presses; waits = 0; continue;
    }
    if (second) {                                      /* the first one has let go. The other one was there with it: what it still does is no touch of its own */
      if (n && t[n - 1].finger == second && t[n - 1].down && now - whole(t[n - 1].time) < 300) { before = whole(t[n - 1].time); done = presses; waits = 0; continue; }
      second = 0; before = now | 1;
    }
    for (i = n - 1; i >= 0 && t[i].finger == t[n - 1].finger && (!before || (int)(whole(t[i].time) - before) > 0); i--) {
      if (t[i].down) from = i; else if (from >= 0) break;      /* the touch before, of the same number */
    }
    if (from >= 0 && (int)(now - whole(t[from].time)) > OLD_TOUCH_MS) from = -1;      /* an old one, that was not for the picture */
    int swipe = 0;
    if (from >= 0 && !pressed && now - named_at > 100) {       /* until then DiPO.exe may still have what was just passed on */
      const touch *f = &t[from];
      for (i = from + 1; i < n; i++) if (t[i].down && apart(t[i].x, f->x) + apart(t[i].y, f->y) > 24) swipe = 1;
      /* What is outside the picture is kept as "up, in its corner", so a finger with that right in front of its touch came in from there. Only KEPT_MOST points are kept, of all fingers: once
       * that one is gone it is remembered, for as long as the oldest one left is of the touch that was seen then. Found by dkholode (Mjolnir 0.1.32) */
      u32 begins = whole(f->time);
      for (i = from - 1; i >= 0; i--) if (t[i].finger == f->finger) { if (!t[i].down) break; begins = whole(t[i].time); }
      if (i >= 0) outside = t[i].x == (u32)carplay_x && t[i].y == (u32)carplay_y && begins - whole(t[i].time) < FROM_OUTSIDE_MS ? f->finger : 0;
      else if (n < KEPT_MOST || f->finger != outside || outside_at - begins > OLD_TOUCH_MS) outside = 0;      /* nothing is missing in front of it, or it is another touch */
      if (outside) { outside_at = whole(t[n - 1].time); swipe = 0; }
    }
    if (from < 0 || (!pressed && !swipe)) {
      if (pressed && ++waits > 50) {
        LOGD("[touch] a press that DiPO.exe does not have; %d kept, the last one %u ms ago, clock %u", n, n ? now - whole(t[n - 1].time) : 0, now);
        done = presses; waits = 0;
      }
      continue;
    }
    before = whole(t[n - 1].time); named_at = now; done = presses; waits = 0; outside = 0;
    if (!named++) log_sync();
    if (carplay_plane) trace(PATH_FINGER);
    /* shortcut: of a touch during which the 16 bits begin anew, what came after that and before this call is left out; matters once in thousands */
    int e = name_finger(1, &t[from].finger, t[from].time);
    fingered.settled = 0;                                  /* it empties the list */
    /* not where it was: other apps can read the log, and places on a keyboard are what was typed */
    LOGD("[touch] finger %u from %u: %d; %d kept%s", t[from].finger, t[from].time, e, n, swipe ? "; a swipe that the page was not told of" : "");
  }
  return 0;
}

void carplay_start(void) { lock_init(&placing); pieces_init(); map_remembered(); pinch_remembered(); first_size(); thread_start("carplay", worker, 0, 128 * 1024, 249); thread_start("fingers", fingers, 0, 0, 249); }
void carplay_resize(void) { new_size = 1; }
void carplay_rate(void) { our_size[5] = its_way->fps(); if (!ending && !theirs && (carplay_size == 1 || carplay_size == 2)) new_size = 1; }      /* only if the large size is wanted at all, and not while the car's own CarPlay is in use */
void carplay_show(int on) { if (on && carplay_live < 0) carplay_live = LIVE_NO; wanted = wants = on; }
void carplay_on(int place) { full = place; place_under(); }
void carplay_under(void) { may_under = 1; }
void carplay_press(void) { presses++; }
void carplay_end(void)
{
  display_show(0);                                     /* the driver display is the car's again */
  ending = 1;
  place_under();                                       /* the picture goes at once */
  for (int i = 0; i < its_way->end_rounds && (ending != 2 || display_state > 0); i = rejoining ? 0 : i + 1) Sleep(20);      /* without the last step of that the iPhone would have no session */
  screen_end();
  its_way->closed(); map_closed();                     /* not before the car's decoder is free again, and its display as it was */
}
