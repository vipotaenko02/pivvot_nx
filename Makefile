#---------------------------------------------------------------------------------
# Pivvot -- Nintendo Switch wrapper (32-bit / AArch32, Unity 4.3.4f1 Mono)
#
# Ships NO game code and NO game assets: the player's own APK is read at run
# time, and its libraries are unpacked from it on the first launch.
#
# The build is the android32 runtime's (runtime/runtime.mk: devkitARM +
# libnx32 + mesa32 from portlibs32/); ./build.sh runs it in the toolchain
# container. Output: pivvot_nx.nsp, which the launcher NRO carries (launcher/).
#---------------------------------------------------------------------------------
TARGET               := pivvot_nx
PORT_NPDM_PROGRAM_ID := 0x0100000000001014
include runtime/runtime.mk

.PHONY: check
check:
	@echo "run on the host: python3 runtime/tools/gen_imports.py --check"
	@echo "                 python3 tools/imports_from_readelf.py ../apk/lib/armeabi-v7a"
