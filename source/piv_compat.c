/* piv_compat.c -- the few bionic/NDK entry points Unity 4.3 imports that the
 * runtime does not already provide.
 *
 * Unity 4.3 still links the old NDK AInputQueue/AMotionEvent API (the
 * NativeActivity input path). This port injects input through
 * UnityPlayer.nativeInjectEvent instead, so those entry points are never
 * reached; they exist so that the loader binds every import. The rest are
 * small libc/thread differences between bionic and newlib.
 * MIT.
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "bionic_pthread.h"
#include "rt_window.h"
#include "util.h"

int b_tkill(int tid, int sig); /* bionic_signal.c */

/* ------------------------------------------------------------- libc bits */
/* The process never runs static destructors: it leaves to the HOME menu or
 * exit(), and engine destructors against torn-down services fault. */
int b_atexit(void (*fn)(void)) {
  (void)fn;
  return 0;
}

int b___fpclassifyf(float x) {
  switch (fpclassify(x)) {
    case FP_NAN: return 0;
    case FP_INFINITE: return 1;
    case FP_ZERO: return 2;
    case FP_SUBNORMAL: return 3;
    default: return 4;
  }
}

/* Mono's GC asks for a thread-directed signal by (tgid, tid, sig). */
int b_tgkill(int tgid, int tid, int sig) {
  (void)tgid;
  return b_tkill(tid, sig);
}

/* Unity's four-bone skinning helpers are undefined in every module of this
 * APK. Nothing in Pivvot's 2D renderer calls them; if something does, a
 * no-op is safer than a jump through NULL. */
void b__s_SkinVertices4Bones_Copy4Ints_VFP(void) {}
void b__s_SkinVertices4Bones_NoNormals_Copy4Ints_VFP(void) {}
void b__s_SkinVertices4Bones_Tangents_Copy4Ints_VFP(void) {}

int b_pthread_attr_setschedpolicy(b_pthread_attr_t *a, int policy) {
  (void)a;
  (void)policy;
  return 0;
}

/* --------------------------------------------------------- NDK input API
 * Every entry point returns the neutral value. The game's input arrives as a
 * Java MotionEvent (jni_android.c), not through AInputQueue. */
int32_t b_AInputEvent_getSource(const void *e) {
  (void)e;
  return 0;
}
void b_AInputQueue_attachLooper(void *q, void *looper, int ident, void *cb, void *data) {
  (void)q, (void)looper, (void)ident, (void)cb, (void)data;
}
void b_AInputQueue_detachLooper(void *q) { (void)q; }
int32_t b_AInputQueue_getEvent(void *q, void **event) {
  (void)q;
  if (event)
    *event = NULL;
  return -1;
}
int32_t b_AInputQueue_preDispatchEvent(void *q, void *event) {
  (void)q, (void)event;
  return 0;
}
void b_AInputQueue_finishEvent(void *q, void *event, int handled) { (void)q, (void)event, (void)handled; }

int32_t b_AMotionEvent_getAction(const void *e) { (void)e; return 0; }
int32_t b_AMotionEvent_getDownTime(const void *e) { (void)e; return 0; }
int32_t b_AMotionEvent_getEdgeFlags(const void *e) { (void)e; return 0; }
int32_t b_AMotionEvent_getEventTime(const void *e) { (void)e; return 0; }
int32_t b_AMotionEvent_getFlags(const void *e) { (void)e; return 0; }
int32_t b_AMotionEvent_getMetaState(const void *e) { (void)e; return 0; }
int32_t b_AMotionEvent_getPointerCount(const void *e) { (void)e; return 0; }
int32_t b_AMotionEvent_getPointerId(const void *e, size_t index) { (void)e, (void)index; return 0; }
int32_t b_AMotionEvent_getHistorySize(const void *e) { (void)e; return 0; }
int32_t b_AMotionEvent_getHistoricalEventTime(const void *e, size_t index) { (void)e, (void)index; return 0; }
float b_AMotionEvent_getX(const void *e, size_t index) { (void)e, (void)index; return 0.0f; }
float b_AMotionEvent_getY(const void *e, size_t index) { (void)e, (void)index; return 0.0f; }
float b_AMotionEvent_getPressure(const void *e, size_t index) { (void)e, (void)index; return 0.0f; }
float b_AMotionEvent_getSize(const void *e, size_t index) { (void)e, (void)index; return 0.0f; }
float b_AMotionEvent_getTouchMajor(const void *e, size_t index) { (void)e, (void)index; return 0.0f; }
float b_AMotionEvent_getTouchMinor(const void *e, size_t index) { (void)e, (void)index; return 0.0f; }
float b_AMotionEvent_getToolMajor(const void *e, size_t index) { (void)e, (void)index; return 0.0f; }
float b_AMotionEvent_getToolMinor(const void *e, size_t index) { (void)e, (void)index; return 0.0f; }
float b_AMotionEvent_getOrientation(const void *e, size_t index) { (void)e, (void)index; return 0.0f; }
float b_AMotionEvent_getXPrecision(const void *e) { (void)e; return 1.0f; }
float b_AMotionEvent_getYPrecision(const void *e) { (void)e; return 1.0f; }
float b_AMotionEvent_getHistoricalX(const void *e, size_t index, size_t h) { (void)e, (void)index, (void)h; return 0.0f; }
float b_AMotionEvent_getHistoricalY(const void *e, size_t index, size_t h) { (void)e, (void)index, (void)h; return 0.0f; }
float b_AMotionEvent_getHistoricalPressure(const void *e, size_t index, size_t h) { (void)e, (void)index, (void)h; return 0.0f; }
float b_AMotionEvent_getHistoricalSize(const void *e, size_t index, size_t h) { (void)e, (void)index, (void)h; return 0.0f; }

/* --------------------------------------------------------- the render area
 * Unity sets its GL viewport from the screen size nativeResize gave it. The
 * first ones are logged with the window size: a picture in a corner of a
 * full-size window is then one line of debug.log away from its cause.
 * (gl_mesa.c's dcr_gl_lookup asks the port whether it wraps a name.) */
static void (*s_real_glViewport)(int, int, int, int);
static int s_viewports_logged;
static int s_engine_w, s_engine_h; /* largest full-window viewport so far */
static int s_engine_logged;

/* The engine's screen size, as its GL viewport shows it. Unity takes touch
 * coordinates in this space, so the controller taps use it too. */
void piv_engine_size(int *w, int *h) {
  if (s_engine_w > 0 && s_engine_h > 0) {
    if (w) *w = s_engine_w;
    if (h) *h = s_engine_h;
    return;
  }
  dcr_window_size(w, h);
}

static void piv_glViewport(int x, int y, int w, int h) {
  if (x == 0 && y == 0 && w > 0 && h > 0 && (w > s_engine_w || h > s_engine_h)) {
    if (w > s_engine_w)
      s_engine_w = w;
    if (h > s_engine_h)
      s_engine_h = h;
    if (s_engine_logged < 4) {
      debugPrintf("[display] engine viewport is %dx%d\n", s_engine_w, s_engine_h);
      s_engine_logged++;
    }
  }
  if (s_viewports_logged < 4) {
    int sw = 0, sh = 0;
    dcr_window_size(&sw, &sh);
    debugPrintf("[gl] viewport %d,%d %dx%d (window %dx%d)\n", x, y, w, h, sw, sh);
    s_viewports_logged++;
  }
  s_real_glViewport(x, y, w, h);
}

uintptr_t port_gl_wrap(const char *name, uintptr_t real) {
  if (real && name && !strcmp(name, "glViewport")) {
    s_real_glViewport = (void (*)(int, int, int, int))real;
    return (uintptr_t)piv_glViewport;
  }
  return 0;
}
