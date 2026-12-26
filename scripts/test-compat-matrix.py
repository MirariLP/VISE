#!/usr/bin/env python3
"""Offline compatibility and packaging regression checks.

Verifies the ViceHook export ordinal map, the bundled Kerosene manifest,
the absence of live Kerosene downloads in Install-VISE.cmd, clip-dictionary
round-trips, and the runner bundle's Kerosene sanitizer. Stdlib only.

    py -3 -I scripts/test-compat-matrix.py
"""

from __future__ import annotations

import json
import pathlib
import re
import struct
import sys
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "stream-anim"))

import zcd_inspect  # noqa: E402
import zcd_write  # noqa: E402

VBASE = 0x50000000

# Frozen ScriptHookV-compatible ordinal map. Renumbering any of these breaks
# already-shipped .asi plugins that import by ordinal.
HISTORICAL_ORDINALS: dict[str, int] = {
    "addStoryCash": 1,
    "blockGameInput": 2,
    "createTexture": 3,
    "drawImage": 4,
    "drawRect": 5,
    "drawText": 6,
    "flowRun": 7,
    "getGameBase": 8,
    "getGameVersion": 9,
    "getHookVersion": 10,
    "getPadState": 11,
    "giveWeapon": 12,
    "keyboardHandlerRegister": 13,
    "keyboardHandlerUnregister": 14,
    "logLine": 15,
    "nativeCall": 16,
    "nativeExists": 17,
    "nativeInit": 18,
    "nativePush64": 19,
    "scriptRegister": 20,
    "scriptRegisterAdditionalThread": 21,
    "scriptUnregister": 22,
    "scriptWait": 23,
    "showNotification": 24,
    "spawnObject": 25,
    "spawnPed": 26,
    "spawnVehicle": 27,
    "vise_compat_vicehook_get_stats": 28,
    "vise_compat_vicehook_init": 29,
    "vise_compat_vicehook_set_native_exists": 30,
    "vise_compat_vicehook_shutdown": 31,
    "addVehiclePart": 32,
    "autosaveRunning": 33,
    "blockGameKey": 34,
    "dropHeldSaves": 35,
    "gameInView": 36,
    "gameStoryKnown": 37,
    "getGameBuildName": 38,
    "getHookBuild": 39,
    "getHookKey": 40,
    "getLayerName": 41,
    "getLogPath": 42,
    "getNativeCount": 43,
    "getPatterns": 44,
    "getPluginCount": 45,
    "getPluginInfo": 46,
    "getVehicleParts": 47,
    "holdGameSaves": 48,
    "pluginsReload": 49,
    "removeVehiclePart": 50,
    "requestPluginReload": 51,
    "setHookKey": 52,
    "setPerfLog": 53,
    "vise_compat_vicehook_configure": 54,
    "drawTextFont": 55,
    "drawPoly": 56,
    "drawLine": 57,
    "beginMask": 58,
    "endMask": 59,
    "drawImageAdd": 60,
    "preloadTextures": 61,
    "releaseTexture": 62,
    "keyToText": 63,
    "getTextWidth": 64,
    "unloadHandlerRegister": 65,
    "nativeWatch": 66,
    "phoneAppAdd": 67,
    "phoneAppRemove": 68,
    "phoneAppShown": 69,
    "mapMarkerAdd": 70,
    "mapMarkerAddForEntity": 71,
    "mapMarkerMove": 72,
    "mapMarkerRemove": 73,
    "mapMarkerName": 74,
    "getFlowState": 75,
    "setFlowRunning": 76,
    "getFlowActiveNodes": 77,
    "createTextureFromPixels": 78,
    "setTexturePixels": 79,
    "getPadKind": 80,
    "getMouseState": 81,
    "getHookFeature": 82,
    "createFont": 83,
    "getTextWidthFont": 84,
    "getImageInfo": 85,
    "drawImageFrame": 86,
    "textLabelSet": 87,
    "textLabelClear": 88,
    "textLabelGet": 89,
    "memRead": 90,
    "memWrite": 91,
    "gameImageSet": 92,
    "getGameImage": 93,
    "hudPrompt": 94,
    "hudPromptFor": 95,
    "hudPromptPressed": 96,
    "hudPromptShown": 97,
    "hudPromptDelete": 98,
    "audioPlay": 99,
    "audioPlayAt": 100,
    "audioError": 101,
    "audioStop": 102,
    "audioVolume": 103,
    "audioPlaying": 104,
    "audioState": 105,
    "audioMove": 106,
    "mapMarkerColour": 107,
    "mapMarkerSprite": 108,
    "mapMarkerScale": 109,
    "mapMarkerInfo": 110,
    "giveItem": 111,
    "worldGetAll": 112,
    "spawnPedOutfit": 113,
    "hudObjective": 114,
    "hudObjectiveClear": 115,
    "hudObjectiveGet": 116,
    "hudHint": 117,
    "hudHintClear": 118,
    "hudMessageStatus": 119,
    "hudSubtitle": 120,
    "hudSubtitleClear": 121,
    "hudSubtitleCount": 122,
    "hudNotice": 123,
    "hudNoticeClear": 124,
    "outfitSave": 125,
    "outfitApply": 126,
    "outfitRelease": 127,
    "timecycleSet": 128,
    "timecycleClear": 129,
    "moneyGet": 130,
    "moneyAdd": 131,
    "eventSubscribe": 132,
    "eventUnsubscribe": 133,
    "eventEmit": 134,
    "menuPageAdd": 135,
    "menuItemAdd": 136,
    "menuItemSet": 137,
    "menuPageOpen": 138,
    "menuRegistryVersion": 139,
    "menuPageList": 140,
    "menuPageInfo": 141,
    "menuItemInfo": 142,
    "menuItemUse": 143,
    "menuTakeOpen": 144,
    "presentRegister": 145,
    "presentUnregister": 146,
    "presentSeen": 147,
    "hookInstall": 148,
    "hookRemove": 149,
    "patternFind": 150,
    "getPluginTime": 151,
    "rpfModInstall": 152,
    "rpfModUninstall": 153,
    "rpfModList": 154,
    "rpfModJobState": 155,
    "rpfModJobOutput": 156,
    "rpfModInfo": 157,
    "drawImagePart": 158,
    "gameAtlas": 159,
    "gameAtlasError": 160,
    "gameAtlasFont": 161,
    "gameAtlasGlyph": 162,
    "gameAtlasIcon": 163,
    "gameAtlasIconName": 164,
    "gameAtlasAt": 165,
    "gameAtlasAtError": 166,
    "gameAtlasAtGlyph": 167,
    "gameAtlasAtIcon": 168,
    "gameAtlasSdf": 169,
    "gameAtlasSdfError": 170,
    "gameAtlasSdfGlyph": 171,
    "drawImagePartSdf": 172,
    "pedBoneRotationSet": 173,
    "pedBoneRotationClear": 174,
    "pictureDictionaryLoad": 175,
    "mapSpriteAdd": 176,
    "mapSpriteSwap": 177,
    "mapSpriteRestore": 178,
    "uiPictureSwap": 179,
    "uiPictureRestore": 180,
    "itemCount": 181,
    "itemAwardGrant": 182,
    "shopItemAdd": 183,
    "shopItemRemove": 184,
    "shopItems": 185,
    "streamFiles": 186,
    "timecycleVarGet": 187,
    "timecycleVarSet": 188,
    "timecycleVarClear": 189,
    "scriptList": 190,
    "scriptStatics": 191,
    "scriptFunctionCall": 192,
    "scriptNativeAs": 193,
    "gameFn": 194,
    "gameFieldInfo": 195,
    "gameFieldGet": 196,
    "gameFieldSet": 197,
    "inputClaim": 198,
    "inputRelease": 199,
    "inputConflicts": 200,
    "inputClaimsText": 201,
    "vehicleModFits": 202,
    "animSceneMake": 203,
    "animSceneRelease": 204,
    "animSceneBind": 205,
    "animSceneStart": 206,
    "animSceneEnter": 207,
    "animSceneState": 208,
    "animSceneSet": 209,
    "animSceneGet": 210,
    "animSceneList": 211,
    "phoneReminders": 212,
    "layerBegin": 213,
    "layerEnd": 214,
    "layerDraw": 215,
    "layerFree": 216,
    "inputOwnerPush": 217,
    "inputOwnerPop": 218,
    "inputOwnerIsTop": 219,
    "inputOwnerTop": 220,
    "entityOwnerSet": 221,
    "entityOwnerGet": 222,
    "entitiesOwnedBy": 223,
    "radioStationAdd": 224,
    "radioStationRemove": 225,
    "radioStationIcon": 226,
    "radioStationTune": 227,
    "radioStationNow": 228,
    "phoneScreenShow": 229,
    "phoneScreenOpen": 230,
    "phoneHomeApps": 231,
    "phoneFocusedApp": 232,
    "phoneHomeStatus": 233,
    "phoneHomeGeneration": 234,
    "pedBoneTransformSet": 235,
    "pedBoneTransformClear": 236,
    "pauseRowAdd": 237,
    "pauseRowRemove": 238,
    "pauseRowInfo": 239,
    "pauseRowPass": 240,
    "alertOpen": 241,
    "alertUpdate": 242,
    "alertPoll": 243,
    "alertState": 244,
    "alertClose": 245,
    "settingsSectionAdd": 246,
    "settingsSectionRemove": 247,
    "settingsRowAdd": 248,
    "settingsRowRemove": 249,
    "itemInfoAdd": 250,
    "itemInfoRemove": 251,
    "itemInfoHas": 252,
    "itemPriceAdd": 253,
    "itemPriceRemove": 254,
    "itemPriceHas": 255,
    "wardrobeItems": 256,
    "wheelItemAdd": 257,
    "wheelItemRemove": 258,
    "wheelItemHas": 259,
    "phoneThreads": 260,
    "phoneMessages": 261,
    "phoneMessageState": 262,
    "poolCapacity": 263,
    "vehicleHandlingSet": 264,
    "vehicleHandlingGet": 265,
    "vehicleHandlingReset": 266,
    "drawGradient": 267,
    "clipBegin": 268,
    "clipEnd": 269,
    "textStyleCreate": 270,
    "drawTextStyled": 271,
    "scriptSpawnCount": 272,
    "scriptSpawnCounts": 273,
    "vehiclePlateGet": 274,
    "vehiclePlateSet": 275,
    "drawGameText": 276,
    "getPluginNeeds": 277,
    "supportBundle": 278,
    "paintNearest": 279,
    "vehiclePaintNearest": 280,
    "cameraViewMode": 281,
    "cameraViewModeSet": 282,
    "vehiclePedal": 283,
    "captureScreen": 284,
    "captureScreenState": 285,
    "getTextHeight": 286,
    "keyIsDown": 287,
    "holdGamePad": 288,
    "worldToScreen": 289,
    "worldGetNear": 290,
    "raycast": 291,
    "pedBonesSet": 292,
    "gameState": 293,
    "configGetInt": 294,
    "configGetFloat": 295,
    "configGetBool": 296,
    "configGetString": 297,
    "configSet": 298,
    "configVersion": 299,
    "modLog": 300,
    "configGetStringIn": 301,
    "configSetIn": 302,
    "configVersionIn": 303,
    "modLogIn": 304,
    "phoneAppBadge": 305,
    "getModAside": 306,
    "turnPluginOn": 307,
    "holdPauseSave": 308,
    "pauseSavesRefused": 309,
    "savesState": 310,
    "savesInfo": 311,
    "savesList": 312,
    "savesBackup": 313,
    "savesRestore": 314,
    "savesCancel": 315,
}

_EXPORT_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s+@(\d+)\s*$")
_LIVE_DOWNLOAD_RE = re.compile(
    r"\bInvoke-WebRequest\b|\bInvoke-RestMethod\b|api\.github\.com/repos/ACDevkit/Kerosene",
    re.IGNORECASE,
)
_SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
_KEROSENE_SCHEMA = "vise.bundled_kerosene.v1"
_STRIPPED_LEAVES = frozenset({"ViceHook.dll", "xinput1_4.dll", "SDL3.dll"})
_UPDATER_DIR_RE = re.compile(r"(^|/)(\.data|updater)(/|$)")
_UPDATER_SCRIPT_RE = re.compile(r"(^|/)update\.(bat|sh)$", re.IGNORECASE)


def parse_def_exports(text: str) -> tuple[list[tuple[str, int]], list[str]]:
    """Return (name, ordinal) rows and parse errors. Does not check the historical map."""
    rows: list[tuple[str, int]] = []
    errors: list[str] = []
    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.split(";", 1)[0].strip()
        if not line or line.upper() in {"LIBRARY VICEHOOK", "EXPORTS"} or line.upper().startswith("LIBRARY "):
            continue
        match = _EXPORT_RE.match(line)
        if match is None:
            errors.append(f"line {lineno}: unrecognized export {raw!r}")
            continue
        rows.append((match.group(1), int(match.group(2))))
    return rows, errors


def ordinal_map_errors(rows: list[tuple[str, int]]) -> list[str]:
    """Require exactly the historical @1..@77 map: no gaps, dupes, or renumbering."""
    errors: list[str] = []
    by_name: dict[str, int] = {}
    by_ord: dict[int, str] = {}
    for name, ordinal in rows:
        if name in by_name:
            errors.append(f"duplicate export name {name}")
        else:
            by_name[name] = ordinal
        if ordinal in by_ord:
            errors.append(f"duplicate ordinal @{ordinal} ({by_ord[ordinal]} and {name})")
        else:
            by_ord[ordinal] = name
    for ordinal in range(1, len(HISTORICAL_ORDINALS) + 1):
        name = by_ord.get(ordinal)
        if name is None:
            errors.append(f"missing historical ordinal @{ordinal}")
            continue
        expected = next((n for n, o in HISTORICAL_ORDINALS.items() if o == ordinal), None)
        if expected is None or name != expected:
            errors.append(f"ordinal @{ordinal} renumbered to {name}, historical export is {expected}")
    for name, ordinal in by_name.items():
        historical = HISTORICAL_ORDINALS.get(name)
        if historical is None:
            errors.append(f"unexpected export {name} @{ordinal}")
        elif historical != ordinal:
            errors.append(f"{name} renumbered from @{historical} to @{ordinal}")
    if len(rows) != len(HISTORICAL_ORDINALS):
        errors.append(f"expected {len(HISTORICAL_ORDINALS)} exports, found {len(rows)}")
    return errors


def kerosene_manifest_errors(doc: object) -> list[str]:
    errors: list[str] = []
    if not isinstance(doc, dict):
        return ["manifest is not a JSON object"]
    if doc.get("schema") != _KEROSENE_SCHEMA:
        errors.append(f"schema is {doc.get('schema')!r}, expected {_KEROSENE_SCHEMA!r}")
    repo = doc.get("repo")
    tag = doc.get("tag")
    asset = doc.get("asset")
    url = doc.get("url")
    if not isinstance(repo, str) or not repo or "/" not in repo or repo.startswith("/"):
        errors.append(f"repo is not an owner/name slug: {repo!r}")
        repo = None
    if not isinstance(tag, str) or not tag or "/" in tag or tag.startswith("."):
        errors.append(f"tag is not a release tag: {tag!r}")
        tag = None
    if not isinstance(asset, str) or not asset or "/" in asset or "\\" in asset:
        errors.append(f"asset is not a single file name: {asset!r}")
        asset = None
    if not isinstance(url, str) or not url.startswith("https://"):
        errors.append(f"url is not HTTPS: {url!r}")
    elif repo and tag and asset:
        expected = f"https://github.com/{repo}/releases/download/{tag}/{asset}"
        if url != expected:
            errors.append(f"url {url!r} does not match repo/tag/asset ({expected})")
        if not url.startswith("https://github.com/"):
            errors.append("download url is not on github.com")
    sha = doc.get("sha256")
    if not isinstance(sha, str) or _SHA256_RE.fullmatch(sha) is None:
        errors.append("sha256 must be 64 lowercase hex characters")
    if doc.get("license") != "MIT":
        errors.append(f"license is {doc.get('license')!r}, expected 'MIT'")
    return errors


def live_download_hits(text: str) -> list[str]:
    return [m.group(0) for m in _LIVE_DOWNLOAD_RE.finditer(text)]


def kerosene_pack_decision(norm: str) -> str:
    """Mirror New-SanitizedKerosenePayload: 'asi', 'tree', 'license', or 'drop'.

    Paths are zip-normalized (forward slashes, no leading slash). The leaf DLLs
    and updater scripts are dropped before the keep rules run.
    """
    norm = norm.replace("\\", "/").lstrip("/")
    if not norm or norm.endswith("/"):
        return "drop"
    if re.search(r"[:\x00-\x1f]|(^|/)(\.{1,2})(/|$)|//|[. ](/|$)", norm):
        return "drop"
    leaf = norm.rsplit("/", 1)[-1]
    if leaf in _STRIPPED_LEAVES:
        return "drop"
    if re.fullmatch(r"(?:[^/]+/)?mods/Kerosene\.asi", norm, re.IGNORECASE) or norm.lower() == "kerosene.asi":
        return "asi"
    tree = re.fullmatch(r"(?:[^/]+/)?mods/Kerosene/(.+)", norm, re.IGNORECASE)
    if tree is None:
        tree = re.fullmatch(r"Kerosene/(.+)", norm, re.IGNORECASE)
    if tree is not None:
        sub = tree.group(1)
        if not sub or _UPDATER_DIR_RE.search(sub) or _UPDATER_SCRIPT_RE.search(sub):
            return "drop"
        return "tree"
    if re.fullmatch(r"(?:[^/]+/)?licenses/Kerosene-LICENSE\.txt", norm, re.IGNORECASE):
        return "license"
    return "drop"


def _clip_stem(name: str) -> str:
    if name.startswith("pack:/") and name.endswith(".clip"):
        return name[len("pack:/"):-len(".clip")]
    return name


def _sample_clips() -> list[dict]:
    # Bones are deliberately unsorted. genericControl varies so it stays kind 4.
    return [{
        "name": "pose",
        "fps": 30,
        "frames": 4,
        "tracks": [
            {"bone": "skel_z", "kind": "boneRotation", "keyframes": [[0, 0, 0, 1]]},
            {"bone": "skel_a", "kind": "boneRotation", "keyframes": [[0, 0, 0, 1]]},
            {"bone": "skel_m", "kind": "boneTranslation", "keyframes": [[0, 0, 0], [0, 0.2, 0]]},
            {"bone": "skel_b", "kind": "boneTranslation", "keyframes": [[1, 0, 0]]},
            {"bone": "dof_face", "kind": "genericControl", "keyframes": [0.0, 0.25, 0.5, 1.0]},
        ],
    }]


class ViceHookOrdinalTests(unittest.TestCase):
    def test_committed_def_is_historical_map(self):
        text = (REPO_ROOT / "compat" / "vicehook" / "vicehook.def").read_text(encoding="utf-8")
        rows, parse_errors = parse_def_exports(text)
        self.assertEqual(parse_errors, [])
        self.assertEqual(ordinal_map_errors(rows), [])
        self.assertEqual({name: ordinal for name, ordinal in rows}, HISTORICAL_ORDINALS)
        ordinals = [ordinal for _, ordinal in rows]
        self.assertEqual(sorted(ordinals), list(range(1, len(HISTORICAL_ORDINALS) + 1)))
        self.assertEqual(len(ordinals), len(set(ordinals)))
        self.assertEqual(len({name for name, _ in rows}), len(HISTORICAL_ORDINALS))

    def test_duplicate_ordinal_and_name_are_rejected(self):
        rows = list(HISTORICAL_ORDINALS.items())
        rows[1] = (rows[1][0], 1)  # blockGameInput steals @1
        errors = ordinal_map_errors(rows)
        self.assertTrue(any("duplicate ordinal @1" in e for e in errors))
        self.assertTrue(any("missing historical ordinal @2" in e for e in errors))

        swapped = [(name, 2 if ordinal == 1 else 1 if ordinal == 2 else ordinal)
                   for name, ordinal in HISTORICAL_ORDINALS.items()]
        renumbered = ordinal_map_errors(swapped)
        self.assertTrue(any("renumbered" in e for e in renumbered))

        dup_name = list(HISTORICAL_ORDINALS.items()) + [("addStoryCash", 1)]
        self.assertTrue(any("duplicate export name addStoryCash" in e for e in ordinal_map_errors(dup_name)))

    def test_gap_and_extra_export_are_rejected(self):
        dropped = [(n, o) for n, o in HISTORICAL_ORDINALS.items() if o != 77]
        errors = ordinal_map_errors(dropped)
        self.assertTrue(any("missing historical ordinal @77" in e for e in errors))
        extra = list(HISTORICAL_ORDINALS.items()) + [("brandNewExport", len(HISTORICAL_ORDINALS) + 1)]
        self.assertTrue(any("unexpected export brandNewExport" in e for e in ordinal_map_errors(extra)))

    def test_garbage_line_is_rejected(self):
        text = "LIBRARY ViceHook\nEXPORTS\n    not an export\n    scriptRegister @20\n"
        rows, errors = parse_def_exports(text)
        self.assertEqual(rows, [("scriptRegister", 20)])
        self.assertTrue(errors)


class KeroseneManifestTests(unittest.TestCase):
    def test_committed_manifest(self):
        path = REPO_ROOT / "packaging" / "kerosene.json"
        doc = json.loads(path.read_text(encoding="utf-8"))
        self.assertEqual(kerosene_manifest_errors(doc), [])
        self.assertEqual(doc["schema"], _KEROSENE_SCHEMA)
        self.assertEqual(doc["license"], "MIT")
        self.assertEqual(
            doc["url"],
            f"https://github.com/{doc['repo']}/releases/download/{doc['tag']}/{doc['asset']}",
        )
        self.assertEqual(len(doc["sha256"]), 64)
        self.assertEqual(doc["sha256"], doc["sha256"].lower())

    def test_rejects_bad_url_hash_and_license(self):
        good = {
            "schema": "vise.bundled_kerosene.v1",
            "repo": "ACDevkit/Kerosene",
            "tag": "v0.12.1-alpha",
            "asset": "Kerosene-0.12.1-alpha-larp.zip",
            "url": "https://github.com/ACDevkit/Kerosene/releases/download/v0.12.1-alpha/Kerosene-0.12.1-alpha-larp.zip",
            "sha256": "c" * 64,
            "license": "MIT",
        }
        http = dict(good, url="http://github.com/ACDevkit/Kerosene/releases/download/v0.12.1-alpha/Kerosene-0.12.1-alpha-larp.zip")
        self.assertTrue(any("not HTTPS" in e for e in kerosene_manifest_errors(http)))
        mismatch = dict(good, tag="v9.9.9")
        self.assertTrue(any("does not match" in e for e in kerosene_manifest_errors(mismatch)))
        upper = dict(good, sha256="C" * 64)
        self.assertTrue(any("sha256" in e for e in kerosene_manifest_errors(upper)))
        short = dict(good, sha256="ab")
        self.assertTrue(any("sha256" in e for e in kerosene_manifest_errors(short)))
        licensed = dict(good, license="Apache-2.0")
        self.assertTrue(any("license" in e for e in kerosene_manifest_errors(licensed)))
        schema = dict(good, schema="vise.bundled_kerosene.v0")
        self.assertTrue(any("schema" in e for e in kerosene_manifest_errors(schema)))
        self.assertTrue(kerosene_manifest_errors([]))


class InstallerOfflineTests(unittest.TestCase):
    def test_install_cmd_has_no_live_downloads(self):
        text = (REPO_ROOT / "scripts" / "Install-VISE.cmd").read_text(encoding="utf-8")
        self.assertEqual(live_download_hits(text), [])

    def test_detector_catches_each_live_call(self):
        samples = (
            "powershell -Command Invoke-WebRequest https://example.invalid/a.zip",
            "Invoke-RestMethod -Uri $u",
            "curl https://api.github.com/repos/ACDevkit/Kerosene/releases/latest",
            "invoke-webrequest -usebasicparsing",
        )
        for sample in samples:
            self.assertTrue(live_download_hits(sample), sample)
        self.assertEqual(live_download_hits("echo offline bundled kerosene"), [])
        # A longer identifier must not trip the cmdlet word boundary.
        self.assertEqual(live_download_hits("NotInvoke-WebRequestExtra"), [])


class ZcdRoundTripTests(unittest.TestCase):
    def test_buckets_placement_page_map_and_tracks(self):
        clips = _sample_clips()
        for buckets in (1, 11):
            blob = zcd_write.compile_clips("compat_dict", clips, bucket_count=buckets)
            report = zcd_inspect.inspect_bytes(blob)
            self.assertTrue(report["valid"], report.get("errors"))
            self.assertEqual(report["bucket_count"], buckets)
            image = blob[16:16 + (struct.unpack_from("<I", blob, 8)[0] & 0xFFF0)]
            page_map = struct.unpack_from("<Q", image, 0x08)[0]
            self.assertNotEqual(page_map, 0)
            self.assertGreaterEqual(page_map, VBASE)
            self.assertLess(page_map - VBASE, len(image))

            dict_hash = zcd_write.joaat("compat_dict")
            clip_hash = zcd_write.joaat("pose")
            expected_slot = ((dict_hash << 32) | clip_hash) % buckets
            buckets_off = struct.unpack_from("<Q", image, 0x48)[0] - VBASE
            node = struct.unpack_from("<Q", image, buckets_off + expected_slot * 8)[0]
            self.assertNotEqual(node, 0)
            key, pad = struct.unpack_from("<II", image, node - VBASE)
            self.assertEqual(key, clip_hash)
            self.assertEqual(pad, dict_hash)
            # Every other bucket is empty for this single clip.
            for slot in range(buckets):
                ptr = struct.unpack_from("<Q", image, buckets_off + slot * 8)[0]
                if slot == expected_slot:
                    self.assertEqual(ptr, node)
                else:
                    self.assertEqual(ptr, 0)

            anim = report["clips"][0]["anims"][0]
            rotations = [t for t in anim["tracks"] if t["kind"] == zcd_write.TRACKS["boneRotation"][0]]
            translations = [t for t in anim["tracks"] if t["kind"] == zcd_write.TRACKS["boneTranslation"][0]]
            self.assertEqual([t["bone"] for t in rotations], sorted(t["bone"] for t in rotations))
            self.assertEqual([t["bone"] for t in translations], sorted(t["bone"] for t in translations))
            self.assertEqual(
                [t["bone"] for t in rotations],
                sorted(zcd_write.joaat(n) for n in ("skel_root", "skel_z", "skel_a")),
            )
            ctrl = next(t for t in anim["tracks"] if t["kind"] == 0x2DEEFADD)
            self.assertEqual(ctrl["format"], 4)
            self.assertEqual(ctrl["bone"], zcd_write.joaat("dof_face"))
            self.assertTrue(any(c["kind"] == 4 for c in anim["blocks"][0]["channels"]))
            self.assertEqual(_clip_stem(report["clips"][0]["name"]), "pose")

    def test_null_page_map_and_misbucket_fail(self):
        blob = bytearray(zcd_write.compile_clips("compat_dict", _sample_clips(), bucket_count=11))
        # pgBasePageMap at dictionary +0x08. Dictionary is the first object.
        struct.pack_into("<Q", blob, 16 + 0x08, 0)
        dead = zcd_inspect.inspect_bytes(bytes(blob))
        self.assertFalse(dead["valid"])
        self.assertTrue(any("pgBasePageMap" in e for e in dead["errors"]))

        blob = zcd_write.compile_clips("compat_dict", _sample_clips(), bucket_count=11)
        image_off = 16
        image = blob[image_off:]
        dict_hash = zcd_write.joaat("compat_dict")
        clip_hash = zcd_write.joaat("pose")
        slot = ((dict_hash << 32) | clip_hash) % 11
        wrong = (slot + 1) % 11
        buckets_off = struct.unpack_from("<Q", image, 0x48)[0] - VBASE
        node = struct.unpack_from("<Q", image, buckets_off + slot * 8)[0]
        broken = bytearray(blob)
        struct.pack_into("<Q", broken, image_off + buckets_off + slot * 8, 0)
        struct.pack_into("<Q", broken, image_off + buckets_off + wrong * 8, node)
        bad = zcd_inspect.inspect_bytes(bytes(broken))
        self.assertFalse(bad["valid"])
        self.assertTrue(any("expected bucket" in e for e in bad["errors"]))


class KerosenePackStripTests(unittest.TestCase):
    def test_script_strips_hook_dlls_and_updaters(self):
        text = (REPO_ROOT / "scripts" / "package-runner-bundle.ps1").read_text(encoding="utf-8")
        self.assertIn("New-SanitizedKerosenePayload", text)
        self.assertIn("'ViceHook.dll', 'xinput1_4.dll', 'SDL3.dll'", text)
        self.assertIn("optional/kerosene.zip", text)
        self.assertIn(r"(^|/)(\.data|updater)(/|$)", text)
        self.assertIn(r"(^|/)update\.(bat|sh)$", text)

        kept_asi = (
            "mods/Kerosene.asi",
            "Kerosene.asi",
            "Kerosene-0.12.1-alpha-larp/mods/Kerosene.asi",
            "Kerosene-0.14.5-alpha-larp/mods/Kerosene.asi",
            "Kerosene-0.15.0-alpha-larp/mods/Kerosene.asi",
        )
        kept_tree = (
            "mods/Kerosene/scripts/main.lua",
            "mods/Kerosene/locations_surveyed.txt",
            "Kerosene/config.ini",
            "drop/mods/Kerosene/readme.txt",
        )
        dropped = (
            "ViceHook.dll",
            "mods/ViceHook.dll",
            "bin/xinput1_4.dll",
            "SDL3.dll",
            "mods/Kerosene/updater/update.exe",
            "mods/Kerosene/updater/install.bat",
            "mods/Kerosene/updater/install.sh",
            "mods/Kerosene/.data/cache.bin",
            "mods/Kerosene/update.bat",
            "mods/Kerosene/update.sh",
            "mods/Kerosene/themes/update.bat",
            "mods/Kerosene/UPDATE.BAT",
            "mods/Kerosene/SDL3.dll",
            "Kerosene/updater/payload.bin",
            "random/note.txt",
            "../mods/Kerosene.asi",
            "mods//Kerosene.asi",
        )
        for path in kept_asi:
            self.assertEqual(kerosene_pack_decision(path), "asi", path)
        for path in kept_tree:
            self.assertEqual(kerosene_pack_decision(path), "tree", path)
        self.assertEqual(
            kerosene_pack_decision("licenses/Kerosene-LICENSE.txt"),
            "license",
        )
        for path in dropped:
            self.assertEqual(kerosene_pack_decision(path), "drop", path)

    def test_backslashes_normalize_before_the_leaf_check(self):
        self.assertEqual(kerosene_pack_decision("mods\\Kerosene\\update.bat"), "drop")
        self.assertEqual(kerosene_pack_decision("\\mods\\Kerosene.asi"), "asi")
        self.assertEqual(kerosene_pack_decision("mods\\xinput1_4.dll"), "drop")


if __name__ == "__main__":
    unittest.main(verbosity=2)
