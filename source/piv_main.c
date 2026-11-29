/* piv_main.c -- Pivvot's part of the boot (the runtime's main.c runs the
 * rest: runtime/source/main.c).
 *
 * port_load() goes from the APK to the game's first code: setup, the three
 * Unity 4 modules loaded and bound, and the JIT arena reserved before any
 * managed code runs. port_run() runs the constructors in Android's order and
 * then the player. MIT.
 */
#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>

#include "bionic_pthread.h"
#include "config.h"
#include "dcr_path.h"
#include "exc_handler.h"
#include "dcr_setup.h"
#include "emu_fixups.h"
#include "error.h"
#include "imports.h"
#include "jit_arena.h"
#include "piv_audio.h"
#include "piv_config.h"
#include "rt_boot.h"
#include "rt_cfg.h"
#include "rt_window.h"
#include "so_util.h"
#include "util.h"

so_module main_mod, unity_mod, mono_mod;

void piv_boot_run(void);       /* piv_boot.c */
int piv_mono_install(void);    /* piv_mono.c: the Boehm GC bridge */

/* jit_arena.c asks its log aid whether to dump JIT code; this port does not
 * have that debug feature. */
int dcr_jitlog_on(void) { return 0; }

/* Emulator: a jump into JIT memory Mono never wrote (jit_arena.c fills it with
 * calls to a stub that lands here), so execution that runs off the end of
 * Mono's code -- zero words decode as `andeq r0, r0, r0` and slide on -- stops
 * at the first free arena page and reports its stack. regs: r0-r12 and lr as
 * pushed; the stray address is lr - 4, and the stack pointer at the jump is
 * just above them. No locks. */
void dcr_emu_stray(uint32_t *regs) {
  char buf[400];
  const uint32_t sp = (uint32_t)(uintptr_t)(regs + 14);
  int n = snprintf(buf, sizeof buf, "[jit] STRAY JUMP into unwritten JIT memory at %08lx (thread 0x%x): "
                   "r0 %08lx r1 %08lx r2 %08lx r3 %08lx r4 %08lx r11 %08lx r12 %08lx sp %08lx",
                   (unsigned long)(regs[13] - 4), (unsigned)threadGetCurHandle(), (unsigned long)regs[0],
                   (unsigned long)regs[1], (unsigned long)regs[2], (unsigned long)regs[3], (unsigned long)regs[4],
                   (unsigned long)regs[11], (unsigned long)regs[12], (unsigned long)sp);
  if (n > 0)
    svcOutputDebugString(buf, (size_t)n);
  BThread *t = b_thread_self();
  if (t && t->stack_base) {
    const uint32_t lo = (uint32_t)(uintptr_t)t->stack_base;
    const uint32_t hi = lo + (uint32_t)t->stack_size;
    if (sp >= lo && sp < hi) {
      char path[512];
      snprintf(path, sizeof path, "%s/stack_stray.bin", dcr_game_root());
      FILE *f = fopen(path, "wb");
      if (f) {
        extern char _start[];
        const uint32_t hdr[8] = {0x53524344u, hi, sp, (uint32_t)(uintptr_t)_start,
                                 (uint32_t)(uintptr_t)main_mod.load_virtbase,
                                 (uint32_t)(uintptr_t)unity_mod.load_virtbase,
                                 (uint32_t)(uintptr_t)mono_mod.load_virtbase, regs[13] - 4};
        fwrite(hdr, 4, 8, f);
        fwrite((const void *)(uintptr_t)sp, 1, dcr_readable(sp, hi - sp), f);
        fclose(f);
      }
    }
  }
  svcOutputDebugString("[jit] stray-jump report written; this thread stops here", 55);
  for (;;)
    svcSleepThread(1000000000ll);
}

/* The runtime's main.c calls this before the game starts. Our audio is FMOD's
 * Java output played through audout (piv_audio.c), so open audout here once
 * and let the pump reuse it; the silence self-test is not run. */
void port_audio_selftest(void) {
  if (piv_config()->audio)
    piv_audio_open();
}

void port_report_boot(void) {
  debugPrintf("[boot] Pivvot 1.53, Unity %s, Mono, armeabi-v7a\n", PIV_UNITY);
  debugPrintf("[boot] game data: %s (read from the APK), native libraries from lib/armeabi-v7a/\n",
              PIV_DATA_DIR);
}

const char *port_apk_help(void) {
  return "Copy the APK of your own Pivvot 1.53 (package com.whitakr.Pivvot,\n"
         "armeabi-v7a) into that folder, under any name: the game reads its\n"
         "data from it, and its libraries are unpacked from it on the first\n"
         "launch.";
}

/* ----------------------------------------------------------------- modules */
static uint32_t *g_emu_pool;

static int load_module(so_module *mod, const char *name) {
  char path[512];
  snprintf(path, sizeof path, "%s/%s", dcr_game_root(), name);
  void *base = NULL;
  size_t max = PORT_SO_REGION_BYTES;
  /* EMULATOR ONLY: Ryujinx's A32 decoder needs instruction stubs behind the
   * module, inside branch range. The pool is unused on hardware. */
  if (dcr_is_emulator() && mod == &unity_mod &&
      (base = memalign(0x1000, PORT_SO_REGION_BYTES)) != NULL)
    max = PORT_SO_REGION_BYTES - PIV_EMU_POOL_BYTES;
  int rc = so_load(mod, path, base, max);
  if (rc < 0) {
    const char *why = rc == -1 ? "cannot open it, or it is not a 32-bit ARM ELF"
                     : rc == -2 ? "out of memory"
                     : rc == -3 ? "larger than PORT_SO_REGION_BYTES"
                     : rc == -4 ? "too many program headers"
                                : "?";
    debugPrintf("[boot] so_load(%s) failed rc=%d: %s\n", path, rc, why);
    return -1;
  }
  if (base) {
    g_emu_pool = (uint32_t *)((uint8_t *)base + mod->load_size);
    memset(g_emu_pool, 0, PIV_EMU_POOL_BYTES);
  }
  so_relocate(mod);
  return 0;
}

static void resolve_module(so_module *mod, const char *name) {
  int missing = so_resolve(mod, dcr_imports, dcr_imports_count, 1);
  debugPrintf("[boot] %-12s %6u KB  staged %p -> code %p  (%d unresolved imports)\n", name,
              (unsigned)(mod->load_size >> 10), mod->load_base, mod->load_virtbase, missing);
}

/* What gets traced: the APK file itself, not the files inside it. The runtime's
 * default traces anything containing ".apk", and every asset this engine probes
 * is a path under .../base.apk/assets/bin/Data/...; each traced call is one
 * debug.log line, and debugPrintf flushes each line to the SD card. Start-up
 * traced hundreds of them and the first load crawled (hardware, 2026-11-19: the
 * splash sat for over 10 s with the loading thread mostly waiting, not busy). */
int dcr_path_traced(const char *p) {
  if (!p)
    return 0;
  const char *apk = strstr(p, ".apk");
  return apk && !strchr(apk + 4, '/');
}

int port_load(const char *apk) {
  /* config.ini's resolution "auto" is resolved in dcr_config_load, which runs
   * before the applet message loop is up. appletGetOperationMode() can still
   * answer Handheld on a docked console at that point, and a 720p swapchain in
   * a 1080p layer is drawn 1:1 in the lower-left corner instead of filling the
   * screen (hardware, 2026-11-19: splash screen at 2/3 size, bottom-left). Ask
   * again here, once the applet is running, and follow the answer. */
  const char *res = rt_config_get("display", "resolution");
  if (res && !strcasecmp(res, "auto")) {
    int docked = appletGetOperationMode() == AppletOperationMode_Console;
    /* 1920x1080 in both modes. On hardware (2026-11-19) a 1280x720 window was
     * confirmed by nwindowGetDimensions and the picture still came out at 2/3
     * size in the lower-left corner: the layer the window is composited into
     * is 1080p on this console, and a smaller window is placed 1:1 in it. The
     * console downscales 1080p to the 720p panel by itself. */
    int h = 1080;
    dcr_window_set_size(h * 16 / 9, h);
    debugPrintf("[display] auto -> %dx%d forced (docked %s; config.ini says auto, was %dx%d)\n",
                h * 16 / 9, h, docked ? "yes" : "no", rt_config()->res_w, rt_config()->res_h);
  } else {
    int w = 0, h = 0;
    dcr_window_size(&w, &h);
    debugPrintf("[display] %dx%d (resolution = %s)\n", w, h, res ? res : "?");
  }

  dcr_setup_from_apk(apk);
  if (load_module(&main_mod, PIV_LIB_MAIN) < 0 || load_module(&unity_mod, PIV_LIB_UNITY) < 0 ||
      load_module(&mono_mod, PIV_LIB_MONO) < 0)
    fatal_error("Could not load the game libraries from %s.\n\n"
                "They are unpacked from the APK (lib/armeabi-v7a/) on launch: delete\n"
                "libmain.so, libunity.so, libmono.so and .setup there to unpack them again.",
                dcr_game_root());

  /* Unity 4.3's libunity carries libgcc's linux-atomic.c: its __sync_* jump to
   * the Linux kernel's user-helper page through literal pools (0xffff0fc0
   * __kuser_cmpxchg, 0xffff0fa0 __kuser_memory_barrier). Horizon has nothing
   * at 0xffff0000, so the first one was an instruction abort at pc 0xffff0fc0
   * inside initJni (hardware, 2026-11-19). Point the literals at kuser.S; this
   * has to happen before so_finalize, while the image is still writable. */
  so_fix_kuser_helpers(&main_mod);
  so_fix_kuser_helpers(&unity_mod);
  so_fix_kuser_helpers(&mono_mod);

  /* Unity 4's libunity imports libmono directly (DT_NEEDED libmono.so), so
   * bind once every module is loaded. */
  resolve_module(&main_mod, PIV_LIB_MAIN);
  resolve_module(&unity_mod, PIV_LIB_UNITY);
  resolve_module(&mono_mod, PIV_LIB_MONO);
  if (dcr_is_emulator()) {
    if (g_emu_pool)
      dcr_emu_fix_module(&unity_mod, g_emu_pool, PIV_EMU_POOL_BYTES / 4);
    dcr_emu_fix_self();
  }

  so_finalize(&main_mod);
  so_finalize(&unity_mod);
  so_finalize(&mono_mod);
  so_flush_caches(&main_mod);
  so_flush_caches(&unity_mod);
  so_flush_caches(&mono_mod);
  debugPrintf("[boot] modules mapped RX/RW\n");

  /* Mono's code manager maps RWX memory; Horizon has no such mapping. The
   * arena gives it RX and RW views of the same pages (jit_arena.c). It must
   * exist before libmono's constructors run. */
  if (jit_arena_init() != 0)
    fatal_error("Could not reserve executable memory for Mono's JIT.");

  /* Mono's Boehm collector stops the world with tkill(tid, 30), which Horizon
   * does not deliver: the bridge answers those signals for the threads, and
   * must be in place before libmono's constructors start the runtime. */
  piv_mono_install();
  return 0;
}

/* Android runs a library's constructors when it is loaded: libmain first
 * (System.loadLibrary), then libunity (dlopen from libmain), then libmono
 * (dlopen from libunity during player start-up). */
void port_run(void) {
  so_execute_init_array(&main_mod);
  so_execute_init_array(&unity_mod);
  so_execute_init_array(&mono_mod);
  debugPrintf("[boot] module constructors done\n");
  piv_boot_run();
}
