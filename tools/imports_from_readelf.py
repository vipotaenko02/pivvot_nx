#!/usr/bin/env python3
"""imports_from_readelf.py -- the tools/imports_needed.txt cache, made with
binutils' readelf instead of pyelftools.

The runtime's gen_imports.py --libs wants pyelftools. This script produces the
same file from `readelf --dyn-syms`: every undefined symbol of the three
modules, minus the symbols another one of them exports, with its weak flag.
Then run `python3 runtime/tools/gen_imports.py` as usual.

usage: python3 tools/imports_from_readelf.py apk/lib/armeabi-v7a
"""
import os
import re
import subprocess
import sys

MODULES = ["libmain.so", "libunity.so", "libmono.so"]


def symbols(path):
    out = subprocess.check_output(["readelf", "--dyn-syms", "-W", path], text=True)
    und, exp = {}, set()
    for line in out.splitlines():
        f = line.split()
        if len(f) < 8 or not f[0].endswith(":"):
            continue
        bind, shndx, name = f[4], f[6], f[7].split("@")[0]
        if shndx == "UND":
            weak = bind == "WEAK"
            und[name] = und.get(name, True) and weak
        elif bind != "LOCAL":
            exp.add(name)
    return und, exp


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__.strip().splitlines()[-1])
    libdir = sys.argv[1]
    und, exp = {}, set()
    for m in MODULES:
        u, e = symbols(os.path.join(libdir, m))
        for n, w in u.items():
            und[n] = und.get(n, True) and w
        exp |= e
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "imports_needed.txt")
    with open(out, "w") as f:
        f.write("# symbol weak(0/1) -- regenerate with tools/imports_from_readelf.py\n")
        for n in sorted(und):
            if n not in exp:
                f.write(f"{n} {int(und[n])}\n")
    print(f"{len(und) - len(und.keys() & exp)} imports -> {out}")


if __name__ == "__main__":
    main()
