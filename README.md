<div align="center">

<img src="launcher/icon.jpg" alt="Pivvot" width="160">

# pivvot_nx

**Pivvot on Nintendo Switch**

An unofficial Nintendo Switch wrapper for the Android version of **Pivvot**.

[![Switch](https://img.shields.io/badge/Nintendo_Switch-Homebrew-E60012?style=for-the-badge&logo=nintendoswitch&logoColor=white)](#)
[![Game](https://img.shields.io/badge/Game-1.53-4C8BF5?style=for-the-badge)](#)
[![Unity](https://img.shields.io/badge/Unity-4.3.4f1-000000?style=for-the-badge&logo=unity&logoColor=white)](#)
[![Arch](https://img.shields.io/badge/32--bit-AArch32-6E6E6E?style=for-the-badge)](#)

</div>

---

## About

`pivvot_nx` runs the 32-bit (armeabi-v7a) Android build of **Pivvot 1.53**
(`com.whitakr.Pivvot`) on Nintendo Switch. It loads the game's own Unity 4.3
and Mono libraries and recreates the Android, JNI, libc, audio, input and
graphics services they expect under Horizon OS. The whole program runs in
AArch32 (32-bit) mode, like the game.

It needs your own copy of the Android APK. No game code is included; the
launcher icon is the game's icon, used only to identify the port.

---

## Controls

| Input | Action |
| --- | --- |
| **Touchscreen** | Works as on a phone |
| **D-pad Left / L / ZL** | Touch the left arrow at (68, 525) |
| **D-pad Right / R / ZR** | Touch the right arrow at (1212, 525) |
| **A** | Touch the middle at (640, 525) |
| **X** | Keyboard S |
| **B / +** | Keyboard Escape (back) |

A controller button keeps its finger held while pressed, and a new touch (on
the panel or another button) ends the previous one first, as Android does.
`controller_taps` in `config.ini` turns the controller mapping off.

---

## Build

### Requirements

* Docker
* The AArch32 toolchain image `ghcr.io/vita2hos/devcontainer/vita2hos`
* [libnx32](https://github.com/aks796/libnx32) 4.12.0 or newer. Clone it next
  to this folder and run its `./build.sh`; that builds `prefix/lib/libnx.a`
  (the tree itself has no `nx/lib/`). `build.sh` then finds it at
  `../libnx32/prefix`. With the folder named `libnx32-master`, either symlink
  `libnx32` to it or set `DCR_LIBNX32=../libnx32-master/prefix`.
* [mesa32](https://github.com/aks796/mesa32): the `lib/` and `include/` of its
  `prefix/` (or of its release tarball), copied into `portlibs32/`.
* `devkitpro/devkita64` (the 64-bit launcher)
* Python 3 for the import table

libnx32 and mesa32 both have prebuilt releases, which work as well as
building them.

The shared 32-bit runtime is not part of this repository (it is the android32
project's tree): put a checkout or symlink of it at `runtime/`, and mesa32's
`lib/` + `include/` at `portlibs32/`. Both are ignored by git.

```bash
ln -s ../android32 ./runtime
ln -s ../mesa32 ./portlibs32
```

Compile the wrapper and the launcher:

```bash
./build.sh
launcher/build.sh
```

### Without Docker or root

Both toolchain images are plain `linux/amd64` programs, so their toolchains
run from an unpacked copy of the image. `tools/build_host.sh` pulls the two
images from their registries, unpacks them into a cache folder, builds
`libnx32-master/prefix`, and builds both outputs with them:

```bash
./tools/build_host.sh
```

It needs `curl`, `tar` with bzip2, and `python3`; nothing is installed
system-wide. The cache is `${XDG_CACHE_HOME:-$HOME/.cache}/pivvot_nx-host`
(`DCR_HOST_CACHE` overrides it) and can be deleted at any time.

The output is `launcher/pivvot_nx.nro`, which carries the 32-bit program
`pivvot_nx.nsp`.

To regenerate the import table after changing the APK or the shims:

```bash
python3 tools/imports_from_readelf.py <apk>/lib/armeabi-v7a
python3 runtime/tools/gen_imports.py
```

See [NOTES.md](NOTES.md) for how the port works and the Unity 4 details that
differ from the Unity 5 example.

---

## Running

Requires Atmosphère and [sphaira](https://github.com/ITotalJustice/sphaira).

Put the NRO and your APK in this folder:

```text
sd:/switch/pivvot_nx/
├── pivvot_nx.nro
└── Pivvot.apk
```

The APK file name does not matter; the wrapper finds it by package name and
renames it to `game.apk`.

1. In sphaira: **Homebrew > Pivvot > Install Forwarder**.
2. Launch the new **Pivvot** icon on the HOME menu. The launcher installs the
   32-bit program for that icon and restarts.
3. The first start sets the game up from the APK (it unpacks `libmain.so`,
   `libunity.so` and `libmono.so` and lists the Java classes).

Afterwards the folder looks like this:

```text
sd:/switch/pivvot_nx/
├── pivvot_nx.nro
├── game.apk
├── config.ini
├── libmain.so
├── libunity.so
├── libmono.so
├── classes.txt
├── data/
└── debug.log
```

Saves live in `data/` (`data/shared_prefs/`), in Android's own
`SharedPreferences` XML, and every change the engine commits is written to the
SD card straight away.

Progress, though, only reaches PlayerPrefs when the game shuts down: Pivvot
keeps the session in its own memory and writes it out in its quit path (the
hardware log shows a full 48-key dump at start-up and nothing at all while
playing). The port therefore reads the values out of the running engine and
writes them to the SD card every couple of seconds (`source/piv_save.c`), so
a session cut short from the HOME menu loses at most those seconds. The HOME
menu pauses the game the way it pauses any other title and returning resumes
it; the port never quits on its own.
Settings live in `config.ini`, which is written on the first launch and
explains each option.

To update, copy the new `pivvot_nx.nro` over the old one and launch the icon.

To undo, delete `atmosphere/contents/<the forwarder's title id>/exefs.nsp`
and uninstall the forwarder.

---

## Status

This is a first complete port skeleton. The 32-bit wrapper and the launcher
do build: `pivvot_nx.nsp` (ARM 32-bit, `main` + `main.npdm`) and
`launcher/pivvot_nx.nro` are produced with devkitARM 16.1.0 from the
toolchain image and libnx32 built from `libnx32-master/`. The import table
covers every non-GL import of the three game libraries (0 missing).

It has **not** been run on hardware or an emulator, so the Unity 4.3 boot
path, the FMOD output and the Mono JIT are unverified at run time; expect a
first hardware log to be the next thing to look at.

The parts that are port-specific are in place:

* Unity 4.3's Android lifecycle, native method signatures and boot order
  (`source/piv_boot.c`).
* Unity 4.3's FMOD output through the Java `FMODAudioDevice` natives
  (`source/piv_audio.c`).
* Mono JIT memory through the split RX/RW arena, including the ARM
  `cacheflush` system call (`source/piv_jit_mem.c`,
  `source/dcr_exc_mono.c`).
* The NDK input and libc entry points Unity 4.3 imports but the runtime does
  not provide (`source/piv_compat.c`).
* Switch touchscreen and controller input (`source/piv_input.c`).

* Mono's Boehm GC stop-the-world, answered by the port instead of by signals
  (`source/piv_mono.c`): the collector suspends threads with `tkill(tid, 30)`
  and resumes them with `tkill(tid, 24)`, which Horizon does not deliver, so
  the port pauses each target with `svcSetThreadActivity`, reads its registers,
  publishes the stack pointer the collector scans, and posts the ack itself.
  The offsets are read out of this `libmono.so`'s own `GC_suspend_handler`
  (`GC_lookup_thread`, the `GC_stop_count` / `GC_suspend_ack_sem` GOT slots,
  and the three `stop_info` fields), each with a guard checked before use.

Known gaps: the port has no game-specific patches (there were none to derive
for Unity 4.3 here). Nothing here has run further than the first frames on
hardware.

---

## Credits

**Pivvot**: Whitaker Trebella.

The Android `.so` loader and the shared 32-bit runtime come from the
android32 project and the Disney Crossy Road Switch port by aks796, which in
turn derives from the open-source Switch loader work by Andy Nguyen
(TheOfficialFloW) and fgsfds, ported to 32-bit with reference to
[vita2hos](https://github.com/xerpi/vita2hos) by xerpi.

libnx is by the switchbrew authors (ISC). Graphics use Mesa and
libdrm_nouveau with devkitPro's Switch patches.

---

## Disclaimer

This is an unofficial fan project and is not affiliated with, sponsored by or
endorsed by Nintendo or Whitaker Trebella. Pivvot and all related trademarks
belong to their owners. This repository contains no game code; the launcher
icon is the game's icon, used only to identify the port. You need your own
copy of the game to play.
