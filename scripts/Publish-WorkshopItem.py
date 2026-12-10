r"""Publish or update the OpenShim Workshop item through the running Steam client.

Why not the official "Battlezone 98 Redux - Uploader Tool"? It refuses any
content folder with subfolders other than language overrides (".otf, .des,
.inf, .wav, .txt"), and this item ships openshim\ and OpenShimPayload\ asset
folders. The Campaign Reimagined item is published the same way this script
does: through the Battlezone Modding Toolbox's Steamworks path -- the game's
32-bit steam_api.dll driven by a 32-bit PowerShell helper under the Steam
client's own login. No SteamCMD, no password, no Steam Guard.

Usage:
    python scripts/Publish-WorkshopItem.py                 # create a new private item
    python scripts/Publish-WorkshopItem.py --item 3853755357 --visibility 2
    python scripts/Publish-WorkshopItem.py --item 3853755357 --visibility 0   # make public

Visibility: 0 public, 1 friends, 2 private, 3 unlisted (-1 keep).
"""
import argparse
import os
import sys

parser = argparse.ArgumentParser(description="Publish the OpenShim Workshop item via the running Steam client.")
parser.add_argument("--item", default="0", help="Workshop item id ('0' creates a new item)")
parser.add_argument("--visibility", default="2", help="0 public, 1 friends, 2 private, 3 unlisted, -1 keep")
parser.add_argument("--title", default="OpenShim \u2013 Extended Caps, Regen, AI Scale")
parser.add_argument("--appid", default="301650", help="Battlezone 98 Redux")
parser.add_argument("--pkg", default=os.path.join(os.path.expanduser("~"), "Desktop", "OpenShim-Workshop"),
                    help="package folder holding 'openshim/' and 'preview.jpg' (and DESCRIPTION.txt when present)")
parser.add_argument("--toolbox", default=os.environ.get(
    "BZ_TOOLBOX",
    os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))),
                 "Battlezone98_Modding_Toolbox")),
    help="Battlezone Modding Toolbox checkout (sibling 'Battlezone98_Modding_Toolbox' by default)")
parser.add_argument("--note", default="", help="change note")
args = parser.parse_args()

sys.path.insert(0, args.toolbox)
from bztoolbox.modules.publishing.steamworks_tags import SteamworksTagUpdater

description = ""
desc_path = os.path.join(args.pkg, "DESCRIPTION.txt")
if os.path.isfile(desc_path):
    with open(desc_path, encoding="utf-8") as f:
        description = f.read()

updater = SteamworksTagUpdater(logger=lambda m: print("[toolbox]", m, flush=True))
dll = updater.helper_available(base_dir=args.toolbox)
if not dll:
    sys.exit("No Battlezone 98 Redux steam_api.dll found (game or uploader tool); is Steam installed?")
print("[driver] steam_api.dll:", dll, flush=True)
if not os.path.isdir(os.path.join(args.pkg, "openshim")):
    sys.exit("Content folder not found: " + os.path.join(args.pkg, "openshim"))

result = updater.publish_item(
    args.appid, args.item,
    title=args.title,
    description=description,
    content_folder=os.path.join(args.pkg, "openshim"),
    preview_path=os.path.join(args.pkg, "preview.jpg"),
    tags=None,
    visibility=int(args.visibility),
    change_note=args.note,
    init_app_id=args.appid,
    base_dir=args.toolbox,
    timeout_seconds=3600,
    on_progress=lambda p: print("[progress]", p, flush=True),
    on_created=lambda i, legal: print("[created]", i, "needs_legal_agreement=", legal, flush=True),
)
print("[result]", result, flush=True)
print("[url] https://steamcommunity.com/sharedfiles/filedetails/?id=" + str(result["publishedfileid"]), flush=True)
