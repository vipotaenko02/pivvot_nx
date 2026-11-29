#!/bin/sh
# build_host.sh -- build the 32-bit wrapper and the launcher on a Linux host
# without Docker and without root.
#
# ./build.sh runs both builds in the toolchain containers (the vita2hos
# devcontainer image for the wrapper, devkitpro/devkita64 for the launcher).
# The images' toolchains are plain linux/amd64 binaries, so this script pulls
# the same images from their registries and unpacks them into a cache folder,
# then builds with them directly. Nothing is installed system-wide.
#
#   ./tools/build_host.sh                      # everything
#   DCR_HOST_CACHE=/path ./tools/build_host.sh # another cache (default below)
#
# Needs curl, tar with bzip2, and python3 (only to read the registries).
# Cache: ${XDG_CACHE_HOME:-$HOME/.cache}/pivvot_nx-host, safe to delete.
set -eu

PORT="$(cd "$(dirname "$0")/.." && pwd)"
CACHE="${DCR_HOST_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/pivvot_nx-host}"
LIBNX32_SRC="${DCR_LIBNX32_SRC:-$PORT/../libnx32-master}"
[ -d "$LIBNX32_SRC" ] || LIBNX32_SRC="$PORT/../libnx32"
mkdir -p "$CACHE"

# pull IMAGE-NAME REGISTRY REPO:TAG DEST -- unpack the image's amd64 layers.
pull() {
  name="$1" reg="$2" repo="$3" dest="$CACHE/$4"
  [ -f "$dest/.complete" ] && { echo "$name: cached"; return 0; }
  echo "$name: pulling $repo"
  rm -rf "$dest"
  mkdir -p "$dest"
  python3 - "$reg" "$repo" "$dest" <<'PY'
import json, os, sys, tarfile, urllib.request

reg, repo, dest = sys.argv[1:4]
INDEX = ("application/vnd.oci.image.index.v1+json,"
         "application/vnd.docker.distribution.manifest.list.v2+json,"
         "application/vnd.oci.image.manifest.v1+json,"
         "application/vnd.docker.distribution.manifest.v2+json")

def token():
    if reg == "ghcr.io":
        url = "https://ghcr.io/token?scope=repository:%s:pull&service=ghcr.io" % repo
    else:
        url = "https://auth.docker.io/token?service=registry.docker.io&scope=repository:%s:pull" % repo
    return json.load(urllib.request.urlopen(url))["token"]

def get(url, tok, accept=None):
    h = {"Authorization": "Bearer " + tok}
    if accept:
        h["Accept"] = accept
    return urllib.request.urlopen(urllib.request.Request(url, headers=h))

base = ("https://ghcr.io/v2/" if reg == "ghcr.io"
        else "https://registry-1.docker.io/v2/") + repo
m = json.load(get(base + "/manifests/latest", token(), INDEX))
if "manifests" in m:  # a multi-platform index: take the amd64 image
    digest = next(x["digest"] for x in m["manifests"]
                  if x.get("platform", {}).get("architecture") == "amd64")
    m = json.load(get(base + "/manifests/" + digest, token(), INDEX))
def plain(member):
    # layers carry read-only files (0444), setuid bits and absolute links;
    # a later layer has to overwrite them, so extract everything writable and
    # owned by us
    member.uid = member.gid = 0
    member.uname = member.gname = ""
    # /etc/os-release is an absolute link (/usr/lib/os-release): it has to stay
    # inside the unpacked image, or a later layer would write to the host
    if (member.issym() or member.islnk()) and member.linkname.startswith("/"):
        member.linkname = os.path.relpath(
            dest + member.linkname, os.path.dirname(os.path.join(dest, member.name)))
    if member.islnk():
        # a hardlink member stores no mode, and chmod would hit the inode it
        # shares with the file it links to (the toolchain's binaries are
        # hardlinked to their versioned names): keep that file's mode
        try:
            member.mode = os.stat(os.path.join(dest, member.linkname)).st_mode & 0o777
        except OSError:
            member.mode = 0o755
    elif member.isdir() or member.mode & 0o111:
        member.mode = 0o755
    else:
        member.mode = 0o644
    return member

for layer in m["layers"]:
    # a layer's token can expire during a long pull: ask for one per layer
    resp = get(base + "/blobs/" + layer["digest"], token())
    with tarfile.open(fileobj=resp, mode="r|gz") as tf:
        tf.extractall(dest, members=(plain(m) for m in tf), filter="fully_trusted")
print("  %d layers, %d MB compressed" % (len(m["layers"]),
      sum(l["size"] for l in m["layers"]) // 1000000))
PY
  touch "$dest/.complete"
}

# The vita2hos image: devkitARM with the Switch multilibs and libnx32.
pull "toolchain (AArch32)" ghcr.io "vita2hos/devcontainer/vita2hos" vita2hos
A32="$CACHE/vita2hos/opt/devkitpro"

# devkitARM's binutils link against flex's libfl.so.2, which a host may lack:
# the image carries its own copy. Only that one library is used, not the
# image's libc.
mkdir -p "$CACHE/hostlibs"
for f in "$CACHE"/vita2hos/usr/lib/libfl.so.2*; do
  [ -e "$f" ] && cp -a "$f" "$CACHE/hostlibs/"
done
if [ -n "$(ls -A "$CACHE/hostlibs" 2>/dev/null)" ]; then
  LD_LIBRARY_PATH="$CACHE/hostlibs${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
  export LD_LIBRARY_PATH
fi

# libnx32: build this checkout's prefix (nx/lib/libnx.a is not in the tree),
# then put it over the image's stock libnx32, whose miniz and other libraries
# must stay.
if [ ! -f "$LIBNX32_SRC/prefix/lib/libnx.a" ]; then
  echo "libnx32: building $LIBNX32_SRC"
  ( cd "$LIBNX32_SRC" && DEVKITPRO="$A32" PATH="$A32/devkitARM/bin:$A32/tools/bin:$PATH" \
      make -C nx -f Makefile.32 -j"$(nproc)" dist-bin &&
    rm -rf prefix && mkdir prefix && tar -xjf nx/libnx-*.tar.bz2 -C prefix &&
    rm -f nx/libnx-*.tar.bz2 )
fi
cp -a "$LIBNX32_SRC/prefix/include/." "$A32/libnx32/include/"
cp -a "$LIBNX32_SRC/prefix/lib/libnx.a" "$LIBNX32_SRC/prefix/lib/libnxd.a" "$A32/libnx32/lib/"
cp -a "$LIBNX32_SRC/prefix/switch32.ld" "$LIBNX32_SRC/prefix/switch32.specs" \
      "$LIBNX32_SRC/prefix/switch32_rules" "$A32/libnx32/"

echo "wrapper: $PORT -> pivvot_nx.nsp"
( cd "$PORT" && DEVKITPRO="$A32" DEVKITARM="$A32/devkitARM" \
    PATH="$A32/devkitARM/bin:$A32/tools/bin:$PATH" make -j"$(nproc)" )

# The launcher is 64-bit: devkitA64 and libnx.
pull "toolchain (launcher)" docker.io "devkitpro/devkita64" devkita64
A64="$CACHE/devkita64/opt/devkitpro"
echo "launcher: $PORT/launcher -> pivvot_nx.nro"
( cd "$PORT/launcher" && DEVKITPRO="$A64" DEVKITA64="$A64/devkitA64" \
    PATH="$A64/devkitA64/bin:$A64/tools/bin:$PATH" \
    make -j"$(nproc)" A32="$(cd "$PORT/runtime" && pwd -P)" )

ls -l "$PORT/pivvot_nx.nsp" "$PORT/launcher/pivvot_nx.nro"
