/* piv_mono.c -- Mono's Boehm collector needs a stop-the-world Horizon does not
 * have.
 *
 * Unity 4.3's libmono stops every other thread by tkill(tid, 30) and restarts
 * them with tkill(tid, 24). Each thread's signal handler records its stack
 * pointer, acknowledges on GC_suspend_ack_sem and sleeps in sigsuspend until
 * the restart signal. Horizon delivers no signals to other threads, so the
 * collector waits forever for acknowledgements and the first collection -- in
 * initJni/first frame -- never returns: the screen stayed black with no crash
 * (hardware, 2026-11-19, "signal 30 to tid 1002 dropped", main thread inside
 * mono_gc_collect).
 *
 * So the handler's work is done FOR the thread, from the collector, exactly as
 * the handler in this libmono does it. The offsets below were read out of that
 * handler with the example's tools/offsets/derive_offsets.py plus its own
 * disassembly (GC_suspend_handler at 0x2e0560 calls pthread_self, then
 * GC_lookup_thread at 0x2df18c; each offset carries the function's first four
 * words as a guard, verified before use):
 *
 *   suspend (30):  if me->stop_info.last_stop_count == GC_stop_count: done
 *                  (a retry for a thread already stopped); otherwise pause the
 *                  thread (svcSetThreadActivity), read its registers
 *                  (svcGetThreadContext3), push r0-r12 and lr below its sp so
 *                  the conservative scan sees them, publish that as
 *                  me->stop_info.stack_ptr, set last_stop_count, post ack.
 *   restart (24):  me->stop_info.signal = 24, resume the thread, post ack
 *                  (GC_restart_all waits for one ack per thread).
 *
 * Nothing in this path logs or allocates: another thread may be paused while
 * holding the log's or the allocator's lock.
 *
 * The cache-maintenance half of Mono's OS needs (mono_arch_flush_icache's
 * inline `svc 0`, r7 = 0xF0002) is already handled by dcr_exc_mono.c, so it is
 * not duplicated here. MIT.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>

#include "bionic_pthread.h"
#include "imports.h"
#include "so_util.h"
#include "util.h"

extern so_module mono_mod;

/* libmono.so (Pivvot 1.53, Unity 4.3.4f1, armeabi-v7a) */
#define PIV_MONO_RVA_SuspendHandler 0x002e0560u
static const uint32_t PIV_GUARD_SuspendHandler[4] = {0xe92d4810u, 0xe28db008u, 0xe24dd01cu, 0xe59f4118u};
#define PIV_MONO_RVA_LookupThread   0x002df18cu
static const uint32_t PIV_GUARD_LookupThread[4] = {0xe92d4810u, 0xe28db008u, 0xe24dd014u, 0xe59f305cu};

/* GOT slots the handler loads: they hold &GC_stop_count and
 * &GC_suspend_ack_sem (0x3dcec0 and 0x3dcec4). */
#define PIV_MONO_GOT_StopCount      0x003b8ba4u
#define PIV_MONO_GOT_AckSem         0x003b8d38u

/* GC_thread->stop_info fields, read off the handler's own accesses. */
#define PIV_GCT_SIGNAL              0x0cu
#define PIV_GCT_LAST_STOP           0x10u
#define PIV_GCT_STACK_PTR           0x14u

#define PIV_GC_SUSPEND_SIG          30
#define PIV_GC_RESTART_SIG          24

typedef void *(*fn_lookup)(void *pthread_id);
typedef int (*fn_sem_post)(void *sem);

static fn_lookup g_lookup;
static fn_sem_post g_sem_post;
static volatile uint32_t *g_stop_count;
static void *g_ack_sem;
static int g_ready;

static volatile uint32_t g_n_suspend, g_n_restart, g_n_retry, g_n_ctx_fail, g_n_unknown;

static uintptr_t mono_base(void) { return (uintptr_t)mono_mod.load_virtbase; }

static int guard_ok(uint32_t rva, const uint32_t *want) {
  const volatile uint32_t *p = (const volatile uint32_t *)(mono_base() + rva);
  return p[0] == want[0] && p[1] == want[1] && p[2] == want[2] && p[3] == want[3];
}

/* svcGetThreadContext3 with the kernel's own 0x320-byte ThreadContext. For an
 * AArch32 thread the kernel fills r[0..14] (sp = r[13], lr = r[14]). */
typedef struct {
  uint64_t r[29];
  uint64_t fp, lr, sp, pc;
  uint32_t psr, _pad;
  uint8_t v[32][16];
  uint32_t fpcr, fpsr;
  uint64_t tpidr;
} KThreadContext;
_Static_assert(sizeof(KThreadContext) == 0x320, "kernel ThreadContext is 0x320 bytes");

static Result get_thread_context(KThreadContext *ctx, Handle h) {
  register uint32_t r0 __asm__("r0") = (uint32_t)(uintptr_t)ctx;
  register uint32_t r1 __asm__("r1") = h;
  /* The 32-bit SVC ABI returns with r1-r3 zeroed: they must be clobbers. */
  __asm__ volatile("svc 0x33" : "+r"(r0), "+r"(r1) : : "r2", "r3", "r12", "lr", "memory");
  return r0;
}

/* Between so_finalize (the image is at its final address, GOT readable) and
 * so_execute_init_array (Mono's constructors). */
int piv_mono_install(void) {
  int handler_ok = guard_ok(PIV_MONO_RVA_SuspendHandler, PIV_GUARD_SuspendHandler);
  int lookup_ok = guard_ok(PIV_MONO_RVA_LookupThread, PIV_GUARD_LookupThread);
  if (!handler_ok || !lookup_ok) {
    debugPrintf("[mono] GC bridge NOT armed: %s%s is not the expected code (the first collection will hang)\n",
                handler_ok ? "" : "GC_suspend_handler", lookup_ok ? "" : " GC_lookup_thread");
    return -1;
  }
  g_lookup = (fn_lookup)(mono_base() + PIV_MONO_RVA_LookupThread);
  g_stop_count = *(volatile uint32_t **)(mono_base() + PIV_MONO_GOT_StopCount);
  g_ack_sem = *(void **)(mono_base() + PIV_MONO_GOT_AckSem);
  g_sem_post = (fn_sem_post)dcr_import_lookup("sem_post");
  g_ready = g_sem_post && g_stop_count && g_ack_sem;
  debugPrintf("[mono] GC bridge %s (stop_count %p, ack sem %p)\n",
              g_ready ? "armed" : "NOT ARMED -- the first collection will hang",
              (void *)g_stop_count, g_ack_sem);
  return g_ready ? 0 : -1;
}

static int in_stack(const BThread *t, uintptr_t p) {
  uintptr_t lo = (uintptr_t)t->stack_base;
  return lo && p >= lo && p <= lo + t->stack_size;
}

static void gc_suspend(BThread *t) {
  uint8_t *me = g_lookup((void *)t);
  if (!me) {
    g_n_unknown++;
    return; /* not a Mono thread: the collector does not wait for it */
  }
  uint32_t stop = *g_stop_count;
  if (*(volatile uint32_t *)(me + PIV_GCT_LAST_STOP) == stop) {
    g_n_retry++;
    return;
  }
  KThreadContext ctx;
  uintptr_t sp = 0;
  b_pause_lock();
  svcSetThreadActivity(t->handle, ThreadActivity_Paused);
  t->gc_paused = 1;
  if (R_SUCCEEDED(get_thread_context(&ctx, t->handle)))
    sp = (uintptr_t)ctx.r[13];
  b_pause_unlock();
  if (!in_stack(t, sp)) {
    /* Unknown sp: scan the whole stack. Conservative, never unsafe. */
    g_n_ctx_fail++;
    *(void **)(me + PIV_GCT_STACK_PTR) = t->stack_base;
  } else {
    uint32_t *save = (uint32_t *)((sp - 16 * 4) & ~7u);
    for (int i = 0; i < 13; i++)
      save[i] = (uint32_t)ctx.r[i];
    save[13] = (uint32_t)ctx.r[14];
    *(void **)(me + PIV_GCT_STACK_PTR) = save;
  }
  *(volatile uint32_t *)(me + PIV_GCT_LAST_STOP) = stop;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  g_n_suspend++;
  g_sem_post(g_ack_sem);
}

static void gc_restart(BThread *t) {
  uint8_t *me = g_lookup((void *)t);
  if (me)
    *(volatile uint32_t *)(me + PIV_GCT_SIGNAL) = PIV_GC_RESTART_SIG;
  b_pause_lock();
  if (t->gc_paused) {
    t->gc_paused = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    svcSetThreadActivity(t->handle, ThreadActivity_Runnable);
  }
  b_pause_unlock();
  g_n_restart++;
  g_sem_post(g_ack_sem);
}

/* Called by bionic_signal.c for every tkill/pthread_kill. */
int port_gc_signal(BThread *t, int sig) {
  if (!g_ready || !t)
    return 0;
  if (sig == PIV_GC_SUSPEND_SIG) {
    gc_suspend(t);
    return 1;
  }
  if (sig == PIV_GC_RESTART_SIG) {
    gc_restart(t);
    return 1;
  }
  return 0;
}

/* For the boot monitor (piv_audio.c): is a collection in progress -- stop
 * non-zero means the collector is holding the world stopped -- and how much
 * suspending it has done. A stall with stop non-zero and no restarts is the
 * bridge, not the card. */
void piv_mono_stats(uint32_t *stop, unsigned long *susp, unsigned long *rest, unsigned long *retry,
                    unsigned long *unknown) {
  if (stop)
    *stop = g_stop_count ? *g_stop_count : 0;
  if (susp)
    *susp = g_n_suspend;
  if (rest)
    *rest = g_n_restart;
  if (retry)
    *retry = g_n_retry;
  if (unknown)
    *unknown = g_n_unknown;
}

void piv_mono_report(void) {
  if (!g_n_suspend && !g_n_unknown)
    return;
  debugPrintf("[mono] GC: %lu suspends, %lu restarts, %lu retries, %lu full-stack scans, %lu non-Mono threads\n",
              (unsigned long)g_n_suspend, (unsigned long)g_n_restart, (unsigned long)g_n_retry,
              (unsigned long)g_n_ctx_fail, (unsigned long)g_n_unknown);
}
