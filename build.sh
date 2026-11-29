#!/bin/sh
# Build pivvot_nx.nsp in the AArch32 toolchain container: the runtime's
# docker_build.sh (arguments go to make: ./build.sh clean, DCR_GL_MESA=0).
# libnx32 is found at ../libnx32/prefix, or where DCR_LIBNX32 says (with the
# folder named libnx32-master: DCR_LIBNX32=../libnx32-master/prefix).
exec "$(dirname "$0")/runtime/tools/docker_build.sh" "$@"
