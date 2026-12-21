#!/usr/bin/env python3
"""Build the Steam Workshop upload folder for the OpenShim 1.1.0.125 build.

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
parser.add_argument("--out", default=r"A:\battlezone-98-redux\_deliverables\OpenShim-Workshop")
args = parser.parse_args()

GAME = args.game
REPO = args.repo
CRITEM = args.cr_item
OUT = args.out
ITEM = os.path.join(OUT, "openshim")
VERSION = "1.1.0.125"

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
# DXVK pair: shipped PARKED (the [Graphics] Renderer = Vulkan choice flips
# these to d3d11.dll / dxgi.dll at boot). Copied from the repo's canonical
# resources so the build never depends on a machine-local DXVK install.
copy(f"{REPO}/resources/dxvk/d3d11.dll.dxvk-off", f"{ITEM}/d3d11.dll.dxvk-off")
copy(f"{REPO}/resources/dxvk/dxgi.dll.dxvk-off", f"{ITEM}/dxgi.dll.dxvk-off")
copy(f"{REPO}/resources/dxvk/DXVK-LICENSE.txt", f"{ITEM}/DXVK-LICENSE.txt")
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
    "dxvkD3d11":         (P("d3d11.dll.dxvk-off"),               "d3d11.dll.dxvk-off",   None, False),
    "dxvkDxgi":          (P("dxgi.dll.dxvk-off"),                "dxgi.dll.dxvk-off",    None, False),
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

DESCRIPTION_TEXT = r"""[b]OpenShim — extended caps, regeneration, and an AI that builds big.[/b]

The OpenShim engine patch suite (build 1.1.0.125, upstream v1.0.0.90 base); every switch lives on the [b]Options → OpenShim Features[/b] page.

[b]New in 1.1.0.124[/b]
[list]
[*][b]Extra Factories, Armories and Constructors[/b] — build past the four producer slots; the category rows count the copies ([b]1/3[/b]) and ALT steps through them ([b]2/3[/b], [b]3/3[/b]). A spare takes the slot over if the built one dies.
[*][b]Place anywhere[/b] — the preview goes green and builds on ground the game used to refuse with red.
[*][b]Power means power[/b] — power-needing buildings show yellow and refuse when a spot is outside every plant's range, and plant coverage is 1.5× stock.
[*][b]Falling enemies get shot at[/b] — armed units engage falling pilots and paratroopers on their own.
[*][b]Howitzers fire by themselves[/b] — a deployed howitzer shells enemies in range, enemy artillery first.
[*][b]Hunting units keep hunting[/b] — after a fight or an ammo/repair trip they return to the hunt instead of standing around.
[*][b]Smarter resupply[/b] — units collect the landed repair and ammo pods around them (120 m) before calling new ones, and calm movers get serviced too.
[*][b]Producers in the satellite view[/b] — the Factory, Armory and Constructor category keys select the off-page copies too.
[*][b]Producer menu cycling[/b] — with one producer selected, ALT jumps to the next producer of its class and shows its menu.
[*][b]Pilots keep fighting[/b] — a pilot that drops from an APC (or any other pilot without orders) keeps attacking what is in reach; with nothing to fight, or a dry rifle, it walks back to base. Pilots also ignore scrap piles and landed repair and ammo pods.
[*][b]Satellite box-drag across pages[/b] — dragging a box in the satellite view selects units beyond the visible page.
[*][b]A load guard[/b] — names runaway spawners in the log before they can melt the frame.
[*][b]Hunt for APCs[/b] — an APC's menu carries a 7th order: it hunts enemy buildings and units anywhere on the map, one after another, and returns to the hunt after repairs.
[*][b]Turrets stay put[/b] — deployed guns no longer chase falling pilots off their ground.
[/list]

[b]What this adds[/b]
[list]
[*][b]Structures past 10 per family[/b] — the 11th of any structure builds and works like the first ten.
[*][b]Units past 10 per category[/b] — an ALT "page 2" of the unit selector with a PAGE 2/2 badge, so the 11th tank is as manageable as the first.
[*][b]Point and select across pages[/b] — pressing SPACE while pointing at a unit selects it on either unit page.
[*][b]Auto resupply[/b] — depleted units automatically get Get Repair / Get Reload; units under fire fall back to the nearest service (RTS Commands page).
[*][b]Dry minelayers reload[/b] — a minelayer that runs out of mines is sent for a reload instead of walking its lay pattern empty.
[*][b]Direct3D11 across the whole shell[/b] — the shell and Database preview render on D3D11 with the Enhanced profile instead of black-screening.
[*][b]The AI builds its own service base[/b] — its skirmish plans put up an armory, a hangar and a supply depot, so the AI's units repair, reload and retreat like yours.
[*][b]An AI that budgets[/b] — it saves scrap for the unit it needs, holds off spare scavengers while its army grows, switches to defense when enemies come near, answers raids, and builds gun towers of its own.
[*][b]Pilot regeneration[/b] — barracks add pilots over time, up to the team limit. More barracks, faster pilots.
[*][b]Scrap regeneration[/b] — every geyser a recycler, factory or armory of yours stands on trickles scrap in, up to the cap. More geysers in use, faster scrap.
[*][b]Speed dials[/b] for both regen systems (5–60 s), plus the "in use" radius for geysers.
[*][b]AI plan scaling (x1–x5)[/b] — the AI's own construction plan scales too, so the enemy wants past ten like you do.
[*][b]Unlimited minelayer mines[/b] — a lay-mines run keeps spiralling outward instead of stopping at 15 placement positions (Gameplay page).
[*][b]AI on its feet again[/b] — an AI whose scrap bank sits full can no longer deadlock its planner; credit is restored from the scrap it owns (Gameplay page).
[*][b]Persistent mine fields[/b] — mines no longer self-destruct after the stock 300-second lifetime, so a laid field stays until triggered or cleared, and survives save/load (Gameplay page).
[/list]

The caps, regeneration and AI scaling are [b]single-player[/b] features; multiplayer stays stock.

[b]Requirements[/b]
[list]
[*]Battlezone 98 Redux 2.2.301 (Steam)
[*][b]OpenShim installed once[/b] — a Workshop item cannot install the loader itself (Windows only loads winmm.dll from the game folder). See Install; after that this item keeps the build updated automatically.
[*]x86 Visual C++ 2015–2022 Redistributable (the 32-bit one, even on 64-bit Windows — without it the game closes right after Play and writes no log)
[/list]

[b]Install[/b]
[list]
[*]This item cannot install itself: Windows only loads winmm.dll from the game folder, Install OpenShim once - the install package from [url=https://github.com/psycho37089/OpenShim-Extended/releases/latest]github.com/psycho37089/OpenShim-Extended/releases[/url] - then subscribe here.
[*]Do [b]not[/b] tick this item in the in-game Mods menu. It is the shim and its support files, not a content mod; with OpenShim installed it is picked up automatically. Enabling it without OpenShim crashes the game.
[*]The features are switches on [b]Options → OpenShim Features[/b]. If it doesn't take (no logs\openshim.log), copy winmm.dll, bzloader.dll, bzfile_replace_helper.exe and plugins\openshim.dll from this item onto the game folder, then launch again.
[/list]

[b]Notes[/b]
[list]
[*]Settings live in openshim\openshim.ini; the Options page edits them live.
[*]Runs alongside Campaign Reimagined — its updater sees this build as newer and leaves it alone.
[*]Existing saves load fine.
[/list]

[b]Source code and downloads[/b]
[list]
[*]Full source, install packages and release notes: [url=https://github.com/psycho37089/OpenShim-Extended]github.com/psycho37089/OpenShim-Extended[/url]
[/list]

[b]Made by AI[/b]
This build was made by AI: the feature work on top of OpenShim and the packaging of this Workshop item were designed and built by an AI agent (Hermes Agent by Nous Research).

[b]Resources and credits[/b]
[list]
[*][b]OpenShim[/b] — the engine patch suite this build extends: winmm.dll, bzloader.dll, openshim.dll, the patch data and the base feature set. By [b]GrizzlyOne95[/b] and the BZR Open Shim contributors — github.com/GrizzlyOne95/Battlezone98Redux_Shim — MIT licensed.
[*][b]Enhanced renderer resources[/b] (openshim\renderer, 118 files: shaders, terrain and environment textures, paint masks) and [b]custom interface resources[/b] (OpenShimPayload\ui, 29 files: UI art and the Odyssey video) — part of OpenShim, same authors, same license.
[*][b]bzfile.dll[/b] and [b]bzfile_replace_helper.exe[/b] — the file-replacement helper from [b]GrizzlyOne95's[/b] Battlezone modding tooling (it also ships with Campaign Reimagined). MIT licensed.
[*][b]Battlezone Modding Toolbox[/b] — by [b]GrizzlyOne95[/b] — github.com/GrizzlyOne95/Battlezone_Modding_Toolbox — used to build, validate and publish this item. MIT licensed.
[*][b]Battlezone[/b] (1998) © Activision; [b]Battlezone 98 Redux[/b] © Rebellion — unofficial fan work, not affiliated with either.
[/list]

[b]Use it for anything[/b]
Every file in this item can be used by anyone, free of charge, including in other projects and mods — copy, modify or ship your own version, no permission needed. Credit to the authors is appreciated.

Unofficial fan project, not affiliated with Rebellion. Built on OpenShim (github.com/GrizzlyOne95/Battlezone98Redux_Shim).
"""

with open(f"{OUT}/DESCRIPTION.txt", "w", newline="\r\n", encoding="utf-8") as f:
    f.write(DESCRIPTION_TEXT)

# The Workshop item's preview image. Kept in the repo so every rebuild ships
# one (a manual staging-only copy was lost once to the rmtree above, and Steam
# rejected the upload with EResult 9 FileNotFound).
copy(f"{REPO}/scripts/workshop_preview.jpg", f"{OUT}/preview.jpg")

with open(f"{OUT}/Upload-README.txt", "w", newline="\r\n", encoding="utf-8") as f:
    f.write(
        "HOW THIS ITEM IS PUBLISHED TO THE STEAM WORKSHOP\r\n"
        "================================================\r\n"
        "\r\n"
        "The official \"Battlezone 98 Redux - Uploader Tool\" CANNOT publish this item:\r\n"
        "it rejects content folders that hold subfolders other than language overrides\r\n"
        "(\"Content directory contains subfolders other than language override folders\"),\r\n"
        "and this item ships the openshim\\ and OpenShimPayload\\ asset folders. Campaign\r\n"
        "Reimagined has the same constraint and is published through the Battlezone\r\n"
        "Modding Toolbox's Steamworks path instead - and so is this item.\r\n"
        "\r\n"
        "PUBLISH / UPDATE (scripted, no password, rides the running Steam client):\r\n"
        "\r\n"
        "  python scripts/Publish-WorkshopItem.py --item 3853755357 --visibility 2 --note \"what changed\"\r\n"
        "\r\n"
        "  Run from the OpenShim repo. '--item 0' creates a new item; visibility is\r\n"
        "  0 public, 1 friends, 2 private, 3 unlisted. The script drives the game's\r\n"
        "  32-bit steam_api.dll through the Modding Toolbox's helper (no SteamCMD).\r\n"
        "\r\n"
        "CURRENT ITEM\r\n"
        "  id 3853755357   https://steamcommunity.com/sharedfiles/filedetails/?id=3853755357\r\n"
        "\r\n"
        "CHECKLIST\r\n"
        "  [x] Content folder built with scripts/Build-WorkshopItem.py (openshim\\ next to this file).\r\n"
        "  [x] Validated with scripts/ws_validate.cpp against the runtime's own manifest parsers.\r\n"
        "  [x] Published PRIVATE with scripts/Publish-WorkshopItem.py.\r\n"
        "  [ ] Subscribe, verify in game, then re-run the script with --visibility 0 to go public.\r\n"
        "\r\n"
        "What is inside (mirrors the Campaign Reimagined item layout, so the game-side\r\n"
        "auto-copy and OpenShim's own updater/asset-sync understand it):\r\n"
        "  winmm.dll, bzloader.dll, openshim.dll, bzfile_replace_helper.exe, bzfile.dll   loose bootstrap\r\n"
        "  OpenShimManifest.lua          formatVersion 3, version 1.1.0.125, sha256+size for every payload\r\n"
        "  *.payload                     the support files the runtime stages (patches.json, net.ini, ini...)\r\n"
        "  openshim/renderer/enhanced/   renderer asset set (118 files)\r\n"
        "  OpenShimPayload/ui/           custom widget asset set (29 files)\r\n"
        "  OpenShim.ini                  mod entry ([WORKSHOP] mapType = \"mod\")\r\n"
        "\r\n"
        "The runtime stages auto-updates from THIS item (kWorkshopItemId =\r\n"
        "3853755357 in src/patches/openshim_updater.cpp).\r\n"
        "\r\n"
        "Note: this item ships DLLs. Valve hosts CR's DLL mod, but publishing your own\r\n"
        "is at your own name and risk.\r\n")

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
