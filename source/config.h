/* config.h -- Pivvot's own build-wide constants.
 *
 * Pivvot 1.53 (com.whitakr.Pivvot), armeabi-v7a, Unity 4.3.4f1 with the Mono
 * scripting backend. The runtime's settings are in port_config.h; this file
 * holds only what the game's modules and data layout need. MIT.
 */
#ifndef PIV_CONFIG_H
#define PIV_CONFIG_H

#include "rt_settings.h"

/* The game's three modules, and where its data lives inside the APK. */
#define PIV_LIB_MAIN    "libmain.so"
#define PIV_LIB_UNITY   "libunity.so"
#define PIV_LIB_MONO    "libmono.so"
#define PIV_DATA_DIR    "assets/bin/Data"
#define PIV_MANAGED_DIR "assets/bin/Data/Managed"
#define PIV_UNITY       "4.3.4f1"

/* Under an emulator we need room behind libunity for the instruction stubs of
 * emu_fixups.c; the mapping is made larger than the module by this much. */
#define PIV_EMU_POOL_BYTES 0x10000u

#endif /* PIV_CONFIG_H */
