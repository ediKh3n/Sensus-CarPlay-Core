#!/usr/bin/env python3
"""Exercise video.c's queue with a native allocator and pthreads under ASan.
Use --thread for a separate ThreadSanitizer run. No ARM emulator or OMX needed.
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

core = Path(__file__).resolve().parents[1] / "core"
video = (core / "video.c").read_text()
capacity = re.search(r"enum { VIDEO_SLOTS = \d+, MAP_SLOTS = \d+ };", (core / "internal.h").read_text()).group()
queue = video[video.index("/* ---- the queue"):video.index("/* ---- the pictures")]
push = video[video.index("void video_push("):video.index("/* ---- the decoder ----")]

host = r"""
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned char u8;
typedef uint32_t u32;
static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;
static int wanted = 1;
#define lock_in pthread_mutex_lock
#define lock_out pthread_mutex_unlock
#define ihu_alloc malloc
#define ihu_free free
#define copy_fast memcpy
#define LOGE(...) ((void)0)
#define SetEvent(...) ((void)0)
"""

test = r"""
static u8 data[70000];
static void fill(int count, u32 bytes)
{
  for (int i = 0; i < count; i++) video_push(data, bytes, i, 0);
}
static void drain(int n)
{
  lock_in(&lk);
  while (n--) { u32 i; assert(begin_slot(&i) && slot[i].p); finish_slot(); }
  lock_out(&lk);
}
static void empty(void)
{
  assert(video_room() == SLOTS);
  for (int i = 0; i < SLOTS; i++) {
    if (i < WARM) assert(slot[i].p && slot[i].cap);
    else assert(!slot[i].p && !slot[i].n && !slot[i].cap);
  }
}
static void *restart(void *unused)
{
  (void)unused;
  lock_in(&lk);
  discard_queue();
  lock_out(&lk);
  fill(SLOTS, sizeof data); /* one too many while a decoder still owns the head */
  return NULL;
}
int main(void)
{
  assert(SLOTS == 128 && WARM == 24);
  fill(SLOTS, 100);
  assert(!video_room());
  drain(SLOTS);
  empty();
  for (int round = 0; round < 8; round++) {
    fill(SLOTS, 100);
    drain(WARM + round);
    lock_in(&lk);
    u32 i;
    assert(begin_slot(&i) && i == WARM + round);
    u8 *reading = slot[i].p;
    reading[0] = 42;
    lock_out(&lk);
    pthread_t t;
    assert(!pthread_create(&t, NULL, restart, NULL));
    for (int j = 0; j < 10000; j++) {
      assert(*(volatile u8 *)reading == 42);
      assert((unsigned)video_room() <= SLOTS);
    }
    assert(!pthread_join(t, NULL));
    assert(slots_full == (u32)round + 1 && !video_room());
    assert(slot[i].p == reading && reading[0] == 42);
    lock_in(&lk);
    finish_slot();
    lock_out(&lk);
    drain(SLOTS - 1);
    empty();
    fill(SLOTS, 100);
    lock_in(&lk);
    discard_queue();
    lock_out(&lk);
    empty();
  }
  for (int i = 0; i < WARM; i++) free(slot[i].p);
}
"""

sanitizer = "thread" if "--thread" in sys.argv else "address,undefined"
with tempfile.TemporaryDirectory() as folder:
    exe = Path(folder) / "queue"
    subprocess.run(["clang", "-std=c11", "-O1", "-g", "-pthread", "-fno-omit-frame-pointer",
                    "-fsanitize=" + sanitizer, "-fno-sanitize-recover=all", "-x", "c", "-", "-o", exe],
                   input="\n".join((host, capacity, queue, push, test)), text=True, check=True)
    subprocess.run([exe], check=True)
print("ok   video queue: 128 slots, restart during a read, wrap, drain and discard (" + sanitizer + ")")
