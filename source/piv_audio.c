/* piv_audio.c -- FMOD's Android output, played through audout.
 *
 * Unity 4.3's FMOD has two Android outputs: OpenSL ES (dlopen of
 * libOpenSLES.so, which this port reports absent) and a Java one,
 * org.fmod.FMODAudioDevice, which it then uses. The APK's run() loop is:
 *
 *     rate  = fmodGetInfo(0); block = fmodGetInfo(1)          (frames)
 *     buf   = ByteBuffer.allocateDirect(block * 2 * 2)        (stereo s16)
 *     while (running)
 *         if (fmodGetInfo(3) == 1) { fmodProcess(buf); audioTrack.write(buf); }
 *
 * This file is that loop: FMODAudioDevice.start() (jni_android.c) starts a
 * thread that calls the two natives FMOD registered and writes the PCM to
 * audout, which paces it the way a blocking AudioTrack.write would. The output
 * device is 48 kHz stereo s16; any other FMOD rate is resampled linearly
 * (FMOD mixes at 24 kHz: see the end of these notes).
 *
 * LATENCY: three 1024-frame buffers (21.3 ms each) are queued at most, so a
 * sound is heard at most ~64 ms after FMOD mixed it (four, 85 ms, before);
 * the pump thread runs above the engine's threads and outside the GC's reach.
 * Every 3000 blocks the log carries the pump's own measurements: the rate FMOD
 * is being pulled at (should be FMOD's rate), underruns (audout ran dry) and
 * failed submits (retried, then dropped) -- a hardware log of 2026-09-24 had
 * the pull rate ~5% high, which these tell apart -- and the level of what
 * FMOD mixed since the last line: its peak, and how many samples hit full
 * scale (clipping: the mix is too loud).
 *
 * 24 kHz is FMOD Ex's own default mix rate on Android (the project's sample
 * rate setting is 0, "the platform's"), so phones mix at that rate too.
 *
 * audout's buffer descriptor is an IPC structure with 64-bit fields for every
 * client (Ryujinx and the audio server both read it that way), while libnx32's
 * AudioOutBuffer has 32-bit pointers. So append / get-released are issued here
 * with the right layout rather than through libnx32's wrappers. MIT.
 */
#include <malloc.h>
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <switch.h>

#include "bionic_io.h"
#include "piv_audio.h"

/* piv_boot.c: frames finished so far (0 while the first nativeRender runs). */
uint64_t dcr_boot_frames(void);
/* bionic_pthread.c: the raw registry and pause-lock words (0 = free). */
void b_lock_words(uint32_t *reg, uint32_t *pause);
/* bionic_pthread.c: the main thread's last futex wait. */
extern volatile uint32_t b_main_wait_addr, b_main_wait_val, b_main_wait_from, b_main_wait_eng, b_main_wait_mx_eng;
extern volatile uint32_t b_main_wait_cond_addr;
extern volatile uint32_t b_main_wait_mx_raw, b_main_wait_mx_owner, b_main_wait_mx_lock_eng;
extern volatile uint32_t b_main_wait_mx_word;
extern volatile uint32_t b_cond_wakes, b_cond_slices, b_sem_wakes, b_sem_slices;
extern volatile uint32_t b_cond_signal_eng, b_cond_bcast_eng;
void b_evt_dump(void);
void b_sem_notes_dump(void);
const char *dcr_addr_name(uint32_t a, char *buf, size_t cap);
/* piv_mono.c: the GC bridge's state. */
void piv_mono_stats(uint32_t *stop, unsigned long *susp, unsigned long *rest, unsigned long *retry,
                    unsigned long *unknown);
#include "piv_jni_unity.h"
#include "so_util.h"
#include "util.h"
#include "watchdog.h"

/* dcr_addr_name writes into a caller-supplied buffer; the stall reporter uses a
 * small one-shot helper that returns a pointer to a static buffer (not used
 * under any lock). */
static const char *dcr_addr_name_tmp(uint32_t a) {
  static char buf[64];
  dcr_addr_name(a, buf, sizeof buf);
  return buf;
}

extern so_module unity_mod;

typedef struct {
  u64 next, buffer, buffer_size, data_size, data_offset;
} AoBuf;
_Static_assert(sizeof(AoBuf) == 0x28, "audout buffer descriptor");

#define NBUF 3
#define FRAMES_PER_BUF 1024              /* 1024 * 4 bytes = one 0x1000 page */
#define BUF_BYTES (FRAMES_PER_BUF * 4)

static AoBuf g_bufs[NBUF] __attribute__((aligned(16)));
static int16_t *g_pcm[NBUF];
static int g_queued[NBUF];
static int g_ao_ready;
static u32 g_out_rate = 48000;

static Result ao_append(AoBuf *b) {
  u64 tag = (u64)(uintptr_t)b;
  const bool auto_ = hosversionAtLeast(3, 0, 0);
  return serviceDispatchIn(audoutGetServiceSession_AudioOut(), auto_ ? 7 : 3, tag,
                           .buffer_attrs = {auto_ ? (SfBufferAttr_HipcAutoSelect | SfBufferAttr_In)
                                                  : (SfBufferAttr_HipcMapAlias | SfBufferAttr_In)},
                           .buffers = {{b, sizeof(*b)}});
}

static Result ao_released(u64 *tags, u32 max, u32 *count) {
  const bool auto_ = hosversionAtLeast(3, 0, 0);
  return serviceDispatchOut(audoutGetServiceSession_AudioOut(), auto_ ? 8 : 5, *count,
                            .buffer_attrs = {auto_ ? (SfBufferAttr_HipcAutoSelect | SfBufferAttr_Out)
                                                   : (SfBufferAttr_HipcMapAlias | SfBufferAttr_Out)},
                            .buffers = {{tags, max * sizeof(u64)}});
}

/* Mark the buffers the audio server has finished with as free again. */
static void reap(void) {
  u64 tags[NBUF] = {0};
  u32 n = 0;
  if (R_SUCCEEDED(ao_released(tags, NBUF, &n)))
    for (u32 k = 0; k < n && k < NBUF; k++)
      for (int i = 0; i < NBUF; i++)
        if (tags[k] == (u64)(uintptr_t)&g_bufs[i])
          g_queued[i] = 0;
}

/* Index of a free buffer (reaping only when none is), or -1. */
static int free_buffer(void) {
  for (int pass = 0; pass < 2; pass++) {
    for (int i = 0; i < NBUF; i++)
      if (!g_queued[i])
        return i;
    reap();
  }
  return -1;
}

int piv_audio_open(void) {
  if (g_ao_ready)
    return 0;
  Result rc = audoutInitialize();
  if (R_FAILED(rc)) {
    debugPrintf("[audio] audoutInitialize failed 0x%x\n", rc);
    return -1;
  }
  rc = audoutStartAudioOut();
  if (R_FAILED(rc)) {
    debugPrintf("[audio] audoutStartAudioOut failed 0x%x\n", rc);
    audoutExit();
    return -1;
  }
  g_out_rate = audoutGetSampleRate() ? audoutGetSampleRate() : 48000;
  for (int i = 0; i < NBUF; i++) {
    g_pcm[i] = memalign(0x1000, BUF_BYTES);
    if (!g_pcm[i])
      return -1;
    memset(g_pcm[i], 0, BUF_BYTES);
    g_bufs[i].buffer = (u64)(uintptr_t)g_pcm[i];
    g_bufs[i].buffer_size = BUF_BYTES;
    g_bufs[i].data_size = BUF_BYTES;
  }
  g_ao_ready = 1;
  debugPrintf("[audio] audout open: %u Hz, %u ch\n", (unsigned)g_out_rate,
              (unsigned)audoutGetChannelCount());
  return 0;
}

static unsigned long g_underruns, g_append_fails, g_dropped, g_submits;

/* Queue one full buffer of 48 kHz stereo s16; blocks while all are in use. */
static void submit(const int16_t *frames) {
  int i;
  reap();
  int queued = 0;
  for (int k = 0; k < NBUF; k++)
    queued += g_queued[k];
  if (!queued && g_submits > NBUF)
    g_underruns++; /* audout had nothing left to play */
  while ((i = free_buffer()) < 0)
    svcSleepThread(2000000ll);
  memcpy(g_pcm[i], frames, BUF_BYTES);
  armDCacheFlush(g_pcm[i], BUF_BYTES);
  g_bufs[i].data_size = BUF_BYTES;
  g_bufs[i].data_offset = 0;
  for (int attempt = 0; attempt < 5; attempt++) {
    Result rc = ao_append(&g_bufs[i]);
    if (R_SUCCEEDED(rc)) {
      g_queued[i] = 1;
      g_submits++;
      return;
    }
    if (g_append_fails++ < 3)
      debugPrintf("[audio] audout append failed 0x%x (retrying)\n", (unsigned)rc);
    svcSleepThread(2000000ll);
    reap();
  }
  g_dropped++;
}

/* ------------------------------------------------------------- FMOD pump */
typedef jint (*fn_getinfo)(void *env, void *thiz, jint which);
typedef jint (*fn_process)(void *env, void *thiz, void *bytebuffer);

static Thread g_thread;
static volatile int g_run;
static JObj *g_device;

static void pump(void *arg) {
  fn_getinfo getinfo = (fn_getinfo)jni_native("org/fmod/FMODAudioDevice", "fmodGetInfo");
  fn_process process = (fn_process)jni_native("org/fmod/FMODAudioDevice", "fmodProcess");
  /* Unity 4.3 exports the FMOD device entry points instead of registering
   * them through JNI_OnLoad; fall back to the symbols. */
  if (!getinfo)
    getinfo = (fn_getinfo)so_try_find_addr_rx(&unity_mod,
                                              "Java_org_fmod_FMODAudioDevice_fmodGetInfo");
  if (!process)
    process = (fn_process)so_try_find_addr_rx(&unity_mod,
                                              "Java_org_fmod_FMODAudioDevice_fmodProcess");
  if (!getinfo || !process || piv_audio_open() != 0) {
    debugPrintf("[audio] FMOD pump not started (natives %p %p)\n", (void *)getinfo, (void *)process);
    return;
  }
  JObj *bb = NULL;
  int16_t *blk = NULL;
  int rate = 0, frames = 0;
  static int16_t out[FRAMES_PER_BUF * 2];
  int out_n = 0;
  double pos = 0.0; /* resampler read position within the current block */
  int16_t prev[2] = {0, 0};
  unsigned long blocks = 0;
  u64 t_first = 0;
  int peak = 0;
  unsigned long full = 0;
  u64 mix_ticks = 0, mix_max = 0; /* FMOD's own mixing time, per report */

  while (g_run) {
    /* While the engine's first frame is pending, say every 5 s how much the
     * runtime has read and how long it spent reading: on hardware the main
     * thread has sat in the loader with 0.6 % CPU, and only the read counters
     * can tell a slow card from a wait on a lock. The first 24 lines (2 min). */
    static u64 s_next_report;
    static int s_reports;
    {
      u64 now = armGetSystemTick();
      if (!s_next_report)
        s_next_report = now + armNsToTicks(5000000000ull);
      else if (now >= s_next_report && s_reports < 24) {
        uint64_t calls = 0, bytes = 0, ticks = 0;
        dcr_io_read_stats(&calls, &bytes, &ticks);
        s_reports++;
        s_next_report = now + armNsToTicks(5000000000ull);
        uint32_t stop = 0, reg = 0, pause = 0;
        unsigned long susp = 0, rest = 0, retry = 0, unk = 0;
        piv_mono_stats(&stop, &susp, &rest, &retry, &unk);
        b_lock_words(&reg, &pause);
        char w1[128] = "?";
        uint32_t addr = b_main_wait_addr, val = b_main_wait_val;
        uint32_t cond_addr = b_main_wait_cond_addr;
        if (addr) {
          char e[64] = "?";
          dcr_addr_name(b_main_wait_eng, e, sizeof e);
          dcr_addr_name(b_main_wait_from, w1, sizeof w1);
          size_t used = strlen(w1);
          snprintf(w1 + used, sizeof w1 - used, " <- %s", e);
        }
        uint32_t mx_raw = b_main_wait_mx_raw;
        uint32_t mx_owner = b_main_wait_mx_owner;
        uint32_t mx_lock_eng = b_main_wait_mx_lock_eng;
        uint32_t mx_word = b_main_wait_mx_word;
        if (addr && mx_raw) {
          if (mx_lock_eng) {
            char mx_name[64] = "?";
            dcr_addr_name(mx_lock_eng, mx_name, sizeof mx_name);
            debugPrintf("[stall]   paired mutex: 0x%08lx word 0x%08lx owner 0x%08lx, last locked by %s\n",
                        (unsigned long)mx_raw, (unsigned long)mx_word, (unsigned long)mx_owner,
                        mx_name);
          } else {
            debugPrintf("[stall]   paired mutex: 0x%08lx word 0x%08lx owner 0x%08lx (never locked through "
                        "the bionic shims)\n",
                        (unsigned long)mx_raw, (unsigned long)mx_word, (unsigned long)mx_owner);
          }
        }
        char sig[128] = "?";
        uint32_t sig_eng = b_cond_signal_eng;
        if (!sig_eng)
          sig_eng = b_cond_bcast_eng;
        if (sig_eng) {
          dcr_addr_name(sig_eng, sig, sizeof sig);
          debugPrintf("[stall]   engine cond signaller (last signal/unsafe-bcast caller): %s\n", sig);
        }
        debugPrintf("[stall] %d s: frames %llu, reads %llu calls %llu MB, %llu ms in reads, "
                    "gc stop %lu susp %lu rest %lu unk %lu, locks reg 0x%08lx pause 0x%08lx, "
                    "cond w %lu s %lu, sem w %lu s %lu, "
                    "main wait 0x%08lx val 0x%08lx from %s (condvar 0x%08lx %s)%s%s\n",
                    s_reports * 5, (unsigned long long)dcr_boot_frames(),
                    (unsigned long long)calls, (unsigned long long)(bytes >> 20),
                    (unsigned long long)(armTicksToNs(ticks) / 1000000ull), (unsigned long)stop,
                    susp, rest, unk, (unsigned long)reg, (unsigned long)pause,
                    (unsigned long)b_cond_wakes, (unsigned long)b_cond_slices,
                    (unsigned long)b_sem_wakes, (unsigned long)b_sem_slices,
                    (unsigned long)addr, (unsigned long)val, w1,
                    cond_addr ? (unsigned long)cond_addr : 0u,
                    cond_addr ? dcr_addr_name_tmp(cond_addr) : "(none)",
                    cond_addr && cond_addr != addr ? " [different-from-wait-word]" : "",
                    dcr_boot_frames() ? " (running)" : " (no frame yet)");
        /* The main thread's wait is not the whole story: the thread that should
         * complete the handshake is the one that is silent, so name every
         * registered thread at 5 s and 20 s (the hang report needs 10 s of no
         * frames, and a log copied before then ended right at the stall). */
        if (s_reports == 1 || s_reports == 4)
          rt_watchdog_thread_dump(s_reports == 1 ? "5 s into the stall" : "20 s into the stall");
        if (s_reports == 2) { /* once, at 10 s */
          b_evt_dump();         /* the handshakes leading here */
          b_sem_notes_dump();   /* and the sems the workers parked on */
        }
      }
    }
    if (getinfo(g_jni_env, g_device, 3) != 1) {
      svcSleepThread(10000000ll);
      continue;
    }
    if (!bb) {
      rate = getinfo(g_jni_env, g_device, 0);
      frames = getinfo(g_jni_env, g_device, 1);
      if (rate < 8000 || rate > 192000 || frames <= 0 || frames > 65536) {
        debugPrintf("[audio] FMOD reports rate %d, block %d: not usable\n", rate, frames);
        svcSleepThread(100000000ll);
        continue;
      }
      blk = memalign(64, (size_t)frames * 4);
      bb = jni_new("java/nio/DirectByteBuffer");
      bb->p = blk;
      bb->v[0] = frames * 4;
      debugPrintf("[audio] FMOD output: %d Hz, %d-frame blocks -> %u Hz\n", rate, frames,
                  (unsigned)g_out_rate);
    }
    u64 m0 = armGetSystemTick();
    process(g_jni_env, g_device, bb);
    u64 m1 = armGetSystemTick() - m0;
    mix_ticks += m1;
    if (m1 > mix_max)
      mix_max = m1;
    blocks++;
    for (int k = 0; k < frames * 2; k++) {
      int v = blk[k] < 0 ? -(int)blk[k] : blk[k];
      if (v > peak)
        peak = v;
      full += v >= 32767;
    }
    if (blocks == 1) {
      t_first = armGetSystemTick();
      debugPrintf("[audio] first FMOD block mixed\n");
    } else if (blocks % 3000 == 0) {
      /* blocks after the first, over the time since it: FMOD's pull rate */
      double secs = (double)armTicksToNs(armGetSystemTick() - t_first) / 1e9;
      debugPrintf("[audio] %lu FMOD blocks mixed; pulled at %.0f Hz over %.0f s (FMOD rate %d); "
                  "%lu underruns, %lu failed submits (%lu dropped); output peak %.1f dBFS, %lu samples "
                  "at full scale; mixing took %.2f ms a block on average, %.2f at most (of %.1f)\n",
                  blocks, secs > 0 ? (double)(blocks - 1) * frames / secs : 0.0, secs, rate,
                  g_underruns, g_append_fails, g_dropped, peak ? 20.0 * log10((double)peak / 32768.0) : -99.0,
                  full, (double)armTicksToNs(mix_ticks) / 3000.0 / 1e6, (double)armTicksToNs(mix_max) / 1e6,
                  1000.0 * frames / rate);
      peak = 0;
      full = 0;
      mix_ticks = mix_max = 0;
    }

    /* Linear resampling across block boundaries: index -1 is the previous
     * block's last frame, so pos runs over [-1, frames - 1). */
    const double step = (double)rate / (double)g_out_rate;
    while (pos < (double)(frames - 1)) {
      int i0 = (int)floor(pos);
      double t = pos - (double)i0;
      const int16_t *a = i0 < 0 ? prev : &blk[i0 * 2];
      const int16_t *b2 = &blk[(i0 + 1) * 2];
      out[out_n * 2] = (int16_t)((double)a[0] + (double)(b2[0] - a[0]) * t);
      out[out_n * 2 + 1] = (int16_t)((double)a[1] + (double)(b2[1] - a[1]) * t);
      if (++out_n == FRAMES_PER_BUF) {
        submit(out);
        out_n = 0;
      }
      pos += step;
    }
    pos -= (double)frames;
    prev[0] = blk[(frames - 1) * 2];
    prev[1] = blk[(frames - 1) * 2 + 1];
  }
  if (bb)
    jni_release(bb);
  free(blk);
}

void piv_audio_fmod_start(JObj *device) {
  if (g_run)
    return;
  g_device = jni_retain(device);
  g_run = 1;
  /* Above the engine's workers: an audio underrun is heard, a late frame is not. */
  Result rc = threadCreate(&g_thread, pump, NULL, NULL, 0x10000, 0x2A, -2);
  if (R_SUCCEEDED(rc))
    rc = threadStart(&g_thread);
  if (R_FAILED(rc)) {
    g_run = 0;
    debugPrintf("[audio] pump thread failed 0x%x\n", rc);
    return;
  }
  debugPrintf("[audio] FMODAudioDevice.start(): pump running\n");
}

void piv_audio_fmod_stop(void) {
  if (!g_run)
    return;
  g_run = 0;
  threadWaitForExit(&g_thread);
  threadClose(&g_thread);
  jni_release(g_device);
  g_device = NULL;
  debugPrintf("[audio] FMODAudioDevice.stop()\n");
}

int piv_audio_fmod_running(void) { return g_run; }
