/* piv_input.c -- Switch touchscreen and controller -> Android input events.
 *
 * Unity 4.3 receives input through UnityPlayer.nativeInjectEvent(InputEvent)
 * and reads the event back through JNI getters (jni_android.c serves those
 * from PivMotion / PivKey). The controller presses the game's touch zones --
 * D-pad Left / L / ZL on the left, D-pad Right / R / ZR on the right, A in
 * the middle -- at the bottom of the game's 1280x720 layout, and keeps the
 * finger down while the button is held, as a real finger would. X is the
 * keyboard S key, B and Plus are Escape (Android's back key). The
 * touchscreen itself is passed through as real MotionEvents; like Android, a
 * new finger ends the previous one first.
 * MIT.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#include "piv_config.h"
#include "piv_input.h"
#include "piv_jni_unity.h"
#include "rt_pad.h"
#include "rt_window.h"
#include "util.h"

#define AM_DOWN 0
#define AM_UP 1
#define AM_MOVE 2
#define SRC_TOUCH 0x1002

/* MotionEvent.AXIS_*: what an InputDevice's motion ranges list. */
#define AXIS_X 0
#define AXIS_Y 1
#define AXIS_Z 11
#define AXIS_RZ 14
#define AXIS_HAT_X 15
#define AXIS_HAT_Y 16
#define AXIS_LTRIGGER 17
#define AXIS_RTRIGGER 18
#define AXIS_GAS 22
#define AXIS_BRAKE 23

const int piv_pad_axes[] = {AXIS_X,     AXIS_Y,         AXIS_Z,         AXIS_RZ,  AXIS_HAT_X,
                            AXIS_HAT_Y, AXIS_LTRIGGER, AXIS_RTRIGGER, AXIS_GAS, AXIS_BRAKE};
const int piv_pad_naxes = sizeof piv_pad_axes / sizeof piv_pad_axes[0];

typedef jboolean (*fn_inject)(void *env, void *thiz, void *event);

static fn_inject g_inject;
static void *g_thiz;
static int g_ready;
static int g_logged_keys;

/* One finger on the game's screen at a time, no matter where it comes from.
 * Android keeps a single "newest" touch: a landing finger or a freshly
 * pressed controller zone ends whatever was held before it, and the game
 * never sees two live pointers at once. Controller zones and the
 * touchscreen share this state so neither can leave the other one stuck. */
static struct {
  int down;
  int from_pad;  /* 1: held by a controller zone, 0: a real finger */
  int id;
  float x, y;    /* engine space */
  int px, py;    /* pad zone, layout space */
  int64_t down_ms;
  int idle;      /* frames nothing has asked to keep it down */
} g_hold;

/* Which fingers were down last frame, so a new finger can be told from one
 * that was already touching. */
#define TOUCH_MAX 16
static int g_touch_ids[TOUCH_MAX];
static int g_touch_n;

static int64_t now_ms(void) {
  return (int64_t)(armTicksToNs(armGetSystemTick()) / 1000000ull);
}

static void free_payload(JObj *o) {
  free(o->p);
  o->p = NULL;
}

static void inject(const char *cls, void *payload) {
  JObj *ev = jni_new(cls);
  ev->p = payload;
  ev->finalize = free_payload;
  jni_retain(ev);
  g_inject(g_jni_env, g_thiz, ev);
  jni_release_obtained();
  jni_release(ev);
  jni_release(ev);
}

/* One MotionEvent, one pointer. `action` is Android's action value. */
static void send_motion(int action, int id, float x, float y, int64_t down_ms) {
  PivMotion *m = malloc(sizeof *m);
  if (!m)
    return;
  memset(m, 0, sizeof *m);
  m->action = action;
  m->count = 1;
  m->id[0] = id;
  m->x[0] = x;
  m->y[0] = y;
  m->down_time_ms = down_ms;
  m->event_time_ms = now_ms();
  m->source = SRC_TOUCH;
  inject("android/view/MotionEvent", m);
}

/* ------------------------------------------------ controller touch zones
 * The game's controls are its touch zones drawn near the bottom of a
 * 1280x720 layout: the centres of its left < and right > arrows, (68, 525)
 * and (1212, 525), with the middle of the screen between them at (640, 525).
 * A controller button keeps a finger held on its zone for as
 * long as it is down -- the game turns while a side is touched -- and the
 * finger is released a few frames after the button comes up, because an
 * engine that samples touches once per frame never sees a DOWN and an UP
 * that arrive between two frames. */
#define PIV_LAYOUT_W 1280
#define PIV_LAYOUT_H 720
#define PIV_ZONE_Y 525
#define PIV_ZONE_LEFT_X 68
#define PIV_ZONE_RIGHT_X 1212
#define PIV_ZONE_MID_X 640

#define TAP_ID 99
#define TAP_FRAMES 3

static int g_logged_taps;

/* Lift whichever finger is held, wherever it came from. */
static void hold_end(void) {
  if (!g_hold.down)
    return;
  g_hold.down = 0;
  g_hold.idle = 0;
  send_motion(AM_UP, g_hold.id, g_hold.x, g_hold.y, g_hold.down_ms);
}

/* Press a new finger, ending the previous one first: Android reports the
 * newest touch and drops the one it replaces. */
static void hold_begin(int from_pad, int id, float x, float y, int px, int py) {
  hold_end();
  int64_t t = now_ms();
  send_motion(AM_DOWN, id, x, y, t);
  g_hold.down = 1;
  g_hold.from_pad = from_pad;
  g_hold.id = id;
  g_hold.x = x;
  g_hold.y = y;
  g_hold.px = px;
  g_hold.py = py;
  g_hold.down_ms = t;
  g_hold.idle = 0;
}

/* Start a finger at (x, y) of the game's layout, scaled to the size the
 * engine renders at: Unity maps MotionEvent positions through the size
 * nativeResize gave it, which is not always the window. */
static void tap_down(int x, int y, const char *why) {
  int w = 0, h = 0;
  piv_engine_size(&w, &h);
  if (w <= 0 || h <= 0)
    dcr_window_size(&w, &h);
  float ex = (float)x * (float)w / (float)PIV_LAYOUT_W;
  float ey = (float)y * (float)h / (float)PIV_LAYOUT_H;
  hold_begin(1, TAP_ID, ex, ey, x, y);
  if (g_logged_taps < 6) {
    debugPrintf("[input] %s -> tap at (%d, %d) of %dx%d\n", why, x, y, w, h);
    g_logged_taps++;
  }
}

static int g_pad_zone; /* the zone the buttons asked for last frame, 0 = none */
static u64 g_pad_prev; /* the buttons that were down last frame */

#define PAD_LEFT (HidNpadButton_Left | HidNpadButton_L | HidNpadButton_ZL)
#define PAD_RIGHT (HidNpadButton_Right | HidNpadButton_R | HidNpadButton_ZR)

static int zone_x(u64 buttons) {
  if (buttons & PAD_LEFT)
    return PIV_ZONE_LEFT_X;
  if (buttons & PAD_RIGHT)
    return PIV_ZONE_RIGHT_X;
  if (buttons & HidNpadButton_A)
    return PIV_ZONE_MID_X;
  return 0;
}

static int zone_held(int x, u64 buttons) {
  if (x == PIV_ZONE_LEFT_X)
    return (buttons & PAD_LEFT) != 0;
  if (x == PIV_ZONE_RIGHT_X)
    return (buttons & PAD_RIGHT) != 0;
  if (x == PIV_ZONE_MID_X)
    return (buttons & HidNpadButton_A) != 0;
  return 0;
}

static const char *zone_why(int x) {
  if (x == PIV_ZONE_LEFT_X)
    return "left";
  if (x == PIV_ZONE_RIGHT_X)
    return "right";
  return "centre";
}

/* Hold a finger on whichever zone the controller asks for. Only the button
 * that went down this frame starts a finger: a press that lasts several
 * frames is answered once, so a still-held button cannot snatch the finger
 * back from the touchscreen every frame, and pressing a second zone (right
 * while left is held) takes over the way a newer finger would. Moving to
 * another zone, or touching the screen, releases the old finger first. */
static void pad_touch_frame(u64 buttons) {
  u64 pressed = buttons & ~g_pad_prev;
  g_pad_prev = buttons;

  int x = zone_x(pressed); /* the newest press, if there is one */
  if (x) {
    g_pad_zone = x;
    tap_down(x, PIV_ZONE_Y, zone_why(x)); /* a new press ends the old finger */
    return;
  }

  /* nothing new went down: the zone whose buttons are still held keeps the
   * finger, and if that zone has been let go, another held zone takes it */
  int held = g_pad_zone && zone_held(g_pad_zone, buttons) ? g_pad_zone : zone_x(buttons);

  if (held && held == g_pad_zone) {
    if (g_hold.down && g_hold.from_pad && g_hold.px == held)
      g_hold.idle = 0; /* still holding it */
    return;
  }
  if (held) { /* a zone the finger is not on yet, e.g. after releasing right */
    g_pad_zone = held;
    tap_down(held, PIV_ZONE_Y, zone_why(held));
    return;
  }

  g_pad_zone = 0;
  if (g_hold.down && g_hold.from_pad && ++g_hold.idle >= TAP_FRAMES)
    hold_end();
}

/* ------------------------------ X, B and Plus as keyboard keys
 * The remaining controls are keyboard keys the game already reads: X is S,
 * B and Plus are Escape (Android's back key). Unity maps both key codes to
 * its own KeyCode values. */
#define KEYCODE_S 47
#define KEYCODE_ESCAPE 111
#define SRC_KEYBOARD 0x101

/* A key is held for at least KEY_MIN_FRAMES frames: an engine that samples
 * input once per frame would miss a DOWN and UP delivered in one frame. */
#define KEY_MIN_FRAMES 2

#define PIV_KEYS 2
static const int g_key_codes[PIV_KEYS] = {KEYCODE_S, KEYCODE_ESCAPE};
static const int g_key_unicode[PIV_KEYS] = {'s', 0};
static int g_key_held[PIV_KEYS];
static int g_key_age[PIV_KEYS];

/* One KeyEvent: a keyboard device, down or up. Unity's nativeInjectEvent
 * queues KeyEvents uncopied, so the payload is the port's PivKey
 * (jni_android.c). */
static void send_key(int code, int action, int unicode, int64_t down_ms) {
  PivKey *k = calloc(1, sizeof *k);
  if (!k)
    return;
  k->action = action;
  k->key_code = code;
  k->unicode = unicode;
  k->source = SRC_KEYBOARD;
  k->device_id = -1; /* KeyEvent.DEVICE_ID_VIRTUAL */
  k->down_time_ms = down_ms;
  k->event_time_ms = now_ms();
  inject("android/view/KeyEvent", k);
}

/* Press the keys the pad wants down, release the rest once they have been
 * held long enough for the engine to sample them. */
static void keys_frame(const int want[PIV_KEYS]) {
  int64_t t = now_ms();
  for (int i = 0; i < PIV_KEYS; i++) {
    if (want[i] && !g_key_held[i]) {
      g_key_held[i] = 1;
      g_key_age[i] = 0;
      send_key(g_key_codes[i], 0, g_key_unicode[i], t);
      if (g_logged_keys < 10) {
        debugPrintf("[input] key %d down\n", g_key_codes[i]);
        g_logged_keys++;
      }
    } else if (g_key_held[i] && !want[i] && ++g_key_age[i] >= KEY_MIN_FRAMES) {
      g_key_held[i] = 0;
      send_key(g_key_codes[i], 1, g_key_unicode[i], t);
    }
  }
}

void piv_input_init(void) {
  Result rc = rt_pad_setup(1, 1); /* player 1, plus the attached Joy-Cons */
  debugPrintf("[input] controllers: %s\n", R_SUCCEEDED(rc) ? "player 1 and handheld" : "hid refused it");
  hidInitializeTouchScreen();
  g_inject = (fn_inject)jni_native("com/unity3d/player/UnityPlayer", "nativeInjectEvent");
  g_thiz = jni_singleton("com/unity3d/player/UnityPlayer");
  g_ready = g_inject != NULL;
  debugPrintf("[input] %s\n", g_ready ? "ready (nativeInjectEvent)" : "nativeInjectEvent not registered");
}

/* ---------------------------------------------------------------- touch */
static int had_id(int id) {
  for (int i = 0; i < g_touch_n; i++)
    if (g_touch_ids[i] == id)
      return 1;
  return 0;
}

static void remember_touches(const HidTouchScreenState *ts) {
  g_touch_n = ts->count < TOUCH_MAX ? ts->count : TOUCH_MAX;
  for (int i = 0; i < g_touch_n; i++)
    g_touch_ids[i] = ts->touches[i].finger_id;
}

/* The game behaves like Android: only the newest touch counts, and landing a
 * new finger ends the one before it (hardware 2026-11-23: holding the left
 * side and then pressing the right kept the old input alive). A finger that
 * was not down last frame suppresses whatever is held -- even a controller
 * zone -- and if the held finger lifts while another is still down, that one
 * takes over. A finger that was already down before a controller zone took
 * over stays quiet, so it cannot fight the button. */
static void touch_frame(void) {
  HidTouchScreenState ts = {0};
  hidGetTouchScreenStates(&ts, 1);
  int w, h;
  dcr_window_size(&w, &h);
  float sx = (float)w / 1280.0f, sy = (float)h / 720.0f;

  if (ts.count > 0) {
    int active = -1, fresh = -1;
    for (int i = 0; i < ts.count; i++) {
      if (g_hold.down && !g_hold.from_pad && (int)ts.touches[i].finger_id == g_hold.id)
        active = i;
      if (!had_id(ts.touches[i].finger_id))
        fresh = i;
    }

    if (fresh >= 0) {
      int i = fresh;
      float x = (float)ts.touches[i].x * sx;
      float y = (float)ts.touches[i].y * sy;
      hold_begin(0, (int)ts.touches[i].finger_id, x, y, 0, 0);
    } else if (g_hold.down && !g_hold.from_pad) {
      if (active >= 0) {
        float x = (float)ts.touches[active].x * sx;
        float y = (float)ts.touches[active].y * sy;
        if (x != g_hold.x || y != g_hold.y) {
          g_hold.x = x;
          g_hold.y = y;
          send_motion(AM_MOVE, g_hold.id, x, y, g_hold.down_ms);
        }
      } else {
        /* the held finger lifted; another finger still down takes over */
        int i = ts.count - 1;
        float x = (float)ts.touches[i].x * sx;
        float y = (float)ts.touches[i].y * sy;
        hold_begin(0, (int)ts.touches[i].finger_id, x, y, 0, 0);
      }
    }
    remember_touches(&ts);
  } else {
    if (g_hold.down && !g_hold.from_pad)
      hold_end();
    g_touch_n = 0;
  }
}

/* -------------------------------------------------------------- gamepad */
static u64 pad_buttons(float sticks[4]) {
  static PadState pad;
  for (int slot = 0; slot <= 8; slot += 8) { /* player 1, then handheld */
    rt_pad_slot(&pad, slot);
    padUpdate(&pad);
    if (padIsConnected(&pad))
      return rt_pad_read(&pad, sticks);
  }
  return 0;
}

static void controller_frame(void) {
  float sticks[4] = {0, 0, 0, 0};
  u64 buttons = pad_buttons(sticks);
  int want[PIV_KEYS] = {0};

  pad_touch_frame(buttons);
  want[0] = (buttons & HidNpadButton_X) != 0;                        /* S */
  want[1] = (buttons & (HidNpadButton_B | HidNpadButton_Plus)) != 0; /* Escape: back */
  keys_frame(want);
}

void piv_input_frame(void) {
  if (!g_ready)
    return;
  touch_frame();
  if (piv_config()->controller_taps)
    controller_frame();
}
