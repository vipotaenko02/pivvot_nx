# pivvot_nx: notes

How this port works, and what Unity 4.3 needs that the Unity 5 example does
not. The player-facing page is [README.md](README.md).

## Layout

| Part | What it is |
| --- | --- |
| `source/piv_main.c` | `port_load()` / `port_run()`: setup, the three modules, constructors, then the player |
| `source/piv_boot.c` | the APK's Java side: Unity 4.3 lifecycle and the `nativeRender` frame loop |
| `source/piv_jni_unity.h`, `jni_android.c`, `jni_proxy.c`, `jni_www.c` | the JNI class handlers and Java proxies (from the example) |
| `source/piv_audio.c` | FMOD's Java `FMODAudioDevice` output through audout |
| `source/piv_input.c` | touchscreen and controller-as-taps |
| `source/piv_config.c` | `config.ini` on the runtime's INI engine |
| `source/piv_setup.c` | first launch: three libraries and `classes.txt` from the APK |
| `source/piv_compat.c` | NDK input and libc entry points Unity 4.3 imports |
| `source/piv_jit_mem.c` | Mono's `mmap` / `mprotect` / memory primitives into the JIT arena |
| `source/jit_arena.c` | RX/RW dual-view executable memory for Mono's JIT |
| `source/dcr_exc_mono.c` | JIT store emulation, Mono signal delivery, ARM `cacheflush` SVC |
| `source/imports.c`, `tools/imports_needed.txt` | generated import table for `libmain`, `libunity`, `libmono` |
| `runtime` | symlink to `../android32-release` (a submodule in an export) |
| `portlibs32` | symlink to `../mesa32` |

## The game

* Package `com.whitakr.Pivvot`, versionName `1.53`, versionCode `12`.
* Activity `com.unity3d.player.UnityPlayerNativeActivity`, landscape
  (`screenOrientation=6`), GLES 2.0.
* Unity **4.3.4f1**, Mono scripting backend, armeabi-v7a.
* `libmain.so` (29 KB), `libunity.so` (10.7 MB), `libmono.so` (3.9 MB).
* Data under `assets/bin/Data` (`mainData`, `sharedassets0.assets`, `Managed`).
* No OBB, `gles_mode=0`, no OpenSL imports; FMOD uses the Java AudioTrack
  path.

## Unity 4.3 vs the Unity 5 example

Unity 4.3's Android Java side is smaller than 5.6's:

| Step | Unity 4.3 | Unity 5.6 (example) |
| --- | --- | --- |
| load libmain | `System.loadLibrary("main")` | same |
| load engine | `NativeLoader.load(nativeLibraryDir)` | same |
| APK path | `nativeFile(getPackageCodePath())` | same |
| context | `initJni(Context)` | same |
| Java WWW | `nativeInitWWW(WWW.class)` | same |
| UnityWebRequest | not present | `nativeInitWebRequest` |
| surface | `nativeRecreateGfxState(Surface)` | `nativeRecreateGfxState(int, Surface)` |
| resize | `nativeResize(w, h, viewW, viewH)` | engine handles it |
| touch | `nativeSetTouchDeltaY(float)` | not present |
| render | `nativeRender()Z` | same |
| vsync | none (no `Choreographer`) | `Choreographer` + a vsync pump |

So `piv_boot.c` calls `nativeRecreateGfxState(surface)` with three JNI
arguments (env, thiz, surface), then `nativeResize` and
`nativeSetTouchDeltaY(0)`, resumes, and calls `nativeRender()` once per frame.
There is no vsync counter to raise: the engine's own `eglSwapBuffers` paces
the loop. `RT_GL_SWAP_ENDS_FRAME` is 0, so the port brackets frames with
`dcr_boost_frame_begin()` / `dcr_boost_frame_end()` around `nativeRender`.

## Natives

The DEX declares, and libunity registers, these `UnityPlayer` natives:

`initJni(Context)`, `nativeFile(String)`, `nativeInitWWW(Class)`,
`nativeSetDefaultDisplay(int)`, `nativeRecreateGfxState(Surface)`,
`nativeResize(int,int,int,int)`, `nativeSetTouchDeltaY(float)`,
`nativeRender()`, `nativePause()`, `nativeResume()`,
`nativeFocusChanged(boolean)`, `nativeDone()`, `nativeInjectEvent(InputEvent)`.

The ones the lifecycle requires are checked at boot; the rest are optional and
guarded. `nativeInjectEvent` is the input path (`piv_input.c`).

## Audio

Unity 4.3 exports the FMOD JNI entry points as symbols:

`Java_org_fmod_FMODAudioDevice_fmodGetInfo`,
`Java_org_fmod_FMODAudioDevice_fmodProcess`,
`..._fmodInitJni`, `..._fmodBlockStreaming`, `..._fmodUnblockStreaming`.

They are not necessarily in the runtime's `RegisterNatives` table, so
`piv_audio.c` looks them up with `jni_native()` first and then with
`so_try_find_addr_rx(&unity_mod, ...)`. The pump is the Java
`FMODAudioDevice.run()` loop: `fmodGetInfo(0/1)` for rate and block size,
`fmodProcess(ByteBuffer)` to mix, linear resampling to audout's 48 kHz, and
three 1024-frame buffers.

## JIT and signals

Mono's code manager maps code `PROT_READ|PROT_WRITE|PROT_EXEC`. Horizon has no
RWX application mappings, so `piv_jit_mem.c` sends `PROT_EXEC` mappings to
`jit_arena.c`, which hands out an RX address and keeps a writable alias.
`memcpy`/`memmove`/`memset` to the RX view go through the alias.

Two paths still write through the RX view directly:

1. Mono's `patch_code` stores (call/branch fixups, trampolines). These
   data-abort; `dcr_exc_mono.c` decodes the store, writes it to the RW alias
   and resumes after the instruction.
2. `mono_arch_flush_icache`. This Mono issues the ARM Linux `cacheflush`
   system call inline (`svc 0`, `r7 = 0xF0002`). `port_exception_hook()` now
   recognises that SVC (ARM and Thumb), cleans the range with
   `dcr_code_flush()` and resumes after it. Without this the first JIT method
   would run stale bytes.

The Boehm GC stop-the-world bridge lives in `source/piv_mono.c`. Unity 4.3's
collector suspends threads with `tkill(tid, 30)` and resumes them with
`tkill(tid, 24)`; Horizon delivers neither, so `mono_gc_collect` waited forever
for acks and the first frame never finished (hardware log, 2026-11-19: `signal
30 to tid 1002 dropped`, main thread inside `mono_gc_collect`). The bridge does
the handler's work from the collector's side: pause with
`svcSetThreadActivity`, `svcGetThreadContext3`, publish the stack pointer below
`sp` for the conservative scan, ack `GC_suspend_ack_sem`; restart writes 24
into `stop_info.signal`, resumes and acks.

The offsets were derived from this `libmono.so` rather than guessed:
`example/tools/offsets/derive_offsets.py` (with `pyelftools` and `capstone`)
found `GC_suspend_handler` at `0x2e0560` and the GOT slots, and its
disassembly gives `GC_lookup_thread` at `0x2df18c` (the call made right after
`pthread_self`) plus the three `stop_info` field offsets (`signal` 0xc,
`last_stop_count` 0x10, `stack_ptr` 0x14). Each site carries its first four
instruction words as a guard; a mismatch is a logged line, never a wild write.

## Import table

`tools/imports_from_readelf.py` makes `tools/imports_needed.txt` with
`readelf --dyn-syms`, because `gen_imports.py --libs` needs pyelftools. The
result for this APK: 433 imports, 430 bound to shims or passthrough, 3 weak
imports left NULL, 0 missing. The three undefined skinning helpers
(`_s_SkinVertices4Bones_*_VFP`) are not exported by any module of the APK;
they are bound to no-op stubs because Pivvot's 2D renderer never calls them.

## Input

Unity 4.3 uses `nativeInjectEvent`. The port builds `android/view/MotionEvent`
objects (`PivMotion`), with the getters served by `jni_android.c`, and injects
them on the engine thread. The touchscreen is 1:1 with the render size; the
controller is turned into taps: left/right quarters for the turn controls,
middle for confirm. This mapping is intentionally simple: the game is a
two-button touch game.

## Build and what is unverified

The tree follows the runtime's build exactly (`TARGET`, one NPDM program id,
`runtime/runtime.mk`). It **does** build: `pivvot_nx.nsp` (ARM 32-bit, `main`
and `main.npdm`) and `launcher/pivvot_nx.nro` are produced with devkitARM
16.1.0 and libnx32 built from `libnx32-master/` (its `prefix/lib/libnx.a`;
the tree has no `nx/lib/`). Nothing has run yet: the Unity 4.3 boot path, the
FMOD output and the Mono JIT are unverified at run time.

The build was done without Docker here (this workspace has no Docker access),
by unpacking the two toolchain images and using their devkitARM/devkitA64
directly: `tools/build_host.sh` does that and is the documented alternative
to `./build.sh` + `launcher/build.sh`. (One host detail: devkitARM's
`binutils` link against flex's `libfl.so.2`, which a plain host may not have;
the script copies the image's own copy next to the cache and adds only that
library to `LD_LIBRARY_PATH`.)

Expect to iterate on:

* exact Unity 4.3 native signatures (`nativeRecreateGfxState`,
  `nativeResize`) if the engine logs a JNI argument mismatch;
* the emulator sentinel: `jit_arena.c` calls `dcr_emu_stray` from a stub at
  the start of the arena, and this port defines it in `piv_main.c` (the
  example's lives in its `dcr_watch.c`, which was not carried over);
* the `cacheflush` path if Mono's code generation uses `syscall()` rather
  than the inline SVC (then `b_syscall` needs a `0xF0002` case);
* the GC bridge's timing: whether pausing a thread in the middle of a Mono
  allocation is enough, or whether a suspend needs to be retried;
* audio block size and rate reported by Unity 4.3's FMOD.
