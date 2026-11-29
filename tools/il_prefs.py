#!/usr/bin/env python3
"""Find the game's own save routine in Assembly-CSharp.dll.

Walks the CLI metadata (tables + IL bodies) with nothing but the standard
library: it lists every method that calls UnityEngine.PlayerPrefs.Set*, with
the keys it writes, so the port can invoke the game's save instead of making
the game quit to get one.
"""
import struct
import sys

# ------------------------------------------------------------------ PE
data = open(sys.argv[1], "rb").read()
pe = struct.unpack_from("<I", data, 0x3C)[0]
assert data[pe:pe + 4] == b"PE\0\0"
nsec, = struct.unpack_from("<H", data, pe + 6)
opt_size, = struct.unpack_from("<H", data, pe + 20)
opt = pe + 24
magic, = struct.unpack_from("<H", data, opt)
dd = opt + (96 if magic == 0x10B else 112)
sec_off = opt + opt_size
sections = []
for i in range(nsec):
    o = sec_off + i * 40
    name = data[o:o + 8].rstrip(b"\0").decode("latin1")
    vsize, vaddr, rawsize, rawptr = struct.unpack_from("<IIII", data, o + 8)
    sections.append((vaddr, max(vsize, rawsize), rawptr, rawsize, name))

def rva2off(rva):
    for vaddr, size, rawptr, rawsize, _ in sections:
        if vaddr <= rva < vaddr + size:
            return rawptr + (rva - vaddr)
    return None

clr_rva, clr_size = struct.unpack_from("<II", data, dd + 14 * 8)
clr = rva2off(clr_rva)
md_rva, md_size = struct.unpack_from("<II", data, clr + 8)
mdr = rva2off(md_rva)

# ------------------------------------------------------------ metadata root
ver_len, = struct.unpack_from("<I", data, mdr + 12)
p = mdr + 16 + ver_len + 2
nstreams, = struct.unpack_from("<H", data, p)
p += 2
streams = {}
for _ in range(nstreams):
    off, size = struct.unpack_from("<II", data, p)
    p += 8
    end = data.index(b"\0", p)
    name = data[p:end].decode()
    p = end + 1
    p += (-p) % 4
    streams[name] = (mdr + off, size)

t = streams["#~"][0]
strings_b = streams["#Strings"][0]
us_b = streams["#US"][0]
blob_b = streams["#Blob"][0]
heap_sizes = data[t + 6]
valid, = struct.unpack_from("<Q", data, t + 8)
sorted_, = struct.unpack_from("<Q", data, t + 16)
rows = {}
q = t + 24
for i in range(64):
    if valid >> i & 1:
        rows[i] = struct.unpack_from("<I", data, q)[0]
        q += 4
str_idx = 4 if heap_sizes & 1 else 2
guid_idx = 4 if heap_sizes & 2 else 2
blob_idx = 4 if heap_sizes & 4 else 2

def s_str(o):
    e = data.index(b"\0", o)
    return data[o:e].decode("latin1")

def string(i):
    return s_str(strings_b + i) if i else ""

def user_string(i):
    o = us_b + i
    b = data[o]
    if b & 0x80:
        if b & 0x40:
            n = ((b & 0x1F) << 24) | (data[o + 1] << 16) | (data[o + 2] << 8) | data[o + 3]
            o += 4
        else:
            n = ((b & 0x3F) << 8) | data[o + 1]
            o += 2
    else:
        n = b
        o += 1
    return data[o:o + n].decode("utf-16-le", "replace")

CODES = {
    "TypeDefOrRef": (2, [2, 1, 0x1B]),
    "HasConstant": (2, [4, 8, 0x17]),
    "HasCustomAttribute": (5, [6, 4, 1, 2, 8, 9, 0x0A, 0, 0x0E, 0x17, 0x14, 0x11, 0x1A, 0x1B,
                               0x20, 0x23, 0x26, 0x27, 0x28, 0x2A, 0x2C, 0x2B]),
    "HasFieldMarshal": (1, [4, 8]),
    "HasDeclSecurity": (2, [2, 6, 0x20]),
    "MemberRefParent": (3, [2, 1, 0x1A, 6, 0x1B]),
    "HasSemantics": (1, [0x14, 0x17]),
    "MethodDefOrRef": (1, [6, 0x0A]),
    "MemberForwarded": (1, [4, 6]),
    "Implementation": (2, [0x26, 0x23, 0x27]),
    "CustomAttributeType": (3, [6, 0x0A]),
    "ResolutionScope": (2, [0, 0x1A, 0x23, 1]),
    "TypeOrMethodDef": (1, [2, 6]),
}

S = ("str", "guid", "blob")
TABLES = {
    0x00: [2, "str", "guid", "guid", "guid"],
    0x01: ["ResolutionScope", "str", "str"],
    0x02: [4, "str", "str", "TypeDefOrRef", "i", "i"],
    0x03: ["i"],
    0x04: [2, "str", "blob"],
    0x05: ["i"],
    0x06: [4, 2, 2, "str", "blob", "i"],
    0x07: ["i"],
    0x08: [2, 2, "str"],
    0x09: ["i", "TypeDefOrRef"],
    0x0A: ["MemberRefParent", "str", "blob"],
    0x0B: [2, "HasConstant", "blob"],
    0x0C: ["HasCustomAttribute", "CustomAttributeType", "blob"],
    0x0D: ["HasFieldMarshal", "blob"],
    0x0E: [2, "HasDeclSecurity", "blob"],
    0x0F: [2, 4, "i"],
    0x10: [4, "i"],
    0x11: ["blob"],
    0x12: ["i", "i"],
    0x13: ["i"],
    0x14: [2, "str", "TypeDefOrRef"],
    0x15: ["i", "i"],
    0x16: ["i"],
    0x17: [2, "str", "blob"],
    0x18: [2, "i", "HasSemantics"],
    0x19: ["i", "MethodDefOrRef", "MethodDefOrRef"],
    0x1A: ["str"],
    0x1B: ["blob"],
    0x1C: [2, "MemberForwarded", "str", "i"],
    0x1D: [4, "i"],
    0x1E: [4, "i"],
    0x1F: ["i"],
    0x20: [4, 2, 2, 2, 2, 4, "blob", "str", "str"],
    0x21: [4],
    0x22: [4, 4, 4],
    0x23: [2, 2, 2, 2, 4, "blob", "str", "str", "blob"],
    0x24: [4, "i"],
    0x25: [4, 4, 4, "i"],
    0x26: [4, "str", "blob"],
    0x27: [4, 4, "str", "str", "Implementation"],
    0x28: [4, 4, "str", "Implementation"],
    0x29: ["i", "i"],
    0x2A: [2, 2, "TypeOrMethodDef", "str"],
    0x2B: ["MethodDefOrRef", "blob"],
    0x2C: ["i", "TypeDefOrRef"],
}

def codedsize(name):
    bits, tables = CODES[name]
    mx = max(rows.get(tb, 0) for tb in tables)
    return 4 if mx >= (1 << (16 - bits)) else 2

def colsize(c):
    if c == "str":
        return str_idx
    if c == "guid":
        return guid_idx
    if c == "blob":
        return blob_idx
    if c == "i":
        return 4 if max(rows.values(), default=0) < 0x10000 else 4
    if c in CODES:
        return codedsize(c)
    return 2

def tablesize(tb):
    return sum(colsize(c) for c in TABLES[tb])

def table_offset(tb):
    o = q
    for i in range(tb):
        if i in rows:
            o += rows[i] * tablesize(i)
    return o

def read_row(tb, idx):  # 1-based
    o = table_offset(tb) + (idx - 1) * tablesize(tb)
    out = []
    for c in TABLES[tb]:
        sz = colsize(c)
        v = struct.unpack_from("<H" if sz == 2 else "<I", data, o)[0]
        o += sz
        out.append(v)
    return out

typedeff = {}   # row -> (ns, name, method_start, field_start)
for r in range(1, rows.get(2, 0) + 1):
    f, name, ns, ext, field_list, method_list = read_row(2, r)
    typedeff[r] = (string(ns), string(name), method_list, field_list)

methods = {}
for r in range(1, rows.get(6, 0) + 1):
    rva, impl, fl, name, sig, param_list = read_row(6, r)
    methods[r] = (rva, string(name), fl)

memberref = {}
typeref = {}
for r in range(1, rows.get(1, 0) + 1):
    scope, name, ns = read_row(1, r)
    typeref[r] = (string(ns), string(name))
for r in range(1, rows.get(0x0A, 0) + 1):
    cls, name, sig = read_row(0x0A, r)
    tag = cls & 7
    idx = cls >> 3
    owner = typeref.get(idx) if tag == 1 else None
    memberref[r] = (owner, string(name))

def typename(row):
    return typedeff.get(row, ("", "?", 0, 0))

# method -> owning type
owner_of = {}
for r, (ns, name, m0, f0) in typedeff.items():
    m1 = typedeff.get(r + 1, (None, None, rows.get(6, 0) + 1, 0))[2]
    for m in range(m0, m1):
        owner_of[m] = (ns, name)

# ---------------------------------------------------------------- IL scan
OPS1 = {}
zero = ([0x00, 0x01] + list(range(0x02, 0x0E)) + [0x14, 0x15] + list(range(0x16, 0x1F)) +
        [0x25, 0x26, 0x2A] + list(range(0x46, 0x6F)) + [0x76, 0x7A, 0x8E] +
        list(range(0x90, 0xA3)) + list(range(0xB3, 0xBB)) + [0xC3, 0xD1, 0xD2, 0xD3,
        0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xDB, 0xDC, 0xDF, 0xE0])
for o in zero:
    OPS1[o] = 0
one = ([0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x1F] + list(range(0x2B, 0x38)) + [0xDE])
for o in one:
    OPS1[o] = 1
two = [0xFE]
four = ([0x20, 0x22, 0x27, 0x28, 0x29] + list(range(0x38, 0x45)) +
        [0x6F, 0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x79] +
        list(range(0x7B, 0x82)) + [0x8C, 0x8D, 0x8F, 0xA3, 0xA4, 0xA5, 0xC2, 0xC6, 0xD0, 0xDD])
for o in four:
    OPS1[o] = 4
eight = [0x21, 0x23]
for o in eight:
    OPS1[o] = 8
OPS1[0x45] = -1  # switch
fe = {}
for o in (0x06, 0x07, 0x15, 0x16, 0x1C):
    fe[o] = 4
for o in (0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E):
    fe[o] = 2
for o in (0x12, 0x19):
    fe[o] = 1
for o in (0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x0F, 0x11, 0x13, 0x14, 0x17, 0x18,
          0x1A, 0x1D, 0x1E):
    fe[o] = 0

def il_body(rva):
    o = rva2off(rva)
    if o is None:
        return None
    b = data[o]
    if b & 3 == 2:
        return o + 1, b >> 2
    flags_size, maxstack, codesize, local = struct.unpack_from("<HHII", data, o)
    return o + ((flags_size >> 12) * 4), codesize

PREF_SETS = {"SetInt", "SetFloat", "SetString", "SetBool"}

results = []
for m, (rva, name, fl) in methods.items():
    if not rva or not name:
        continue
    body = il_body(rva)
    if not body:
        continue
    start, size = body
    code = data[start:start + size]
    i = 0
    calls, strings = [], []
    while i < len(code):
        op = code[i]
        if op == 0xFE:
            nxt = code[i + 1] if i + 1 < len(code) else 0
            ln = fe.get(nxt, 0)
            i += 2 + ln
            continue
        ln = OPS1.get(op)
        if ln is None:
            i += 1
            continue
        if ln == -1:
            n, = struct.unpack_from("<I", code, i + 1)
            i += 1 + 4 + 4 * n
            continue
        if op == 0x28 or op == 0x6F:
            tok, = struct.unpack_from("<I", code, i + 1)
            tb, idx = tok >> 24, tok & 0xFFFFFF
            if tb == 0x0A:
                owner, mname = memberref.get(idx, (None, "?"))
                calls.append((owner, mname))
            elif tb == 0x06:
                calls.append((None, methods.get(idx, (0, "?", 0))[1]))
        elif op == 0x72:
            tok, = struct.unpack_from("<I", code, i + 1)
            if tok >> 24 == 0x70:
                try:
                    strings.append(user_string(tok & 0xFFFFFF))
                except Exception:
                    pass
        i += 1 + ln
    pref = [c for c in calls if c[0] and c[0][1] == "PlayerPrefs" and c[1] in PREF_SETS]
    if pref:
        results.append((owner_of.get(m, ("", "?")), name, sorted({c[1] for c in pref}),
                        [s for s in strings]))

for (ns, tn), name, kinds, strs in sorted(results, key=lambda r: (-len(r[3]), r[1])):
    print(f"{ns}.{tn}::{name}  [{','.join(kinds)}]  {len(strs)} str")
    print("    " + ", ".join(strs))
print(f"\n{len(results)} method(s) call PlayerPrefs.Set*")
