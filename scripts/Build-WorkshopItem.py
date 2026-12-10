#!/usr/bin/env python3
"""Build the Steam Workshop upload folder for the OpenShim 1.0.0.91 build.

Layout mirrors the Campaign Reimagined item (item 3686673790) so the game-side
auto-copy and OpenShim's own updater/asset-sync understand it:

  <item>/
    OpenShim.ini                     mod entry ([WORKSHOP] mapType = "mod")
    OpenShimManifest.lua             formatVersion 3 manifest (generated here)
    winmm.dll bzloader.dll openshim.dll bzfile*.exe/dll   loose bootstrap files
    openshim.ini.payload openshim_net.ini.payload openshim_patches.json.payload
    openshim_early_addresses.ini.payload OpenShimAssets.ini.payload
    openshim/renderer/enhanced/...   renderer asset set (source side)
    OpenShimPayload/ui/...           customWidgets asset set (source side)
"""
import argparse
import hashlib, os, shutil, sys

parser = argparse.ArgumentParser(description="Build the OpenShim Workshop upload folder.")
parser.add_argument("--repo", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                    help="OpenShim repo root (default: parent of this script)")
parser.add_argument("--game", default=r"D:/SteamLibrary/steamapps/common/Battlezone 98 Redux")
parser.add_argument("--cr-item", default=r"D:/SteamLibrary/steamapps/workshop/content/301650/3686673790",
                    help="installed Campaign Reimagined item (supplies bzfile_replace_helper.exe/bzfile.dll)")
parser.add_argument("--out", default=os.path.join(os.path.expanduser("~"), "Desktop", "OpenShim-Workshop"))
args = parser.parse_args()

GAME = args.game
REPO = args.repo
CRITEM = args.cr_item
OUT = args.out
ITEM = os.path.join(OUT, "openshim")
VERSION = "1.0.0.91"

def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()

def size(path):
    return os.path.getsize(path)

def copy(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copyfile(src, dst)

if os.path.exists(OUT):
    shutil.rmtree(OUT)
os.makedirs(ITEM)

# --- loose bootstrap files -------------------------------------------------
copy(f"{GAME}/winmm.dll", f"{ITEM}/winmm.dll")
copy(f"{GAME}/bzloader.dll", f"{ITEM}/bzloader.dll")
copy(f"{GAME}/plugins/openshim.dll", f"{ITEM}/openshim.dll")
copy(f"{CRITEM}/bzfile_replace_helper.exe", f"{ITEM}/bzfile_replace_helper.exe")
copy(f"{CRITEM}/bzfile.dll", f"{ITEM}/bzfile.dll")
copy(f"{CRITEM}/bzfile.txt", f"{ITEM}/bzfile.txt")

# --- payload files ---------------------------------------------------------
copy(f"{REPO}/openshim.ini", f"{ITEM}/openshim.ini.payload")
copy(f"{REPO}/net.ini", f"{ITEM}/openshim_net.ini.payload")
copy(f"{GAME}/openshim/patches.json", f"{ITEM}/openshim_patches.json.payload")
copy(f"{GAME}/openshim/early_addresses.ini", f"{ITEM}/openshim_early_addresses.ini.payload")
copy(f"{GAME}/openshim/OpenShimAssets.ini", f"{ITEM}/OpenShimAssets.ini.payload")

# --- asset set sources -----------------------------------------------------
rend_src = f"{REPO}/resources/renderer/enhanced"
rend_dst = f"{ITEM}/openshim/renderer/enhanced"
ui_src = f"{REPO}/resources/ui/custom_widgets"
ui_dst = f"{ITEM}/OpenShimPayload/ui"
if not os.path.isdir(rend_src):
    sys.exit(f"missing asset source: {rend_src}")
shutil.copytree(rend_src, rend_dst)

# customWidgets: exactly the set Deploy-OpenShim.ps1 installs (the raw folder
# also holds authoring files: manifest.json, mkui.py, mkscreens.py, README.md).
import re
deploy = open(f"{REPO}/scripts/Deploy-OpenShim.ps1", encoding="utf-8-sig").read()
m = re.search(r"\$uiFiles = @\((.*?)\)", deploy, re.S)
ui_names = re.findall(r"'([^']+)'", m.group(1))
os.makedirs(ui_dst, exist_ok=True)
for name in ui_names:
    src = os.path.join(ui_src, name)
    if not os.path.isfile(src):
        sys.exit(f"missing ui file: {src}")
    shutil.copyfile(src, os.path.join(ui_dst, name))

# --- manifest --------------------------------------------------------------
def set_hash(root):
    rows = []
    for dirpath, _, files in os.walk(root):
        for name in files:
            p = os.path.join(dirpath, name)
            rel = os.path.relpath(p, root).replace("\\", "/").lower()
            rows.append((rel, sha256(p), size(p)))
    rows.sort(key=lambda r: r[0].encode())  # ordinal byte order of lowercased path
    text = "".join(f"{r[0]}|{r[1]}|{r[2]}\n" for r in rows)
    return hashlib.sha256(text.encode("ascii")).hexdigest(), rows

rend_hash, rend_rows = set_hash(rend_dst)
ui_hash, ui_rows = set_hash(ui_dst)

def P(name): return os.path.join(ITEM, name)
payloads = {
    "winmm":             (P("winmm.dll"),                       "winmm.dll",            VERSION, True),
    "loader":            (P("bzloader.dll"),                    "bzloader.dll",         VERSION, True),
    "plugin":            (P("openshim.dll"),                    r"plugins\\openshim.dll", VERSION, True),
    "network":           (P("openshim_net.ini.payload"),        "net.ini",              None, False),
    "patches":           (P("openshim_patches.json.payload"),   r"scripts\\patches.json", None, False),
    "playerConfig":      (P("openshim.ini.payload"),            "openshim.ini",         None, False),
    "assetManifest":     (P("OpenShimAssets.ini.payload"),      r"openshim\\OpenShimAssets.ini", None, False),
    "earlyAddresses":    (P("openshim_early_addresses.ini.payload"), r"openshim\\early_addresses.ini", None, False),
    "helper":            (P("bzfile_replace_helper.exe"),       None,                   None, False),
}

lines = []
lines.append("-- Generated for the OpenShim %s local build (upstream v1.0.0.90 base)." % VERSION)
lines.append("-- Do not edit payload metadata by hand.")
lines.append("return {")
lines.append("    formatVersion = 3,")
lines.append('    version = "%s",' % VERSION)
w = payloads["winmm"]
lines.append('    sha256 = "%s",' % sha256(w[0]))
lines.append('    size = %d,' % size(w[0]))
lines.append('    architecture = "x86",')
lines.append("    payloads = {")
for key, (path, dest, ver, _) in payloads.items():
    parts = [f'source = "{os.path.basename(path)}"']
    if dest:
        parts.append(f'destination = "{dest}"')
    parts.append(f'sha256 = "{sha256(path)}"')
    parts.append(f"size = {size(path)}")
    if ver:
        parts.append(f'version = "{ver}"')
        parts.append('architecture = "x86"')
    if key == "playerConfig":
        parts.append("overwrite = false")
    lines.append(f"        {key} = {{ " + ", ".join(parts) + " },")
lines.append("    },")
lines.append("    assetSets = {")
lines.append(f'        renderer = {{ source = "openshim\\\\renderer\\\\enhanced", destination = "openshim\\\\renderer\\\\enhanced", sha256 = "{rend_hash}", files = {len(rend_rows)} }},')
lines.append(f'        customWidgets = {{ source = "OpenShimPayload\\\\ui", destination = "openshim\\\\ui", sha256 = "{ui_hash}", files = {len(ui_rows)} }},')
lines.append("    },")
lines.append("    assetFiles = {")
for r in rend_rows:
    lines.append(f'        {{ set = "renderer", path = "{r[0]}", sha256 = "{r[1]}", size = {r[2]} }},')
for r in ui_rows:
    lines.append(f'        {{ set = "customWidgets", path = "{r[0]}", sha256 = "{r[1]}", size = {r[2]} }},')
lines.append("    },")
lines.append("}")
with open(P("OpenShimManifest.lua"), "w", newline="\r\n") as f:
    f.write("\n".join(lines) + "\n")

# --- mod entry ini ---------------------------------------------------------
with open(P("OpenShim.ini"), "w", newline="\r\n") as f:
    f.write("[DESCRIPTION]\nmissionName = \"OpenShim\"\n\n[WORKSHOP]\nmapType = \"mod\"\ncustomtags = \"OpenShim, Open Community Patch, Utility\"\n")

# --- pin + readme ----------------------------------------------------------
with open(P("OPENSHIM_PIN.txt"), "w", newline="\r\n") as f:
    f.write("e2fa557+609880f-local-merge (version %s)\n" % VERSION)

with open(f"{OUT}/DESCRIPTION.txt", "w", newline="\r\n", encoding="utf-8") as f:
    f.write(
        "OpenShim %s - Open Community Patch runtime for Battlezone 98 Redux (2.2.301)\n"
        "\n"
        "The native engine patch suite, back with the local feature set on top of upstream v1.0.0.90:\n"
        "\n"
        "- Structures beyond the stock 10 per family (power, barracks, gun towers...)\n"
        "- Units beyond 10 per category, with the ALT page 2 selector and the PAGE 2/2 HUD badge\n"
        "- Passive pilot and scrap regeneration, scaled by barracks count / geysers in use (dials in Options)\n"
        "- AI construction plans scaled up to x10 (.aip amounts), so the AI builds big too\n"
        "- Enhanced renderer, DX11 device-loss recovery, Skirmish, and every upstream 1.0.0.90 fix\n"
        "\n"
        "Requirements: Battlezone 98 Redux 2.2.301 (Steam), x86 VC++ 2015-2022 redistributable.\n"
        "Install: subscribe, copy winmm.dll + bzloader.dll + openshim.dll + bzfile_replace_helper.exe next to\n"
        "battlezone98redux.exe and into plugins\\, then launch (the suite stages its support files itself).\n"
        "Run windowed if 4K fullscreen gives trouble; 1920x1080 windowed is the safe default.\n"
        "\n"
        "Unofficial fan project. Not affiliated with Rebellion or the OpenShim/CR authors.\n"
        "Contains modified copies of OpenShim binaries (source: github.com/GrizzlyOne95/Battlezone98Redux_Shim).\n"
        % VERSION)

with open(f"{OUT}/Upload-README.txt", "w", newline="\r\n", encoding="utf-8") as f:
    f.write(
        "HOW TO UPLOAD THIS TO THE STEAM WORKSHOP\r\n"
        "========================================\r\n"
        "\r\n"
        "Content folder to upload: the 'openshim' folder next to this file.\r\n"
        "(Point the uploader at that folder, not at the parent.)\r\n"
        "\r\n"
        "1. In Steam: Library -> Tools -> 'Battlezone 98 Redux - Uploader Tool' (free, comes with the game).\r\n"
        "2. Set the content folder to ...\\OpenShim-Workshop\\openshim\r\n"
        "3. Title:    OpenShim - extended caps, regen, AI scale\r\n"
        "   Desc:     paste DESCRIPTION.txt\r\n"
        "   Preview:  use preview.jpg\r\n"
        "   Tags:     Mod (mapType already says \"mod\" in OpenShim.ini)\r\n"
        "4. Visibility: PRIVATE for the first upload. Publish, then subscribe to it yourself and test.\r\n"
        "5. Switch visibility to Public only after the item works in-game.\r\n"
        "\r\n"
        "Alternative publisher: the Battlezone Modding Toolbox (Project -> Workshop / Publish),\r\n"
        "same folder, same fields, steamcmd fallback if the Steam connection fails.\r\n"
        "\r\n"
        "What is inside (mirrors the Campaign Reimagined item layout, so the game-side\r\n"
        "auto-copy and OpenShim's own updater/asset-sync understand it):\r\n"
        "  winmm.dll, bzloader.dll, openshim.dll, bzfile_replace_helper.exe, bzfile.dll   loose bootstrap\r\n"
        "  OpenShimManifest.lua          formatVersion 3, version 1.0.0.91, sha256+size for every payload\r\n"
        "  *.payload                     the support files the runtime stages (patches.json, net.ini, ini...)\r\n"
        "  openshim/renderer/enhanced/   renderer asset set (118 files)\r\n"
        "  OpenShimPayload/ui/           custom widget asset set (29 files)\r\n"
        "  OpenShim.ini                  mod entry ([WORKSHOP] mapType = \"mod\")\r\n"
        "\r\n"
        "After the first upload you get an item id. The runtime in this bundle still stages updates\r\n"
        "from item 3686673790 (Campaign Reimagined's) - to make THIS item the update source, set\r\n"
        "kWorkshopItemId to the new id in src/patches/openshim_updater.cpp and rebuild.\r\n"
        "\r\n"
        "Note: this item ships DLLs. Valve's host silences the editor-licence clause about COM/EXE/DLL\r\n"
        "modifications for CR, but publishing your own DLL mod is at your own name and risk.\r\n")

# --- summary ---------------------------------------------------------------
total = 0; files = 0
for dirpath, _, fs in os.walk(ITEM):
    for name in fs:
        files += 1
        total += os.path.getsize(os.path.join(dirpath, name))
print(f"ITEM {ITEM}")
print(f"files={files} total={total/1e6:.1f} MB")
print(f"renderer set: {len(rend_rows)} files sha {rend_hash[:16]}...")
print(f"customWidgets set: {len(ui_rows)} files sha {ui_hash[:16]}...")
for key, (path, dest, ver, _) in payloads.items():
    print(f"  {key:14s} {os.path.basename(path):34s} -> {dest or '-':26s} {size(path):>10d} {sha256(path)[:12]}")
