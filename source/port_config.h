/* port_config.h -- Pivvot's settings for the android32 runtime.
 *
 * Macros only: the runtime's C files, its assembly and the launcher read this
 * (runtime/source/rt_settings.h). What each setting does is next to its
 * default in the runtime. MIT.
 */
#ifndef PORT_CONFIG_H
#define PORT_CONFIG_H

/* ------------------------------------------------------------------ the game */
#define PORT_TITLE    "Pivvot"
#define PORT_NAME     "pivvot_nx"
#define PORT_PACKAGE  "com.whitakr.Pivvot"
#define PORT_BANNER   "pivvot_nx: Pivvot 1.53 (Unity 4.3.4f1 / Mono, armeabi-v7a)"
/* libmain + libunity + libmono: the highest p_vaddr+p_memsz are about 15.8 MB;
 * the reserve leaves room for a content update. */
#define PORT_SO_REGION_BYTES (32u * 1024 * 1024)

#define PORT_APK_DESC "Pivvot 1.53 (armeabi-v7a, com.whitakr.Pivvot)"
#define PORT_APK_ROLES                                                                         \
  {.what = "the game", .name = "game.apk", .package = "com.whitakr.Pivvot", .flags = RT_APK_ADOPT}
#define PORT_LAUNCHER_START_NOTE "(the first start unpacks the game's libraries from the APK)"

/* ------------------------------------------------------------------ libc */
#define RT_PROC_COMM  "pivvot"
/* Mono 4.3 has the explicit-null-checks option; without it a managed null
 * dereference depends on SIGSEGV, which Horizon does not deliver normally. */
#define RT_EXTRA_ENV  "MONO_DEBUG=explicit-null-checks"
#define RT_DL_HAS_OPENSLES 0 /* FMOD falls back to its Java AudioTrack output */

/* ------------------------------------------------------------------ JNI, NDK */
/* Unity 4.3 reaches a few Java singletons/builders through reflection even
 * when the game is offline; answer them the way a phone would. */
#define RT_JNI_UNHANDLED_INSTANCE_SINGLETON   1
#define RT_JNI_UNHANDLED_BUILDER_RETURNS_SELF 1
#define RT_LOOPER_MAIN_IMPLICIT               0

/* The port fixes libunity's emulator-hostile instructions itself, after all
 * three modules are loaded (piv_main.c); main.c must not do it first. */
#define RT_EMU_FIXUPS 0

/* Guest thread creation logging (the first 48). Off in a release build. */
#define RT_LOG_THREAD_CREATE 0

/* ------------------------------------------------------------------ frames */
#define RT_GL_SWAP_ENDS_FRAME 0 /* the frame is nativeRender (piv_boot.c) */
#define RT_MAIN_THREAD_NAME   "UnityMain"
#define RT_PAD_MAX_PLAYERS    1

/* ------------------------------------------------------------------ watchdog */
#define RT_WATCHDOG_PRIO 0x1C
#define RT_WATCHDOG_CORE 2
#define RT_WATCHDOG_BOOT 1

/* ------------------------------------------------------------------ files */
#define RT_MANIFEST_LOG_PREFIX "unity"

#endif /* PORT_CONFIG_H */
