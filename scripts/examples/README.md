# VISE Luau Mod Starter Pack

Drop-in Luau (`.luau`) example mods for **VISE** (Vice Script Engine), built against VISE C ABI 1.1 and the binary-verified GTA VI `1.0.2.1` native catalog (`profiles/natives.1.0.2.1.json`).

Every script in this folder:
- Runs cleanly on offline hosts (`vise.native.available() == false`) with zero syntax or runtime errors.
- Follows VISE's render/script threading contract (all `vise.native.call` calls run inside `vise.on_tick`; `vise.ui.on_menu` / `vise.ui.on_hud` read cached state and queue flags).
- Hot-reloads automatically when saved in a watched scripts directory.

---

## Quickstart

### 1. Run in GTA VI (live runtime)

Copy any `.luau` file you want into your VISE `scripts/` folder (configured via `scripts_dir` in `vise.ini`, with `enable_luau_watch = true`). Edit and save any file to hot-reload live. An example that calls `require()` also needs [`../lib/`](../lib/) copied to `scripts/lib/`: VISE looks for shared modules only in the watched folder's `lib/`.

> [!NOTE]
> `vise-luau.asi` watches up to **8 `.luau` scripts** per directory. If you run multiple scripts at once, check the hotkey table below so you don't overlap keys (for example, `vise_trainer.luau` uses `F4`–`F11`, while the starter pack scripts split `F5`–`F11` across focused mods).

### 2. Test offline with `vise-offline-demo.exe` (no game required)

`require()` looks for shared modules in the watched folder's `lib/`, so put the examples you want to try next to a copy of `scripts/lib`:

```powershell
New-Item -ItemType Directory -Force .\build\try-scripts | Out-Null
Copy-Item -Recurse -Force .\scripts\lib .\build\try-scripts\
Copy-Item .\scripts\examples\interaction_prompt.luau .\build\try-scripts\
.\build\luau-x64\hosts\offline-demo\Release\vise-offline-demo.exe --watch .\build\try-scripts
```

Press **Enter** at the `watch>` prompt to advance host ticks (`500 ms` per Enter), edit any script to verify hot-reload, or type `quit` to exit.

### 3. Enable VS Code Luau autocomplete (`luau-lsp`)

Add VISE's generated type definitions to `.vscode/settings.json` for instant IntelliSense on `vise.*` APIs and canonical native names:

```json
{
  "luau-lsp.types.definitionFiles": ["sdk/luau/vise.d.luau"]
}
```

---

## Included Mods & Hotkey Reference

### Gameplay & Sandbox Starter Pack

| Script | What it does | Hotkeys |
| :--- | :--- | :--- |
| [`photo_mode_director.luau`](photo_mode_director.luau) | **Photo Mode & Cinematic Director** integrated with `vise-menu`'s **Extensions & Custom Menus** (`require("menu_bridge")`): Time-of-Day presets (Golden Hour, Neon Midnight, Sunrise, Noon), Freeze Time, Slow-Motion presets (`1.00x`/`0.50x`/`0.25x`/`0.10x`), Clean Hide HUD toggle (global HUD + minimap + pill), `vise.timer.every`/`after`, `vise.storage` persistence, and Clean Camera Reset (`vise.mods.restore_all`). | `Alt+G` Cycle ToD · `Alt+T` Freeze Time · `Alt+M` Cycle Slow-Mo · `Alt+H` Clean Hide HUD · `Alt+R` Camera & World Reset |
| [`freecam.luau`](freecam.luau) | Smooth 6-DoF cinematic camera with exponential flight damping, roll, FOV zoom, streaming focus updates, HUD/menu controls, and clean camera restore. | `F7` Toggle · `W/A/S/D` Fly · `Space/Ctrl` Up/Down · `Shift` 3x Boost · `Arrows` Look · `Q/E` Roll · `Alt+Q/E` Speed · `Z/C` FOV · `R` Reset View · `T` Teleport Player to Camera |
| [`chaos_guns.luau`](chaos_guns.luau) | Weapon effects cycler (**Off / Teleport Gun / Explosion Gun / Lightning Strike Gun**) with aim-range control, cooldown tuning, and color-coded `vise.ui.*` HUD badge. | `F9` Cycle Mode · `PageUp/PageDown` Adjust Aim Range (`10–150 m`) |
| [`world_director.luau`](world_director.luau) | Real-time Weather, Clock, Slow-Motion, Rain/Wind, and City Blackout controller with a studio menu panel and live `vise.ui.*` status bar. | `F6` Cycle Weather · `F8` +2 Hours · `Shift+F8` Freeze Clock · `F10` Cycle Slow-Mo · `F11` Toggle Blackout · `Home` Lightning Flash · `End` Toggle HUD |
| [`world_moods.luau`](world_moods.luau) | **World Moods**: one press sets the time, weather, traffic, crowds, and clock speed together (Rainy night drive, Busy Friday evening, Quiet sunrise) from its own page in `vise-menu`. Remembers the last mood, gives the world back during missions, and checks that the game took each weather, trying other names when it did not. Moods are a short table at the top. | None: Extensions & Custom Menus > World Moods |
| [`vehicle_sandbox.luau`](vehicle_sandbox.luau) | Smooth Horn/Nitro Boost, Instant Repair & Wash, automatic rollover Auto-Flip, durability toggles, and a pure-Luau `vise.ui.*` Digital Speedometer HUD. | `Hold E` Smooth Nitro Boost · `F5` Instant Repair & Wash · `G` Manual Flip · `U` Toggle KM/H / MPH |
| [`ped_companions.luau`](ped_companions.luau) | Player & world sandbox with toggleable Combat Aura (godmode, anti-ragdoll, stamina, move-rate boost, flee pulse), Clear Nearby Threats sweep, Police Ignore / Everyone Friendly controls, hostile radar, and Nearest Road / Navmesh Teleport with `vise.ui.*` HUD. | `L` Combat Aura · `J` Peacekeeper (Police Ignore + Friendly) · `K` Clear Threats · `N` Snap to Road · `Insert` Toggle HUD |
| [`super_powers.luau`](super_powers.luau) | Super Jump, Low-Gravity Glide, Velocity Dash, Explosive Punch, and Super Sprint with persistent JSON settings/stats (`vise.storage`), friendly hotkeys (`vise.input`), and cross-script telemetry broadcasts (`vise.events`). | `F2` Master Toggle · `Space` Super Jump / Hold Glide · `Numpad5` Velocity Dash · `Numpad6` Cycle Preset · `Numpad8` Toggle Explosive Punch |
| [`session_logger_hud.luau`](session_logger_hud.luau) | Cross-script event telemetry HUD & persistent Favorite Warp Book with compass heading, travel odometer, undo warp, and live `vise.events` feed (pairs directly with `super_powers.luau` and the 4 `1.0.2.1` showcase mods below). | `F3` Toggle HUD · `Numpad0` Save Spot · `Numpad1`–`3` Warp to Favorites · `Numpad9` Undo Last Warp |
| [`leonida_tour.luau`](leonida_tour.luau) | Interactive Guided Leonida Sightseeing Tour across 10 binary-verified `1.0.2.1` landmarks (Vice City, Vice Keys, South Coast, Port Gellhorn, Northern Mountains) with collision-streaming ground placement, Auto-Tour slideshow, persistent last-stop memory (`vise.storage`), and `leonida_tour:arrived` broadcasts (`vise.events`). | `]` Next Stop · `[` Prev Stop · `\` Toggle Auto-Tour · `'` Warp Current Stop |
| [`stunt_vehicle_plus.luau`](stunt_vehicle_plus.luau) | Vehicle Stunt & Drift Pack: Rocket Boost (`GET_ENTITY_FORWARD_VECTOR` + `GET_ENTITY_SPEED_VECTOR` + `SET_ENTITY_VELOCITY`), Car Jump vertical impulse, Instant Flip & Full 6-Tyre Repair + Wash, and Emergency Siren / Fullbeam / Strobe Lightshow toggle with `vise.storage` tuning & counters. | `Hold X` Rocket Boost · `B` Car Jump · `V` Instant Flip & 6-Tyre Repair · `H` Siren/Fullbeam Lightshow · `O` Toggle HUD |
| [`storm_director.luau`](storm_director.luau) | Dynamic Vice Coast Hurricane & Ocean Wave Director cycling smoothly across **Sunny / Clouds / Rain / Thunder / Hurricane** via `MISC::SET_CURR_WEATHER_STATE`, coupled with `WATER::_OVERRIDE_OCEAN_BEAUFORT_SCALE` (`0`–`12`), rain/wind interpolation, periodic lightning flashes, `leonida_tour:arrived` coastal synergy, and clean natural-world restore. | `.` Next Storm Stage · `,` Prev Stage · `/` Toggle Auto-Cycle · `=` Lightning Flash · `-` Clean Restore Natural Weather |
| [`gravity_sandbox.luau`](gravity_sandbox.luau) | Physics & Gravity Sandbox: spawns camera-aimed localized gravity wells via `PED::CREATE_GRAVITY_WELL` (using radian `GET_GAMEPLAY_CAM_ROT`), toggleable Zero-Gravity on player & vehicle (with Space float thruster), Slow-Mo Bullet Time (`MISC::SET_TIME_SCALE`), well presets, and clean restore of wells, gravity, and `1.0x` time. | `Y` Spawn Gravity Well · `I` Toggle Zero-Gravity · `P` Toggle Bullet Time · `;` Clean Restore All |
| [`native_inspector.luau`](native_inspector.luau) | Developer-focused live entity & coordinate inspector: bookmarks player coords, heading (both radians & `math.deg` degrees), 64-bit entity model (`ENTITY::GET_ENTITY_MODEL`), vehicle handle/model/speed, and protagonist (`Jason`/`Lucia` via `PLAYER::_GET_PLAYER_CHARACTER_HASH`) to persistent JSON (`vise.storage`), logs & publishes `"inspector:snapshot"` (and responds to `"inspector:dump"`), and cycles bookmarks with ground-safe collision-streaming teleportation. | `F6` Bookmark Spot · `F7` Log & Publish Snapshot · `F8` Cycle & Warp Bookmark |
| [`protagonist_switcher.luau`](protagonist_switcher.luau) | Safe synchronous **Path A Protagonist Switcher (`Jason <-> Lucia`)** using `PLAYER::_GET_PLAYER_CHARACTER_HASH`, `PLAYER::_GET_PARTNER_PLAYER_CHARACTER_HASH`, `PLAYER::_GET_PARTNER_PED`, `PERSCHAR::_QUERY_PERSCHAR_INDEX_FROM_HASH` / `_GET_PERSCHAR_PED_INDEX`, `PLAYER::_IS_PROTAGONIST_PED_READY_FOR_SWITCH`, and 5-arg `PLAYER::_CHANGE_PLAYER_TO_PED` (`0, ped, false, false, false`, zero TLS crash risk), with configurable hotkey & swap counter in `vise.storage` and `"protagonist:swapped"` / `"protagonist:swap"` events. | `F9` Swap Protagonist (configurable via `vise.storage` `"swap_hotkey"`) |
| [`chaos_sandbox.luau`](chaos_sandbox.luau) | **Leonida Population & Chaos Sandbox** showcasing `vise.timer.every`, `vise.joaat`, `vise.mm3_64`, `vise.events`, `vise.storage`, and `vise.ui`: toggles **Ghost Town Mode (0x)**, **Leonida Rush Hour / 3x Chaos Traffic** (raising persistent caps via `VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_CAP`), **Clear Area (100m)** (exact 4-cell `MISC::CLEAR_AREA`), and **Timed Chaos Events** (hurricane Beaufort waves & weather cycling). | `Numpad4` Ghost Town (0x) · `Numpad7` 3x Chaos Traffic · `Delete` Clear Area (100m) · `Numpad*` Timed Chaos Events · `Numpad/` Restore Normal |
| [`vehicle_telemetry.luau`](vehicle_telemetry.luau) | **Vehicle Telemetry, Plate & Runtime Diagnostics HUD** showcasing `vise.timer.every` / `vise.timer.after` / `vise.timer.cancel`, `vise.mm3_64` (64-bit model hash lookup), `vise.joaat_lit` (literal `CPlateData` style keys), `vise.version()` / `vise.platform()` / `vise.stats()`, `vise.storage` (persistent top speed, odometer, unit & interval preferences), `vise.events` (`telemetry:snapshot` / `telemetry:reset`), and live vehicle engine/body/fuel/nitrous/plate-type telemetry. | `F12` Toggle HUD · `Shift+F12` Emit & Log Snapshot · `Ctrl+F12` Reset Records |
| [`11_entity_pools_and_radar.luau`](11_entity_pools_and_radar.luau) | **Entity Pools & Mini-Radar Telemetry HUD**: live heading-up `vise.ui.on_hud` mini-radar plotting nearby peds and vehicles (highlighting the nearest other vehicle), plus live pool capacity/utilization counts via [`../lib/world_helpers.luau`](../lib/world_helpers.luau) (`World.get_all_peds`, `World.get_all_vehicles`, `World.get_nearest_vehicle`, `World.count_peds_in_radius`, `World.count_vehicles_in_radius`, `World.pool_stats`). | `F6` Toggle HUD · `PageUp`/`PageDown` Adjust Scan Radius (`40–200 m`) · `End` Log & Emit Snapshot |
| [`interaction_prompt.luau`](interaction_prompt.luau) | **Custom Interaction Prompts**: the game's own "press Y" world prompt with your own words, made with [`../lib/prompt_helpers.luau`](../lib/prompt_helpers.luau): one at a spot in front of you (`Prompt.at`) and one 1 m above your car that moves with it (`Prompt.on`); counts presses (`Prompt.pressed`) and changes each prompt's words (`Prompt.set_text`, via `VISE::_SET_INTERACTION_PROMPT_TEXT`). | `Numpad7` Prompt in Front of You · `Numpad8` Prompt on Your Car · `Numpad9` Remove Both |
| [`text_label.luau`](text_label.luau) | **Game Text Labels**: any game text label with your own words, everywhere the game shows it: the lock-on prompt's "Greet" (`INTERACT_GREET`) reads "Say hi", then the game's words again (`VISE::_SET_TEXT_LABEL` / `VISE::_CLEAR_TEXT_LABEL`; needs the profile's `hooks.text_labels`, which `profiles/1.0.2.1.json` has). Clears its label on its first tick, so a hot reload leaves nothing behind. | `Numpad4` Greet Reads "Say hi" · `Numpad5` the Game's Words |
| [`phone_comms_demo.luau`](phone_comms_demo.luau) | **Contacts, texts, and calls**: one `Contact` for a Contacts row, a thread with text-back replies, an incoming call, and a notification, via [`../lib/phone_comms.luau`](../lib/phone_comms.luau). Threads stay in the script (nothing is written into a save). Guide: [phone comms](../../docs/ui/phone-comms.md). Do not run it next to `session_logger_hud.luau`; both use Numpad1–3. | `Numpad1` Open thread · `Numpad2` Incoming call · `Numpad3` Another text · `Enter` / `A` Answer or reply · `Bksp` / `B` Back |
| [`list_menu.luau`](list_menu.luau) | **The Game's List Menu**: the game's own vertical list (the kind a fridge or a cupboard opens) with your own rows, made with [`../lib/list_menu_helpers.luau`](../lib/list_menu_helpers.luau): two rows of your own words and one game text label (`INTERACT_OPEN`) shown with the game's word; logs the row you pick (`ListMenu.open`, `ListMenu.update`). One list closes on a pick, the other stays open (`stay_open`). Row 2 starts greyed: A on it is no pick (`"blocked"`), and `Numpad*` greys or un-greys the highlighted row (`ListMenu.set_enabled`). Your own words need the profile's `hooks.text_labels`, which `profiles/1.0.2.1.json` has. | `Numpad+` List That Closes on a Pick · `Numpad-` List That Stays Open · `Numpad*` Grey / Un-grey the Highlighted Row · in the list: d-pad Up/Down, A Picks, B Closes |
| [`game_ui_tour.luau`](game_ui_tour.luau) | **GameUI Framework Tour**: the title's own hint box, three-row list menu, interaction prompt, text label (`INTERACT_OPEN`) and minimap blip through one facade, [`../lib/game_ui.luau`](../lib/game_ui.luau). Picks from the list produce a hint; F7 off removes everything and calls `GameUI.close_all`. The native-only surfaces (notice kinds, HUD types/cards, interaction groups, pages/movies, phone, pause/Settings rows, radio stations) return "not installed" until a separate native bridge exists. | `F7` Toggle Demo |
| [`game_ui_demo.luau`](game_ui_demo.luau) | **GameUI capability demo**: F7 opens the title's list menu with every GameUI surface and logs `PASS`/`SKIP/FAIL`. Covers hint, prompt, ask/menu, notice kinds, HUD, groups, pages/movies, phone, pause/Settings rows, radio, blip, map POIs/categories, label, image and sound. Native-only surfaces report "not installed" until the bridge lands. No `menu_bridge` page, so it does not replace another mod's VISE-menu page. Assets: [`game_ui_demo/icon.png`](game_ui_demo/icon.png), [`game_ui_demo/click.wav`](game_ui_demo/click.wav). See [docs/game-ui-demo.md](../../docs/game-ui-demo.md). | `F7` Open/close demo list |
| [`social_feed_demo.luau`](social_feed_demo.luau) | **Snapmatic-style phone feed** through [`../lib/social_feed.luau`](../lib/social_feed.luau): two profiles (one linked to a phone contact), three photo posts, comments, preset replies, and like/comment callbacks. Shares one home-screen tile with every other mod that uses the library. See [docs/ui/social-feed.md](../../docs/ui/social-feed.md). | `F8` Open or close the preview. D-pad or arrows move, A selects, B goes back, X likes, Y saves. |

### SDK Helper Library

[`anim_state_machine_demo.luau`](anim_state_machine_demo.luau) demonstrates named
states, trigger and parameter conditions, priority, exit time, blend durations,
upper-body playback, and hand pose layering through
[`anim_graph.luau`](../lib/anim_graph.luau).
[`anim_visualizer_demo.luau`](anim_visualizer_demo.luau) draws that kind of machine
live: four states (idle, wave, salute, walk), signal meters, the clip timeline,
and a pose row, through [`anim_visualizer.luau`](../lib/anim_visualizer.luau).
**F4** hides the panel and **F5** turns on keyboard and pad editing (those keys
also belong to the trainer and the UI kit; the doc shows how to rebind them).
See [anim visualizer](../../docs/anim-visualizer.md). Compile the smoke dictionary with
`python scripts/stream-anim/zcd_write.py --smoke --out <runner>/mods/stream`.
Copy the example and `lib/` into the watched scripts folder. **F8** waves,
**F9** toggles the layered wave, and **F10** resets. `salute_test` is the second
smoke clip; `mrf_inspect.py --scaffold` / `--emit-luau` turns a MoVE `.mrf` into
an `anim_graph` template. Ped replacement/loss and
unload clear playback and poses. See [custom animations](../../docs/custom-animations.md)
for the graph contract and offline test command. Shared `lib/*.luau` modules
are included automatically by the offline package inventory.

| Script | What it provides | Notes |
| :--- | :--- | :--- |
| [`../lib/vise_helpers.luau`](../lib/vise_helpers.luau) | Reusable GTA VI `1.0.2.1` Luau helpers: `player_ped()`, `current_vehicle()`, `entity_coords()`, `entity_heading()`, `teleport_entity()`, `set_weather()`, `set_clock()`, `get_clock()`, `make_key_edge()`, `clamp()`, `safe_dt()`, plus exact 64-bit `model_hash64()` (MurmurHash3_x64_128) & documentation. | Copy-paste helpers into standalone sandboxed scripts or use with `luau-lsp`; loads cleanly in offline demo hosts. |
| [`../lib/prompt_helpers.luau`](../lib/prompt_helpers.luau) | Game interaction prompts with custom words: `Prompt.at(x, y, z, text)` at a world position, `Prompt.on(entity, text, ox, oy, oz)` on any object, vehicle or ped (optional offset), `Prompt.pressed(id)` (once per press), `Prompt.set_text`, `Prompt.exists`, `Prompt.remove`, `Prompt.remove_all`. | `require("prompt_helpers")`; call it inside `vise.on_tick`. Words need the profile's `hooks.interaction_text` (`profiles/1.0.2.1.json` has it). |
| [`../lib/list_menu_helpers.luau`](../lib/list_menu_helpers.luau) | The game's own vertical list menu with your own rows: `ListMenu.open(rows, options)` (rows are your words or game text labels, or `{ text = ..., enabled = false }` for a greyed row; options `highlight`, `stay_open`, `x, y, z`), `ListMenu.update()` every tick (returns `"picked"`, `"blocked"` (A on a greyed row) or `"back"` and the row), `ListMenu.set_enabled`, `ListMenu.is_enabled`, `ListMenu.close`, `ListMenu.is_open`, `ListMenu.highlighted`. Lends labels from `ListMenu.LABEL_POOL` to rows of your own words while the list is open. | `require("list_menu_helpers")`; call it inside `vise.on_tick`. Rows of your own words need the profile's `hooks.text_labels` (`profiles/1.0.2.1.json` has it). |
| [`../lib/game_ui.luau`](../lib/game_ui.luau) | One facade over the title's own UI: `hint`/`notice` (hint subset today), `prompt`/`prompt_at`/`prompt_on`, `group`, `menu`/`ask`, `page`/`movie`, `hud`, `phone`, `pause`, `settings`, `radio` (read-only now; stations with a bridge), `blip`, `map` (categories, POIs, saved POIs), `set_label`/`clear_label`, `image`, `sound`, plus `update`, `close_all` and `capabilities` (`"luau"`, `"native"` or `false`). Native-only surfaces return "not installed" until the separate `vise.gameui` bridge exists. | `require("game_ui")`; call `GameUI.update()` every tick. See [docs/game-ui-framework.md](../../docs/game-ui-framework.md) for the API and provider contract. |
| [`../lib/anim_visualizer.luau`](../lib/anim_visualizer.luau) | In-game AnimGraph canvas: live nodes and edges, blackboard and `.mrf` signals, clip and pose inspectors, a transition trace, and a JSON snapshot (`vise.anim_visualizer.snapshot.v1`). | `require("anim_visualizer")`. **F4** hides the panel, **F5** edits it. See [anim visualizer](../../docs/anim-visualizer.md). |
| [`../lib/social_feed.luau`](../lib/social_feed.luau) | Shared Snapmatic-style phone feed: `SocialFeed.profile`, `SocialFeed.post`, comments, likes, saved posts, profile call/text when a contact is linked, and one home-screen tile for every mod on `vise.events`. | `require("social_feed")`. Call `SocialFeed.tick` from `vise.on_tick` and `SocialFeed.draw` from `vise.ui.on_hud`. See [docs/ui/social-feed.md](../../docs/ui/social-feed.md). |

### UI Kit Examples

Your own menus, pages, alerts and HUD pieces in the game's own look: [`docs/ui/kit.md`](../../docs/ui/kit.md) (start at *Try it*), with a picture of every piece in the [gallery](../../docs/ui/gallery.md). They need `lib/ui_kit*.luau` and `lib/ui_kit_atlas.png` (in the bundle's `scripts/lib`); the ones that show pictures also need the folder [`ui_kit_examples`](ui_kit_examples) beside them. Each one is also on the shared **Mods** page (**F10** or **LB + RB**).

| Script | What it shows | Opens with |
| :--- | :--- | :--- |
| [`ui_kit_hello.luau`](ui_kit_hello.luau) | The smallest menu: a pause page, a toggle, a tip. | `F5` / LB + D-pad right |
| [`ui_kit_pause.luau`](ui_kit_pause.luau) | The pause menu's home: the VI logo, rows with icons, a sub-page. | `F6` / LB + D-pad left |
| [`ui_kit_settings.luau`](ui_kit_settings.luau) | A Settings page: tabs, toggles, choices, sliders, saved values, restore defaults. | `F7` / LB + D-pad up |
| [`ui_kit_help.luau`](ui_kit_help.luau) | A Help page: topics, text with button pictures and bold words, a link box. | `F3` / LB + D-pad down |
| [`ui_kit_catalogue.luau`](ui_kit_catalogue.luau) | The map section's look: a profile sheet, picture cards, a log with filters. | `F4` / RB + D-pad up |
| [`ui_kit_dialogs.luau`](ui_kit_dialogs.luau) | The full-screen alert, yes/no and pick-one questions, the game's notices. | `F11` / LB + X |
| [`ui_kit_world.luau`](ui_kit_world.luau) | The game's own list menu with your rows. | `End` / RB + D-pad down |
| [`ui_kit_quick.luau`](ui_kit_quick.luau) | A quick-pick wheel, and text entry to name your car. | `Home` / RB + D-pad right |
| [`ui_kit_hud.luau`](ui_kit_hud.luau) | HUD pieces: an info panel with a meter, a countdown, an objective, a hold prompt, a checklist, subtitles, a label in the world, a busy spinner. | `F9` / RB + D-pad left |

### Reference & Core Examples

| Script | What it does | Hotkeys |
| :--- | :--- | :--- |
| [`vise_trainer.luau`](vise_trainer.luau) | All-in-one showcase trainer (invincibility, never-wanted, vehicle repair/boost, clock advance, waypoint teleport, infinite ammo, slow-mo). Its hotkeys stay off until you set `hotkeys = true` at the top of the file. | `F4` Status · `F5` Godmode · `F6` Never Wanted · `F7` Repair · `F8` +2h · `F9` +3m Nudge · `F10` Waypoint TP · `F11` Infinite Ammo · `PageUp` Boost · `PageDown` Slow-Mo |
| [`custom_hud_example.luau`](custom_hud_example.luau) | Custom-styled *Neon Dusk* floating menu window (`vise.ui.on_menu`) paired with a translucent screen-space telemetry HUD (`vise.ui.on_hud`). | Overlay menu toggle (host-configured) |
| [`heartbeat.luau`](heartbeat.luau) | Minimal `vise.wait(1000)` + `dt` accumulator logging elapsed host time. | None (automatic) |
| [`state_machine.luau`](state_machine.luau) | Two coordinated `WAIT(ms)` coroutine handlers (four-phase state machine + watchdog). | None (automatic) |
| [`hello.lua`](hello.lua) | Minimal single-handler greeting script (rename to `.luau` for directory watch). | None (automatic) |

---

## Writing Your Own Luau Mod

Use this 25-line template as a starting point:

```lua
local VK_F6 = 0x75
local was_down = false
local show_badge = true

if not vise.native.available() then
    vise.log("my_mod: offline mode (natives unavailable)")
end

vise.on_tick(function(dt: number)
    if not vise.native.available() then
        return
    end

    local down = vise.input.is_key_down(VK_F6)
    if down and not was_down then
        local ok, ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
        if ok and vise.native.handle_valid(ped) then
            local ok_pos, x, y, z = pcall(vise.native.call, "ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
            if ok_pos then
                vise.log(string.format("my_mod: (%.1f, %.1f, %.1f) dt=%.3f", x, y, z, dt))
            end
        end
    end
    was_down = down
end)

vise.ui.on_hud(function()
    if show_badge then
        vise.ui.draw_rect(24, 24, 180, 32, 0.06, 0.08, 0.12, 0.85, 6.0)
        vise.ui.draw_text(36, 32, "MY MOD ACTIVE", 0.30, 0.92, 0.85, 1.0)
    end
end)
```

### Quick Rules to Remember
- **Signature tokens** (`"<args>-><rets>"`): `i32`, `u32`, `b`/`bool`, `f32`, `i64`, `u64`, `h`/`handle` (16-byte entity handle), `v3`/`vec3` (3 numbers `x, y, z`).
- **Always wrap native calls in `pcall`** inside `vise.on_tick`; never invoke natives at top-level init or inside `vise.ui.*` callbacks.
- **Need raw pointer out-parameters** (such as `Vec3*` for `WEAPON::GET_PED_LAST_WEAPON_IMPACT_COORD`)? See the standalone C++20 `.asi` template in [`examples/cpp-native-mod/`](../../examples/cpp-native-mod/).
