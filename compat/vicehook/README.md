# ViceHook compatibility ABI

The bridge reports `getHookVersion() == 0x002200` (`0.34.0-compat`) and exports
315 names. Five are VISE host bindings. The remaining 310 cover all 196 SDK
functions through 0.20.0, 74 bridged functions from 0.21.0 through 0.29.2
(including `captureScreen` / `captureScreenState`, `vehicleModFits`, overlay
layers/styled text/game-font text/gradients/clips, vehicle plates, nearest
palette paints, plugin manifest needs & support bundles, entity pool capacity &
per-script spawn counts, per-vehicle handling overrides, on-foot camera view
mode, driver pedal inputs, input/entity ownership, radio stations, phone
home/screen/messages, ped bone transforms, pause rows, alerts, Settings rows,
item info/price cloning, wardrobe listing, and weapon wheel items), all 10
functions from 0.30.0 (`animScene*` and `phoneReminders`), and 30 bridged
functions from 0.31.0 through 0.34.0 (`holdGamePad`, `getTextHeight`,
`keyIsDown`, `worldToScreen`, `worldGetNear`, `raycast`, `pedBonesSet`,
`gameState`, `configGet*`/`configSet*`/`configVersion*`/`modLog*`,
`phoneAppBadge`, `getModAside`, `turnPluginOn`, `holdPauseSave`,
`pauseSavesRefused`, and `saves*`).
The version alone cannot tell a plugin whether every function it imports is
available.

[`vicehook.def`](vicehook.def) fixes VISE ordinals 1 through 315. The
[0.17.0 list](exports0170.inc) contains 152 names and the
[0.20.0 list](exports0200.inc) adds 44. The later declarations live in
[`sdk/compat/vicehook/main.h`](../../sdk/compat/vicehook/main.h).
C11 fixtures check public constants and structure layouts.

## Loading with upstream ViceHook

If a single upstream `ViceHook.dll` is already active, VISE leaves its host
state alone. It checks the script and native entry points and, when present,
the packed version returned by `getHookVersion` (at least 0.1.0). It checks
each mod's named imports, including delay imports and local dependencies,
before Windows loads the mod. VISE skips resident filenames. Only mods loaded
by VISE receive a load notification from VISE.

Use named imports for portability. For example, ordinal 20 is `scriptRegister`
in this bridge and `audioPlayAt` in upstream 0.30.0. VISE rejects ordinal
imports when delegating because the intended function cannot be verified.

## Missing SDK functions through 0.34.0

The [upstream ABI manifest](https://github.com/0x000NULL/vicehook/blob/v0.34.0/sdk/abi/exports.txt)
lists 351 functions, of which **41** are absent from this bridge. The
[release DLL](https://github.com/0x000NULL/vicehook/releases/tag/v0.34.0)
also exports `vise_menu_get_ext_v1`, a VISE menu integration outside the
ViceHook SDK. Use the [versioned header](https://github.com/0x000NULL/vicehook/blob/v0.34.0/sdk/inc/main.h)
for signatures, data layouts and thread requirements.

| First release | Missing | Functions |
| --- | ---: | --- |
| 0.21.0 | 9 | `drawBlur`, `catalogGet`, `catalogGetError`, `vehiclePartValue`, `updatesState`, `updatesAnswer`, `updatesCheck`, `updatesStatus`, `updatesList` |
| 0.22.0 | 2 | `thumbGet`, `thumbGetError` |
| 0.23.0 | 1 | `pedsDressed` |
| 0.25.0 | 4 | `textureSwapAdd`, `textureSwapRemove`, `textureReplace`, `textureSwapReads` |
| 0.28.1 | 5 | `pedWorn`, `pedWornRemove`, `pedWornRemoveCategories`, `pedBody`, `pedBodySet` |
| 0.29.2 | 15 | `vehicleSirenTraffic`, `weaponStatGet`, `weaponStatSet`, `weaponStatClear`, `pedAmmo`, `pedAmmoSet`, `awardAdd`, `awardRemove`, `awardHas`, `vehicleWheels`, `pedWornKeys`, `pedWornEquip`, `phoneContacts`, `phoneSims`, `phoneSimThreads` |
| 0.32.0 | 1 | `phoneCall` |
| 0.33.0 | 4 | `hudTextCard`, `hudTextCardStatus`, `hudTextCardOpened`, `hudTextCardClear` |

## Bridge behavior

The 0.16.0 text-label overrides keep a synchronized local cache and queue changes
for VISE's text-label natives on the game thread. The cache also retains original
label text for reads from other threads. Each plugin's overrides are restored on
reload. Text labels accept up to 511 UTF-8 bytes and 256 simultaneous overrides.

Prompts use the host game UI table, including an appended control-action entry.
`game-picture:` resolves pictures with an accessible source in that pipeline;
loading dictionaries return `-2`, and unavailable pictures return `-1`.
`pictureDictionaryLoad`, `uiPictureSwap`, and `uiPictureRestore` route through
the Game UI texture-set and picture-binding hooks with per-plugin cleanup on
reload.

Overlay drawing supports sub-rectangle blitting (`drawImagePart`), cached CPU
signed-distance-field rendering (`drawImagePartSdf`), linear gradients with
rounded corners and inside outlines (`drawGradient`), nested axis-aligned clip
rectangles interleaving with opacity masks (`clipBegin`/`clipEnd`), and cached
styled text with vertical ink gradients, rounded glyph outlines, blurred drop
shadows, tracking/kerning controls, proportional line spacing, and
wrap/shrink-to-fit (`textStyleCreate`/`drawTextStyled`/`drawGameText`) in
Direct2D/DirectWrite (with ABI 1.10 gradient/clip fallback on the HUD draw path;
`drawGameText` resolves installed font families or mapped DirectWrite faces and
renders through the styled-text/layer pipeline, while `gameAtlasSdf` remains
unbridged without `vicerpf.exe`). `drawBlur` remains
unbridged because blurring the live game backbuffer behind UI panels requires a
DX12 backbuffer blur pass rather than an overlay-only Direct2D surface.

The bridge normally submits a single RGBA picture to the DX12 HUD. Kerosene
v0.14.5-alpha checks for a separate `ViceHookOverlay` window and can report
`overlay not created` on this path. Check the bridge's `overlay: ready` line
for the backend and target window. If the HUD stops calling the bridge for
one second, the bridge can show the same picture in a click-through window
owned by the foreground game window (`sgaWindowClass`). This works without
shared DX12 hooks. The window closes when the HUD resumes, the game loses
focus or there is nothing to draw. `enable_overlay=false` disables both paths.

Timecycle variable overrides (`timecycleVarGet`/`Set`/`Clear`) bind to VISE's
`VISE::_GET_TIMECYCLE_VAR`, `VISE::_SET_TIMECYCLE_VAR_OVERRIDE`, and
`VISE::_CLEAR_TIMECYCLE_VAR_OVERRIDE` natives. `pedBoneRotationSet`/`Clear` and
`pedBoneTransformSet`/`Clear` bridge independently into VISE's pose FK override
service (`vise_anim_pose_api_v1` / `AnimPoseApiExt`) and
`PED::GET_PED_BONE_INDEX`. `itemCount` resolves ped inventory quantities via
`INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED`,
`INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_WITH_ITEMID`, and wardrobe queries.
`itemInfoAdd`/`Remove`/`Has`, `itemPriceAdd`/`Remove`/`Has`, and
`wardrobeItems` bridge into VISE's 1.0.2.1 item info, acquire-cost, and
wardrobe backends with per-plugin cleanup on unload. `wheelItemAdd`/`Remove`/`Has`
manage player weapon-wheel entries, emit `wheel_item_chosen` events, and keep
preexisting weapons intact. `moneyAdd` supports wallet, stash, and BuckMe
checking (`VISE::_BANK_CREDIT`), and `moneyGet` reads wallet, stash, and bank
balances when available.

Pause rows (`pauseRowAdd`/`Remove`/`Info`/`Pass`), Settings tabs/rows
(`settingsSectionAdd`/`Remove`, `settingsRowAdd`/`Remove`), and alert pages
(`alertOpen`/`Update`/`Poll`/`State`/`Close`) bridge into VISE's top-level
pause menu and Game UI surfaces (with `pauseRowPass` passing through to the
cloned Settings action and `ViceHookOnLoad` deferred registration). Radio
stations (`radioStationAdd`/`Remove`/`Icon`/`Tune`/`Now`) bridge into VISE's
Game UI radio registry, `AUDIO` tuning natives, and XAudio2 folder playlist
playback. Phone home queries (`phoneHomeApps`/`Status`/`Generation`,
`phoneFocusedApp`), message store queries (`phoneThreads`/`Messages`/
`MessageState`), and overlay-layer phone screens (`layerBegin`/`End`/`Draw`/
`Free`, `phoneScreenOpen`/`Show`) bridge into VISE's Game UI phone surface.
`phoneContacts`, `phoneSims`, `phoneSimThreads`, and `vehiclePartValue` remain
unbridged because VISE does not yet expose verified readers for stock SIM
contact tables or `vicerpf`'s wheel-step part value fields.

`inputClaim`/`Release`/`Conflicts`/`ClaimsText` and `inputOwnerPush`/`Pop`/
`IsTop`/`Top` provide thread-safe input conflict and focus-stack coordination
with per-plugin unload cleanup. `entityOwnerSet`/`Get` and `entitiesOwnedBy`
maintain shared entity ownership tags that survive plugin unload and sweep
removed entities every second.

Entity pool introspection (`poolCapacity`, `worldGetAll`) and per-script
mission entity counts (`scriptSpawnCount`, `scriptSpawnCounts`) bridge into
VISE's guarded RAGE9 entity pool natives (`VISE::_POOL_GET_CAPACITY`,
`VISE::_POOL_GET_COUNT`, `VISE::_POOL_SNAPSHOT`, `VISE::_POOL_SNAPSHOT_AT`)
together with `ENTITY::GET_ENTITY_SCRIPT`, `SCRIPT::GET_ID_OF_THIS_THREAD`, and
`SCRIPT::GET_NAME_OF_SCRIPT_WITH_THIS_ID` (`poolCapacity` also maintains a
tick-refreshed cache for off-script threads; `VH_WORLD_PICKUPS` remains
unsupported). Per-vehicle handling overrides (`vehicleHandlingGet`/`Set`/`Reset`)
bridge into `VISE::_GET_VEHICLE_HANDLING_F32`, `VISE::_SET_VEHICLE_HANDLING_F32`,
and `VISE::_RESET_VEHICLE_HANDLING`, mapping `VH_HANDLING_TOP_SPEED` to
`fInitialDriveMaxFlatVel` and accepting all 18 verified VISE handling field
hashes while honestly returning `FALSE` for unmapped `VH_HANDLING_*` fields and
restoring modified vehicles on `vehicleHandlingReset` or plugin unload.
`weaponStatGet`/`Set`/`Clear` remain unbridged because upstream targets four
float aim/recoil fields (`accuracy_spread`, `recoil_accuracy_max`,
`recoil_error_time`, `recoil_recovery_rate`) that are not yet exposed by
`VISE::_WEAPON_INFO_*` (which covers verified integer/bitfield `CWeaponInfo`
fields).

Vehicle license plates (`vehiclePlateGet`, `vehiclePlateSet`) bridge into
`VISE::_GET_VEHICLE_PLATE_TEXT` and `VISE::_SET_VEHICLE_PLATE_TEXT`, enforcing
1-to-8 `[A-Za-z0-9 ]` validation, ASCII uppercasing, and right-padding to 8
characters. Nearest-colour paint matching (`paintNearest`,
`vehiclePaintNearest` — completing all 0.27.0 SDK exports) computes CIE76
Delta E in CIELAB D65 over a cached 5-slot palette populated from the live
1.0.2.1 mod-item catalog + `VEHICLE::_GET_PURCHASABLE_PAINT_RGB` (with a
`VISE::_GET_PAINT_COUNT` / `_GET_PAINT_INFO_AT` / `_GET_PAINT_RGB` fallback on
non-live hosts) and applies matches via `addVehiclePart`. On-foot camera view mode
(`cameraViewMode`, `cameraViewModeSet`) uses the signature-verified 1.0.2.1
on-foot camera component capture path with lazy arming, immediate disarm once
captured, and automatic restoration on `-1`, plugin unload, or shutdown (plus a
camera-native fallback on non-live hosts). Driver pedal overrides
(`vehiclePedal`, `VH_PEDAL_GAS` / `VH_PEDAL_BRAKE`) drive
`VEHICLE::_SET_VEHICLE_CONTROL_INPUT_FLOAT` (`0xEA0151DC` throttle /
`0x0E83633C` brake) with 1..200 ms per-tick hold and unload cleanup. Plugin
manifest requirements (`getPluginNeeds`, `VH_PLUGIN_NEEDS`) parse
`<stem>.manifest.ini` (`min_vicehook`, `exports`, `tools`), and `supportBundle`
writes a standard PKZIP archive beside `ViceHook.dll` with `%USERPROFILE%`
redaction, `info.txt`, `mods.txt`, bounded log tails, and settings files.

Screenshot capture (`captureScreen`, `captureScreenState`, Issue #507) validates
`.png` paths relative to ViceHook's folder, enforces an existing parent
directory and the 8-request pending queue cap, captures the target game window
(`PrintWindow` with `PW_RENDERFULLCONTENT` and `BitBlt` fallback, or an optional
host capture provider for offline tests), alpha-composites the latest ViceHook
overlay frame when `overlay != FALSE`, encodes PNG via Windows WIC, and replaces
the destination file atomically (`0` -> `1`, or `-1` on failure / 10 s timeout).

Text, input, and world additions from 0.31.0–0.34.0 bridge natively into VISE:
`getTextHeight` measures multi-line DirectWrite layout height matching
`getTextWidthFont`; `keyIsDown` exposes the per-frame keyboard/mouse/gamepad
snapshot respecting foreground focus, `inputOwnerPush`, blocked keys, and 500 ms
tick staleness; `holdGamePad` composes per-frame owner masks (stripping `START`
and refusing unknown bits) into VISE's XInput suppression mask with automatic
unload cleanup; `worldToScreen`, `worldGetNear`, `raycast`, and `gameState`
bridge verified 1.0.2.1 natives (`GRAPHICS::GET_SCREEN_COORD_FROM_WORLD_COORD`,
`ENTITY::GET_ENTITY_COORDS`, `SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE`,
`SHAPETEST::GET_SHAPE_TEST_RESULT`, loading/fade/switch/cutscene/dead checks,
phone/menu state, and 250 ms staleness); `pedBonesSet` batches rotations,
transforms, and clears over VISE's pose FK override service (with the 512-bone
cap); `configGet*`/`configSet*`/`configVersion*`/`modLog*` manage per-plugin
comment-preserving UTF-8 `.ini` files and async 1 MB-rotating `.log` files while
refusing protected host/manifest files; `phoneAppBadge` bridges into
`vise_gameui_api_v1::phone_app_dot`; `getModAside`/`turnPluginOn` track
set-aside and held plugins; `holdPauseSave`/`pauseSavesRefused` coordinate
script-time pause-save holds; and `saves*` implement a filesystem backup and
next-start restore queue under `%LOCALAPPDATA%\VISE\saves-backups`.

Remaining 0.29.2–0.33.0 gaps (`phoneCall`, `hudTextCard*`, `vehicleSirenTraffic`,
`pedAmmo*`, `vehicleWheels`, `award*`, `pedWorn*`/`pedBody*`, `textureSwap*`,
`catalogGet*`, `thumbGet*`, `updates*`, `drawBlur`) stay honestly unbridged
until verified 1.0.2.1 core backends exist.

Audio uses Media Foundation and XAudio2, with camera-distance attenuation updated
on the game thread. Mapped PE images are checked before the optional core handoff.

`getHookFeature` answers only exact export names. As with upstream, a symbol's
presence does not promise that its game backend is available. Host-specific
surfaces without a verified VISE backend (pickup pool enumeration, outfit
snapshots, marker introspection, per-plugin timings, arbitrary inline detours,
present callbacks, vicerpf/streamed atlas jobs, shop/award mutations, raw script
internals, and engine symbol/field reflection) return their documented
unavailable values and report feature 0.
