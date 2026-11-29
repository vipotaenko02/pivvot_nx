/* piv_boot.c -- plays the part of the APK's Java side, for Unity 4.3.4f1.
 *
 * The order is the APK's own (UnityPlayer.java 4.3):
 *
 *   UnityPlayer.<clinit>    System.loadLibrary("main")  -> libmain JNI_OnLoad
 *   UnityPlayer.<init>      NativeLoader.load(nativeLibraryDir)
 *                             libmain dlopens libunity.so and calls its
 *                             JNI_OnLoad, which RegisterNatives the
 *                             UnityPlayer natives (captured by jni_core.c)
 *                           nativeFile(getPackageCodePath())
 *                           initJni(context)
 *                           nativeInitWWW(WWW.class)
 *                           nativeSetDefaultDisplay(displayId)
 *   surfaceCreated          nativeRecreateGfxState(surface)
 *   surfaceChanged          nativeResize(screenW, screenH, viewW, viewH)
 *                           nativeSetTouchDeltaY(0)
 *   onResume                nativeResume()
 *                           new FMODAudioDevice().start()
 *   UnityMain thread        nativeRender() while it returns true
 *   windowFocusChanged      nativeFocusChanged(bool)
 *   onPause                 nativePause()
 *   onDestroy               nativeDone()
 *
 * Unity 4.3 has no nativeInitWebRequest and no Choreographer: the frame is the
 * engine's own eglSwapBuffers, so there is no vsync counter to pump.
 *
 * Applet lifecycle: losing focus (HOME, sleep) pauses the engine, stops the
 * clock and the FMOD pump; regaining it reverses that. MIT.
 */
#include <stdio.h>
#include <string.h>
#include <switch.h>

#include "bionic_io.h"
#include "config.h"
#include "dcr_boost.h"
#include "dcr_path.h"
#include "error.h"
#include "gl_layer.h"
#include "piv_audio.h"
#include "piv_config.h"
#include "rt_window.h"
#include "piv_input.h"
#include "piv_jni_unity.h"
#include "piv_prefs.h"
#include "piv_save.h"
#include "rt_applet.h"
#include "rt_window.h"
#include "so_util.h"
#include "util.h"
#include "watchdog.h"

extern so_module main_mod, unity_mod, mono_mod;

#define C_PLAYER   "com/unity3d/player/UnityPlayer"
#define C_ACTIVITY "com/unity3d/player/UnityPlayerNativeActivity"
#define LIB_DIR    "/data/app/" PORT_PACKAGE "-1/lib/arm"

typedef int (*fn_onload)(void *vm, void *reserved);
typedef jboolean (*fn_nl_load)(void *env, void *clazz, void *path);

typedef void (*fn_obj)(void *env, void *thiz, void *obj);
typedef void (*fn_v)(void *env, void *thiz);
typedef jboolean (*fn_z)(void *env, void *thiz);
typedef void (*fn_zv)(void *env, void *thiz, jboolean b);
typedef void (*fn_i)(void *env, void *thiz, jint i);
typedef void (*fn_f)(void *env, void *thiz, jfloat f);
typedef void (*fn_4i)(void *env, void *thiz, jint a, jint b, jint c, jint d);

static struct {
  fn_obj initJni, file, initWWW, recreate;
  fn_4i resize;
  fn_i setDisplay;
  fn_f setTouchDeltaY;
  fn_z render, pause;
  fn_v resume, done;
  fn_zv focus;
} U;

static void *g_thiz, *g_ctx, *g_surface;
static volatile uint64_t g_frames_done;


uint64_t dcr_boot_frames(void) { return g_frames_done; }

static void *native(const char *name, int required) {
  void *p = jni_native(C_PLAYER, name);
  if (!p && required)
    debugPrintf("[boot] MISSING required native %s\n", name);
  else if (p)
    debugPrintf("[boot]   %-26s libunity+0x%lx\n", name,
                (unsigned long)((uintptr_t)p - (uintptr_t)unity_mod.load_virtbase));
  return p;
}

/* ---------------------------------------------------------- applet focus
 * The runtime (rt_applet.c) takes the HOME menu and sleep messages, flushes
 * the log and holds the clocks; the player is paused and resumed here. Both
 * run from rt_applet_poll() in the frame loop, on this thread. */
void port_focus_lost(void) {
  if (U.focus) U.focus(g_jni_env, g_thiz, 0);
  piv_audio_fmod_stop();
  if (U.pause) U.pause(g_jni_env, g_thiz);
  piv_save_now(); /* going to the HOME menu is not a promise to come back */
  dcr_boost_idle();
}

void port_focus_gained(void) {
  if (piv_config()->audio)
    piv_audio_fmod_start(jni_singleton("org/fmod/FMODAudioDevice"));
  if (U.resume) U.resume(g_jni_env, g_thiz);
  if (U.focus) U.focus(g_jni_env, g_thiz, 1);
}

/* ------------------------------------------------------------------ boot */
static int load_engine(void) {
  fn_onload main_onload = (fn_onload)so_try_find_addr_rx(&main_mod, "JNI_OnLoad");
  if (!main_onload) {
    debugPrintf("[boot] libmain has no JNI_OnLoad\n");
    return -1;
  }
  jint ver = main_onload(g_jni_vm, NULL);
  debugPrintf("[boot] libmain JNI_OnLoad -> 0x%lx\n", (unsigned long)ver);

  fn_nl_load nl_load = (fn_nl_load)jni_native("com/unity3d/player/NativeLoader", "load");
  if (!nl_load) {
    debugPrintf("[boot] NativeLoader.load was not registered by libmain\n");
    return -1;
  }
  JObj *dir = jni_str(LIB_DIR);
  jboolean ok = nl_load(g_jni_env, jni_class("com/unity3d/player/NativeLoader")->obj, dir);
  jni_release(dir);
  debugPrintf("[boot] NativeLoader.load(\"%s\") -> %d\n", LIB_DIR, ok);
  return ok ? 0 : -1;
}

static int resolve_natives(void) {
  debugPrintf("[boot] UnityPlayer natives (Unity 4.3):\n");
  U.initJni = (fn_obj)native("initJni", 1);
  U.file = (fn_obj)native("nativeFile", 0);
  U.initWWW = (fn_obj)native("nativeInitWWW", 0);
  U.setDisplay = (fn_i)native("nativeSetDefaultDisplay", 0);
  U.recreate = (fn_obj)native("nativeRecreateGfxState", 1);
  U.resize = (fn_4i)native("nativeResize", 0);
  U.setTouchDeltaY = (fn_f)native("nativeSetTouchDeltaY", 0);
  U.render = (fn_z)native("nativeRender", 1);
  U.pause = (fn_z)native("nativePause", 0);
  U.resume = (fn_v)native("nativeResume", 0);
  U.done = (fn_v)native("nativeDone", 0);
  U.focus = (fn_zv)native("nativeFocusChanged", 0);
  return (U.initJni && U.recreate && U.render) ? 0 : -1;
}

void piv_boot_run(void) {
  jni_init();
  jni_looper_bind_engine(); /* this thread plays UnityMain */
  dcr_watchdog_start();
  if (load_engine() != 0 || resolve_natives() != 0)
    fatal_error("The engine did not start (see debug.log).\n\n"
                "Check that libmain.so, libunity.so and libmono.so come from the same\n"
                "copy of Pivvot 1.53 as game.apk.");

  piv_input_init();
  g_thiz = jni_singleton(C_PLAYER);
  g_ctx = jni_singleton(C_ACTIVITY);
  g_surface = jni_singleton("android/view/Surface");

  /* UnityPlayer.<init>: nativeFile first, then initJni, nativeInitWWW and the
   * display id. */
  if (U.file) {
    JObj *apk = jni_str(DCR_ANDROID_APK);
    debugPrintf("[boot] nativeFile(%s)\n", DCR_ANDROID_APK);
    U.file(g_jni_env, g_thiz, apk);
    jni_release(apk);
  }
  debugPrintf("[boot] initJni\n");
  U.initJni(g_jni_env, g_thiz, g_ctx);
  debugPrintf("[boot] initJni returned\n");
  if (U.initWWW)
    U.initWWW(g_jni_env, g_thiz, jni_class("com/unity3d/player/WWW")->obj);
  if (U.setDisplay)
    U.setDisplay(g_jni_env, g_thiz, 0);

  /* SurfaceView.surfaceCreated / surfaceChanged. */
  debugPrintf("[boot] nativeRecreateGfxState(surface)\n");
  U.recreate(g_jni_env, g_thiz, g_surface);
  int w, h;
  dcr_window_size(&w, &h);
  /* What the window really is, once EGL has it. nwindowSetDimensions is
   * refused while buffers are registered with the window, so the on-screen
   * boot log's can leave the surface at their own size; an engine that then
   * draws at the size we asked for puts its picture in the surface's
   * lower-left corner (hardware, 2026-11-19: 720p splash at 2/3 size). Follow
   * whatever the surface turned out to be. */
  u32 nw = 0, nh = 0;
  if (R_SUCCEEDED(nwindowGetDimensions(nwindowGetDefault(), &nw, &nh)) && nw && nh) {
    debugPrintf("[display] EGL window is %ux%u (asked %dx%d)\n", nw, nh, w, h);
    if ((int)nw != w || (int)nh != h) {
      w = (int)nw;
      h = (int)nh;
      dcr_window_set_size(w, h);
    }
  } else {
    debugPrintf("[display] EGL window size unreadable, keeping %dx%d\n", w, h);
  }
  if (U.resize)
    U.resize(g_jni_env, g_thiz, w, h, w, h);
  if (U.setTouchDeltaY)
    U.setTouchDeltaY(g_jni_env, g_thiz, 0.0f);

  /* nativeResize again, now that the EGL surface is live and this frame's
   * context is the one the renderer will use. An engine that took its screen
   * size before the surface existed keeps its built-in size instead
   * (PlayerSettings' 1024x768, which draws a 4:3 picture in the lower-left
   * corner of a 16:9 surface -- hardware: "the game renders only in a
   * corner"). The engine's own Java re-sends the size on every
   * surfaceChanged; this is the same call, made where it cannot be skipped. */
  if (U.resize) {
    U.resize(g_jni_env, g_thiz, w, h, w, h);
    debugPrintf("[display] nativeResize(%d, %d) applied before the first frame\n", w, h);
  }

  /* onResume: the engine and FMOD's Java output. */
  if (U.resume) U.resume(g_jni_env, g_thiz);
  if (U.focus) U.focus(g_jni_env, g_thiz, 1);
  if (piv_config()->audio)
    piv_audio_fmod_start(jni_singleton("org/fmod/FMODAudioDevice"));

  /* The runtime asks for AppletFocusHandlingMode_SuspendHomeSleepNotify: the
   * console suspends this process behind the HOME menu and resumes it on
   * return, as it does for any game. The port never quits by itself. */
  debugPrintf("[boot] entering the frame loop\n");
  uint64_t frames = 0;
  while (appletMainLoop() && !rt_exit_requested()) {
    rt_applet_poll();
    if (!rt_focused()) {
      /* Out of focus (HOME, sleep): the engine is paused (port_focus_lost).
       * Wait for the focus message instead of rendering behind the menu. */
      svcSleepThread(50000000ll);
      continue;
    }
    piv_input_frame();
    jni_looper_run_engine();
    /* A frame that took longer than a second is logged: the engine loads its
     * first scene on this thread, and the log then shows whether the load
     * finished (the next frame) or stopped there for good. */
    static u64 s_prev_tick;
    u64 tick_now = armGetSystemTick();
    if (s_prev_tick) {
      double gap = (double)armTicksToNs(tick_now - s_prev_tick) / 1e9;
      if (gap > 1.0)
        debugPrintf("[boot] frame %llu came %.1f s after the previous one\n",
                    (unsigned long long)(frames + 1), gap);
    }
    s_prev_tick = tick_now;
    dcr_boost_frame_begin();
    jboolean alive = U.render(g_jni_env, g_thiz);
    /* The engine can settle on a screen size of its own before it draws
     * (hardware 2026-11-23: glViewport 0,0 128x128 in a 1280x720 window, so
     * the picture sat in a corner). Its viewport says what it is really
     * drawing at: while that is far smaller than the window, hand it the
     * window size again. Bound, so a size the engine insists on costs a few
     * no-op calls and not a call every frame. */
    static int s_resizes;
    if (U.resize && s_resizes < 40) {
      int ew = 0, eh = 0;
      piv_engine_size(&ew, &eh);
      if (ew > 0 && eh > 0 && (ew * 2 < w || eh * 2 < h)) {
        U.resize(g_jni_env, g_thiz, w, h, w, h);
        if (++s_resizes <= 3)
          debugPrintf("[display] engine draws %dx%d in a %dx%d window -> nativeResize(%d, %d) again (frame %llu)\n",
                      ew, eh, w, h, w, h, (unsigned long long)(frames + 1));
      }
    }
    dcr_boost_frame_end(frames + 1);
    frames++;
    static int s_started;
    if (!s_started && (dcr_gl_frames() > 0 || frames >= 600)) {
      s_started = 1;
      dcr_boost_first_picture();
    }
    dcr_boost_launch_tick();
    g_frames_done = frames;
    if (frames % 60 == 0)
      log_console_update();
    /* The engine only writes its PlayerPrefs when it quits, so the save is
     * kept up to date here instead: a game closed from the HOME menu gets no
     * callback at all (hardware 2026-11-24). */
    piv_save_tick((unsigned long long)frames + 1);
    if (frames <= 3 || frames % 600 == 0) {
      static u64 last_tick;
      static unsigned long last_presented;
      u64 tick = armGetSystemTick();
      unsigned long presented = (unsigned long)dcr_gl_frames();
      double fps = last_tick ? (double)(presented - last_presented) * 1e9 /
                                   (double)armTicksToNs(tick - last_tick)
                             : 0.0;
      last_tick = tick;
      last_presented = presented;
      debugPrintf("[boot] frame %llu (alive=%d, presented %lu, %.1f fps)\n",
                  (unsigned long long)frames, alive, presented, fps);
      if (frames % 600 == 0) {
        dcr_boost_report();
        if (frames == 600 || frames % 3600 == 0)
          dcr_boost_cpu_report();
      }
    }
    if (frames == 3)
      log_set_quiet(1);
    else if (frames % 300 == 0)
      log_flush_ring();
    if (!alive && frames > 1) {
      debugPrintf("[boot] nativeRender reported the player finished\n");
      break;
    }
  }
  debugPrintf("[boot] leaving the frame loop after %llu frames\n", (unsigned long long)frames);
  log_set_quiet(0);
  log_flush_ring();
  piv_save_now(); /* everything the engine set this session, too */
  rt_applet_stop();
  if (U.pause) U.pause(g_jni_env, g_thiz);
  piv_audio_fmod_stop();
  if (U.done) U.done(g_jni_env, g_thiz);
  /* The game writes its PlayerPrefs on the way out (that is where the
   * session's progress comes from), so write the store once more now that it
   * has run its shutdown. */
  piv_prefs_flush();
  debugPrintf("[save] save flushed after the game's shutdown\n");
}
