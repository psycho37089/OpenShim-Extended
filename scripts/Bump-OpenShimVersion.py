#!/usr/bin/env python3
"""Bump every version-bearing line for an OpenShim release, atomically.

    python scripts/Bump-OpenShimVersion.py 1.0.0.100

Touches:
  src/engine/version.rc          FILEVERSION / PRODUCTVERSION numerics + the
                                 FileVersion / ProductVersion strings
                                 (the numerics feed the in-game version tag,
                                 the strings feed Explorer; they had drifted)
  scripts/Build-WorkshopItem.py  VERSION, the build text, README/description
                                 lines

Refuses unless every anchor is found exactly once (or is already current).
Run from the repo root. LF/CRLF styles are preserved because both files are
edited byte-wise.
"""
import re
import sys

if len(sys.argv) != 2 or not re.fullmatch(r"\d+\.\d+\.\d+\.\d+", sys.argv[1]):
    sys.exit(__doc__)
VERSION = sys.argv[1]
NUMERIC = VERSION.replace(".", ",")

RC = r"src\engine\version.rc"
BWI = r"scripts\Build-WorkshopItem.py"

changed = []


def sub_once(raw: bytes, pattern: bytes, replacement: bytes, what: str) -> bytes:
    hits = len(re.findall(pattern, raw))
    if hits == 0:
        print(f"already current: {what}")
        return raw
    if hits != 1:
        sys.exit(f"anchor problem: {what} matched {hits} times, no write")
    changed.append(what)
    return re.sub(pattern, replacement, raw, count=1)


raw = open(RC, "rb").read()
raw = sub_once(raw, rb"FILEVERSION \d+,\d+,\d+,\d+", f"FILEVERSION {NUMERIC}".encode(), "version.rc FILEVERSION")
raw = sub_once(raw, rb"PRODUCTVERSION \d+,\d+,\d+,\d+", f"PRODUCTVERSION {NUMERIC}".encode(), "version.rc PRODUCTVERSION")
raw = sub_once(raw, rb'VALUE "FileVersion", "[0-9.]+"', f'VALUE "FileVersion", "{VERSION}"'.encode(), "version.rc FileVersion string")
raw = sub_once(raw, rb'VALUE "ProductVersion", "[0-9.]+"', f'VALUE "ProductVersion", "{VERSION}"'.encode(), "version.rc ProductVersion string")
open(RC, "wb").write(raw)

raw = open(BWI, "rb").read()
raw = sub_once(raw, rb'VERSION = "[0-9.]+"', f'VERSION = "{VERSION}"'.encode(), "Build-WorkshopItem VERSION")
raw = sub_once(raw, rb"for the OpenShim [0-9.]+ build\.", f"for the OpenShim {VERSION} build.".encode(), "Build-WorkshopItem docstring")
raw = sub_once(raw, rb"\(build [0-9.]+, upstream v[0-9.]+ base\)", f"(build {VERSION}, upstream v1.0.0.90 base)".encode(), "Build-WorkshopItem build text")
raw = sub_once(raw, rb"version [0-9.]+, sha256\+size", f"version {VERSION}, sha256+size".encode(), "Build-WorkshopItem README line")
open(BWI, "wb").write(raw)

print(f"bumped to {VERSION}: " + (", ".join(changed) if changed else "nothing to do"))
