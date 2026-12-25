# VISE Launcher Integration Guide

Engineering reference for integrating VISE into external launchers and runner managers (Ignition, CNF-Larp / GIMZZY wrappers, frontier mod launchers, and custom Windows/Linux runners).

VISE is MIT-licensed and never patches or redistributes runner executables or game files.

---

## 1. GitHub Releases Asset Discovery

Fetch stable releases from the GitHub Releases API:

```text
GET https://api.github.com/repos/letilav0/VISE/releases/latest
```

When listing `/releases` directly, filter out releases where `draft == true` or `prerelease == true` unless the user explicitly opted into prereleases.

### Release Asset Naming Patterns

| Platform | Asset Regex | Archive Top-Level Directory |
| --- | --- | --- |
| Windows x64 | `^VISE-Runner-Bundle-(\d+(?:\.\d+){1,3})-windows-x64\.zip$` | `VISE-Runner-Bundle-<version>-windows-x64/` |
| Linux / SteamOS x64 | `^VISE-Linux-Runner-Bundle-(\d+(?:\.\d+){1,3})-linux-x64\.tar\.gz$` | `VISE-Linux-Runner-Bundle-<version>-linux-x64/` |

Capture group `1` is the semantic version string (for example `0.3.1`). Every archive contains a single top-level directory matching the archive stem — strip that single prefix when extracting into a runner directory.

### Integrity Verification (`SHA256SUMS.txt`)

Every release bundle includes `SHA256SUMS.txt` at the bundle root in standard GNU coreutils format (`<64-char-lowercase-sha256>  <posix-relative-path>`):

```text
<sha256>  Install-VISE.cmd
<sha256>  README.md
<sha256>  plugins/hello.asi
<sha256>  plugins/vise-luau.asi
<sha256>  plugins/vise-menu.asi
<sha256>  plugins/vise-mnk.asi
<sha256>  plugins/vise-vfs.asi
<sha256>  profiles/1.0.2.1.json
<sha256>  profiles/natives.1.0.2.1.json
<sha256>  vise-bundle.json
<sha256>  vise_core.dll
<sha256>  xinput1_4.dll
...
```

Before deploying extracted files, validate every entry in `SHA256SUMS.txt` against the extracted bytes and reject any archive entry containing `..`, rooted paths, drive letters, or symlinks.

### Machine-Readable Bundle Manifest (`vise-bundle.json`)

Every Windows and Linux bundle ships a UTF-8 (no BOM) `vise-bundle.json` at the bundle root (and covered by `SHA256SUMS.txt`):

```json
{
  "schema": "vise.bundle_manifest.v1",
  "version": "0.3.1",
  "platform": "windows-x64",
  "target_build": "1.0.2.1",
  "abi": "1.1",
  "features": ["packages"],
  "entry_proxy": "xinput1_4.dll",
  "core_library": "vise_core.dll",
  "bundled_plugins": [
    "plugins/hello.asi",
    "plugins/vise-luau.asi",
    "plugins/vise-menu.asi",
    "plugins/vise-mnk.asi",
    "plugins/vise-vfs.asi"
  ],
  "preserved_user_files": [
    "vise.ini",
    "plugins/vise-menu-settings.json",
    "plugins/vise-mnk.ini"
  ]
}
```

| Field | Type | Description |
| --- | --- | --- |
| `schema` | `string` | Always `"vise.bundle_manifest.v1"` |
| `version` | `string` | Bundle version (without leading `v`) |
| `platform` | `string` | `"windows-x64"` or `"linux-x64"` |
| `target_build` | `string` | Primary verified title build profile (e.g. `"1.0.2.1"`) |
| `abi` | `string` | VISE C ABI version (`"1.1"`) |
| `features` | `string[]` | Optional capability list. `"packages"` means the runtime discovers and loads `packages/<id>/` packages (see Package Root in §2). Absent on bundles without package support. |
| `entry_proxy` | `string` | Entry binary (`"xinput1_4.dll"` on Windows, `"libvise_core.so"` on Linux) |
| `core_library` | `string` | Core runtime binary (`"vise_core.dll"` on Windows, `"libvise_core.so"` on Linux) |
| `bundled_plugins` | `string[]` | Exact relative paths of plugins packaged in this archive |
| `preserved_user_files` | `string[]` | User configuration files that launchers/installers must never overwrite on upgrade |

Launchers should copy `vise-bundle.json` into the target runner directory on install and read it back to detect the currently installed VISE version, ABI, and bundled plugin set without parsing filenames or DLL version resources.

### Package Capability Detection & Flat Deploy Fallback

Package support is advertised by the bundle manifest, not by the version string:

- A bundle that supports `packages/<id>/` lists `"features": ["packages"]`.
- A launcher must install a package as one `packages/<id>/` folder only when the installed `vise-bundle.json` contains `"packages"` in `features`. Checking the feature list is the contract; do not infer package support from `version`, `abi`, or file presence.
- When the field is absent, or does not contain `"packages"`, deploy flat only if the bundle also ships a flat-compatible variant: entry `scripts/<id>.luau`, local modules `scripts/lib/<id>/**`, assets `scripts/<id>/assets/**`, and native files `plugins/<id>__<name>.asi`. Copying package files into those paths is not a working fallback: `require("@/core")`, `@/assets/...`, and `vise.mod` are package-only (old runtimes reject `@/`, and current flat scripts cannot load package modules). Without an author-provided flat variant, refuse the install and require a package-capable bundle instead of half-converting the mod. Old runtimes ignore `packages/` entirely, so a package installed against an old bundle is inert.
- Unknown `features` entries must be ignored; the list is additive across releases, and old consumers that do not read it keep working.

---

## 2. File Layout, Install, Upgrade & Toggle Rules (Windows)

VISE attaches on Windows through the runner directory's `xinput1_4.dll` proxy. All paths resolve relative to the directory containing `xinput1_4.dll` (via `GetModuleFileNameW`), so process working directory (`CWD`) does not matter.

### Target Runner Directory Layout

```text
<runner-bin-dir>/                   # e.g. <Ignition>\larp\bin\, <cnf-larp>\bin\, <victory>\target\release\
├── larp.exe                        # Runner executable (untouched)
├── SDL3.dll                        # Runner dependency (untouched)
├── xinput1_4.dll                   # VISE entry proxy (or xinput1_4.dll.off when toggled off)
├── vise_core.dll                   # VISE core runtime
├── vise-bundle.json                # Installed bundle metadata (schema vise.bundle_manifest.v1)
├── vise.ini                        # User runtime config (preserved on upgrade)
├── vise.log                        # Runtime log written by vise_core.dll
├── profiles/
│   ├── 1.0.2.1.json                # PE identity + script_tick hook descriptor
│   └── natives.1.0.2.1.json        # Verified 1.0.2.1 native hash/name/RVA catalog
├── plugins/
│   ├── hello.asi                   # Sample C/C++ ABI 1.7 plugin
│   ├── vise-luau.asi               # Hot-reloadable Luau runtime
│   ├── vise-menu.asi               # F4 in-game trainer menu
│   ├── vise-mnk.asi                # PC Mouse & Keyboard plugin
│   ├── vise-vfs.asi                # Runtime VFS & mods/stream/ loader
│   ├── vise-menu-settings.json     # User menu config (preserved on upgrade & uninstall)
│   ├── vise-mnk.ini                # User MnK keybinds/sensitivity (preserved on upgrade & uninstall)
│   └── .disabled/                  # Optional disabled plugins (ignored by VISE loader)
├── scripts/
│   ├── lib/*.luau                  # Shared Luau helper modules
│   ├── examples/*.luau             # Example Luau scripts
│   ├── *.luau                      # Active user & starter Luau scripts
│   └── .disabled/                  # Optional disabled Luau scripts
├── packages/                       # User mod root: one folder per package (see Package Root)
│   ├── <id>/
│   │   ├── vise.mod.json           # Manifest; a folder without it is not a package
│   │   ├── scripts/main.luau       # Optional Luau entry script
│   │   ├── scripts/lib/*.luau      # Package-local Luau modules
│   │   ├── assets/*                # Luau/UI/audio package assets (@/assets/...)
│   │   ├── plugins/*.asi           # Declared native files only
│   │   ├── stream/                 # Layer 2 streaming assets (incl. stream/addon/)
│   │   ├── textures/               # DirectStorage .dgtex textures
│   │   ├── patches/                # Layered .vpatch.json (+ optional preset.json)
│   │   └── overrides/              # Layer 1 loose mount overrides (common/, platform/, ...)
│   └── .disabled/<id>/             # Disabled package (atomic whole-directory toggle)
└── mods/
    ├── README.txt
    ├── stream/                     # Layer 2 streaming overrides & add-ons (user files preserved)
    └── <mount>/                    # Layer 1 loose mount overrides (common/, platform/, g/)
```

> **Profile directory safety:** Both `vise_core.dll` (Windows) and `libvise_core.so` (Linux) ignore `schema.json`, `*.schema.json`, and JSON Schema documents containing `"$schema"` inside `profiles/` without logging warnings.

### Package Root (`packages/<id>/`)

`packages/` is the **user mod root**, not an installer-managed runtime path. The runtime only reads it: `vise_core.dll` / `libvise_core.so` and `vise-luau.asi` create nothing there and never write inside a package. A launcher, the user, or the mod manager owns every byte under `packages/`, and VISE upgrades must leave it intact. The root is the sibling of the configured scripts directory: `<runner-bin-dir>/packages/` with the default `scripts_dir=scripts` (`$VISE_ROOT_DIR/packages/` on Linux), and `<runner-bin-dir>/custom/packages/` with `scripts_dir=custom/scripts`. Core scanning, package-native loading, Luau discovery and asset lookup all use that one rule, so a launcher must not place packages anywhere else. There is no separate `vise.ini` key for it. A root that is itself a symbolic link, junction, or reparse point is not followed: the scan is skipped and one warning is logged.

A mod is exactly one directory:

```text
packages/<id>/
  vise.mod.json          # required; a folder without it is not a package
  scripts/main.luau      # optional Luau entry (entry path from the manifest)
  scripts/lib/*.luau     # package-local modules, never separate scripts
  assets/*               # Luau/UI/audio package assets (@/assets/...)
  plugins/*.asi          # declared native files only (*.so on Linux)
  stream/*               # Layer 2 streaming assets (loaded by vise-vfs; addon/ preserved)
  textures/*             # DirectStorage .dgtex textures (loaded by vise-textures)
  patches/*              # layered .vpatch.json + optional preset.json (loaded by vise-vfs)
  overrides/*            # Layer 1 loose mount overrides (loaded by vise-vfs)
```

`packages/.disabled/<id>/` is the disabled form: disable and enable a mod atomically by renaming one directory, with zero file duplication into `mods/`, `scripts/`, or `plugins/`.

The manifest is JSON (`schema` always `"vise.mod.v1"`):

```json
{
  "schema": "vise.mod.v1",
  "id": "vise_trailer",
  "name": "Trailer Hoes",
  "version": "0.4.4",
  "entry": "scripts/main.luau",
  "plugins": ["plugins/vise-trailer-cash.asi"],
  "load_order": 0
}
```

| Field | Required | Rule |
| --- | --- | --- |
| `schema` | yes | Must be `"vise.mod.v1"`. |
| `id` | yes | Must equal the folder name; `[A-Za-z0-9][A-Za-z0-9._-]{0,63}`; not `lib`, `examples`, `.data`, `.disabled`, or a Windows reserved device name; must not end with `.` or contain `..` (`vise.storage` stem rules). |
| `entry` | no | Optional relative regular `.luau` file inside the package, `/` separators, no escapes or symlinks. Omit for asset-only or plugin-only packages (explicit `""` is rejected). |
| `name` | no | Display name; defaults to `id`. |
| `version` | no | Free-form version string. |
| `plugins` | no | Relative `.asi`/`.so` files inside the package. Only listed files load; bridge basenames (`vise-menu`, `vise-luau`, `vise-vfs`, `vise-mnk`, and their `lib`-prefixed `.so` equivalents) are rejected. Declared filenames are globally unique across packages (a later duplicate is skipped with one log line), and an absent declared file is skipped with one warning without invalidating the package. |
| `load_order` | no | Integer ordering among packages only (default `0`). |

Runtime rules a launcher can rely on:

- **One optional entry script per package.** Every other `.luau` in the package is a module. `require("@/core")` resolves `<package>/scripts/lib/core.luau`; bare `require("name")` still resolves the shared `scripts/lib`. Packages that omit `entry` are skipped silently by Luau (0 script slots, 0 warnings, never shadow flat `scripts/<id>.luau`).
- **Identity and storage.** Logs and tracebacks use `<id>/<entry>`; `vise.storage` uses `scripts/.data/<id>.json`, not the entry stem. Scripts see a read-only `vise.mod = { id, name, version, entry }`.
- **Direct game-asset loading (zero duplication).** `vise-vfs` loads active `packages/<id>/{overrides,stream,patches}` directly (startup and live Rescan), and `vise-textures` loads active `packages/<id>/textures/**/*.dgtex`. Loose files in `mods/` (`mods/<mount>/`, `mods/stream/`, `mods/textures/`) always take precedence over packages, while packages resolve by `(load_order, id)`. Patch caches (`.vise_cache/`) and preset state (`.vise_presets.json`) are created on demand strictly under `mods/` so packages stay read-only.
- **Load order.** Flat `plugins/*.asi` load first, exactly as today. Declared package natives then load sorted by `(load_order, id, package-relative path)`. A flat file with the same filename as a declared package native is skipped and the package wins (one log line). Luau entries load after flat scripts.
- **Disabled and invalid packages.** `packages/.disabled/` is never loaded by core, Luau, `vise-vfs`, or `vise-textures`. If both `packages/<id>/` and `packages/.disabled/<id>/` are valid, the active copy loads and the disabled copy is logged as shadowed. A bad manifest, symlinked package directory, or over-cap package is skipped with one log line and does not affect other packages.
- **Slots & two-tier caps.** A package with a Luau `entry` counts as one `max_scripts` slot (asset-only/native-only packages use zero). Core payload (`scripts/`, `assets/`, `plugins/`, root) is capped at 256 files / 32 MiB; game-asset subsystem dirs (`stream/`, `textures/`, `patches/`, `overrides/`) allow up to 4,096 files / 2 GiB.
- **Hot reload.** The entry plus `scripts/lib/**/*.luau` reload with the same 250 ms two-snapshot, last-good rules as flat scripts; edits under `stream/`, `textures/`, `patches/`, or `overrides/` are ignored by Luau hot-reload polling. Discovery is a startup snapshot for Luau/natives/textures: adding or enabling a package folder needs a restart (or a new watch session in an offline host), while `vise-vfs` refreshes package VFS/stream/patch roots on live Rescan. Removing a running package folder or moving it to `packages/.disabled/` unloads its Luau entry after two matching snapshots without a restart; already-loaded package natives stay loaded until restart.
- **Coexistence.** Flat `scripts/`, `plugins/`, and `mods/` behavior is unchanged. Packages are manifest-gated, so old runtimes that do not scan `packages/` simply ignore them. A package-only install may omit flat `scripts/` and `mods/` when `packages/` exists; an existing `scripts` path that is not a directory is still rejected.

### Launcher Trust Note: Packages Can Contain Native Code

`plugins` in `vise.mod.json` lets a package ship a native `.asi`/`.so`, loaded through the same trust boundary as a flat `plugins/*.asi`. VISE has no signature or per-plugin confirmation model, and currently neither `Install-VISE.cmd` nor `vise-manage` prompts for a native file. A package makes that native code less visible because it is no longer a file sitting directly in `plugins/`.

- Read `vise.mod.json -> plugins` before installing; that list controls which native files the runtime loads *directly*. It is not a complete list of code that can execute: on Linux a declared plugin's unresolved dependencies are preloaded from the package plugin directory, so an undeclared sibling library named by the loader can also be mapped. Treat the whole `packages/<id>/plugins/` folder as native code, and report undeclared library files as a package inconsistency. An ELF dependency without a `DT_SONAME` (or its own `$ORIGIN` search path) may still fail to resolve even when present; the loader fallback cannot fix that.
- Treat a package with a non-empty `plugins` list as executable code: require explicit user opt-in in the launcher UI, show the declared filenames, and say which package they belong to. Do not auto-install such a package from an untrusted source.
- A package may not escalate: it cannot declare bridge status or replace `xinput1_4.dll`. Bridge identity remains first-party and path-based.
- If VISE later adds a native-plugin prompt, it applies to flat and package natives alike; a launcher-side opt-in remains valid until then.

### Safe Upgrade Rules

When upgrading an existing VISE installation in `<runner-bin-dir>`:

1. **Ensure the runner process is closed** before replacing `xinput1_4.dll`, `vise_core.dll`, or `plugins/*.asi`.
2. **Overwrite runtime & catalog files:** `xinput1_4.dll`, `vise_core.dll`, `vise-bundle.json`, `profiles/*`, bundled `plugins/*.asi`, `tools/*`.
3. **Preserve user configuration unconditionally:**
   - `vise.ini` (create default only if absent)
   - `plugins/vise-menu-settings.json`
   - `plugins/vise-mnk.ini`
   - Any additional path listed in `vise-bundle.json -> preserved_user_files`
4. **Preserve user content directories unconditionally:**
   - `packages/` and `packages/.disabled/` (the user mod root: never delete, overwrite, or rewrite a user package; no shipped installer writes there in this release, and a future installer-owned file follows the record contract below)
   - `mods/` and `mods/stream/` (never delete or overwrite user assets)
   - `scripts/` (never delete user `.luau` scripts; preserve `scripts/.disabled/`)
   - Third-party plugins in `plugins/` (never delete non-bundled `.asi` files or `plugins/.disabled/`)
5. **Never touch runner or save files:** runner `.exe`, `SDL3.dll`, `*.toml`, `data/`, `saves/`.

`packages/` is the user mod root, not an installer-managed runtime path. No VISE upgrade creates, moves, or deletes a package directory, and no shipped installer writes under `packages/` in this release. An installer that later records package files may update only files it recorded.

### Clean Enable / Disable Toggle (`xinput1_4.dll` <-> `xinput1_4.dll.off`)

Launchers that offer a VISE on/off switch without uninstalling should toggle the entry proxy filename:

- **Disable VISE:** rename `xinput1_4.dll` -> `xinput1_4.dll.off`.
  - Without `xinput1_4.dll` in the runner directory, Windows resolves `System32\xinput1_4.dll` directly and `vise_core.dll` never loads.
  - All plugins, scripts, mods, and settings stay intact on disk.
- **Re-enable VISE:** rename `xinput1_4.dll.off` -> `xinput1_4.dll`.
  - Before renaming, verify `xinput1_4.dll` does not already exist (if a third-party `xinput1_4.dll` was dropped in while VISE was disabled, do not silently clobber it — warn the user or back it up to `xinput1_4.dll.pre-vise.bak`).
- **Upgrading while disabled:** if `xinput1_4.dll.off` exists and `xinput1_4.dll` does not, update `xinput1_4.dll.off` instead of re-enabling VISE behind the user's back (or explicitly reflect the enabled state in launcher UI).

For per-plugin or per-script toggling, move individual files between `plugins/<name>.asi` <-> `plugins/.disabled/<name>.asi` and `scripts/<name>.luau` <-> `scripts/.disabled/<name>.luau`. This matches `tools/vise-manage.py` so CLI and GUI tools interoperate cleanly.

For packages, toggle the whole directory: `packages/<id>/` <-> `packages/.disabled/<id>/`. Do not split a package's files across the two roots, and do not leave both copies active: the runtime loads the active folder and logs the disabled copy as shadowed if both are valid.

---

## 3. Programmatic `Install-VISE.cmd` Integration

Launchers that prefer delegating installation and cleanup to VISE's first-party installer can invoke `Install-VISE.cmd` non-interactively from the extracted bundle root:

```cmd
Install-VISE.cmd /install "C:\Path\To\Runner"
Install-VISE.cmd /uninstall "C:\Path\To\Runner"
Install-VISE.cmd /help
```

Alias flags `--install`, `-install`, `--uninstall`, `-uninstall`, `--help`, `-h`, and `/?` are also accepted. When any CLI flag is passed, `Install-VISE.cmd` never pauses for keyboard input and returns deterministic exit codes.

### Exit Codes

| Code | Meaning | Launcher Action |
| --- | --- | --- |
| `0` | Success | Refresh installed version from `vise-bundle.json` |
| `1` | Error (bad arguments, missing/invalid path, pure `.rpf` game folder rejected, permission denied, unexpected I/O failure) | Surface stderr/stdout to user; check write permissions |
| `2` | Missing bundle DLLs (`xinput1_4.dll` or `vise_core.dll` not next to `Install-VISE.cmd`) | Re-extract the full ZIP archive before invoking |
| `3` | Runner process is currently running from the target folder or DLLs are file-locked | Prompt user to close the runner and retry |
| `4` | Nothing to uninstall (`/uninstall` found no VISE files, manifest, or backup in target) | Treat as already uninstalled |

### Automatic Subfolder Redirect Rules

`Install-VISE.cmd` and `vise-manage install` look for a runner executable in the supplied directory, then in its `bin\`, `engine\`, or Rust `target\release\` and `target\diag\` subdirectories. They also check nested fork packages, including layouts such as `Ignition\larp\bin\` and `AmericasLauncher\sources\<fork>\target\release\`. If a launcher contains several runner folders, pass the desired runner folder explicitly.

Automatic discovery reads VODKA's `paths.larpExe` from `%APPDATA%\app.skuza.vodka\launcher-config.json` and AmericasLauncher's `CustomRunnersDir` from its `config.json`. A `bin\` folder with runner markers such as `config.toml` or XInput DLLs, or an AmericasLauncher build directory, can also qualify when it contains exactly one eligible executable. Setup programs, launcher executables, updaters, and crash reporters are excluded. Folders containing raw GTA VI data without a detected runner are rejected.

### Install Manifest & Backup Guarantees

- Copies `xinput1_4.dll`, `vise_core.dll`, `vise-bundle.json`, `profiles/`, `plugins/`, `scripts/`, `tools/`, and prepares `mods/` + `mods/stream/`.
- Backs up a non-VISE `xinput1_4.dll` to `xinput1_4.dll.pre-vise.bak`, or `.pre-vise.bak-2` and so on if that name holds a different file, and never overwrites an existing backup. `/uninstall` restores `.pre-vise.bak`, unless the current `xinput1_4.dll` is no longer the one VISE installed, in which case it is kept.
- Keeps scripts you edited, on upgrade and on `/uninstall`. A script that differs from the bundle and has no install record is copied to `<name>.pre-vise.bak` before an upgrade replaces it.
- Leaves plugins and scripts in `.disabled/` disabled, and updates them there.
- Backs up differing local builds of `vise_core.dll` and bundled `.asi` plugins beside the binaries before replacing them. Uninstall keeps locally changed binaries and leaves `.pre-vise.bak` copies available for manual recovery.
- Preserves existing `vise.ini`, `vise.ini.bak`, `plugins/vise-menu-settings.json`, `plugins/vise-mnk.ini`, custom mods, and custom scripts. Uninstall removes `vise.ini` only when its hash still matches a default the installer created. Older manifests without a config hash leave the file in place.
- Stages each replacement next to its destination. If installation fails before the manifest commits, the installer restores previous files in reverse order and removes newly created files. Empty directories and permanent backups can remain. If restoration fails, the installer reports the affected file and the location of any retained `.vise-old-*` copy. Keep the runner closed until recovery is complete. Forced termination or power loss can interrupt rollback.
- When installing in place, the installer uses `SHA256SUMS.txt` and previous install hashes to distinguish shipped files from personal ones. It skips unrecorded files. Only missing README files are created under `mods/`. Uninstall ignores script saves under `scripts/.data/`, mod assets, and paths outside the installer payload even if an old manifest lists them.
- Reads valid Windows `.vise-manage-manifest.json` records when upgrading or uninstalling a CLI install. The newer record supplies the hash for overlapping files. Uninstall removes both recognized records.
- Writes `.vise-install-manifest.json` (`schema: "vise.installer_manifest.v1"`, with a SHA-256 per installed file in `file_hashes`) so `/uninstall` removes only VISE-owned files (including `vise-bundle.json`) and prunes VISE subdirectories only when completely empty.
- **This release:** `Install-VISE.cmd` and `vise-manage` do not install package payloads. Their allowlists and install manifests cover only flat runtime paths, and neither writes under `packages/`; package installation is launcher-owned. Because every package is outside the installer payload, install, upgrade, and `/uninstall` leave package directories untouched.
  - **Junction caveat:** those guarantees assume every traversed destination ancestor - `<runner>/scripts`, `<runner>/plugins`, and every directory below them on the path being written or removed (for example `scripts/lib`) - is a real directory, not a junction or reparse point. If any such ancestor resolves inside `packages/<id>/`, a write or removal under the flat path reaches the package's real files, so `Install-VISE.cmd`/`vise-manage` can modify or delete package bytes through it. Before writing or uninstalling, check every traversed ancestor and reject or detach such a junction; otherwise treat the reached files as installer-owned and apply the same record, hash, backup, and restore rules as flat files.
- **Contract for an installer or launcher that adds package support:** record each file it owns under the real per-file path (`packages/<id>/vise.mod.json`, `packages/<id>/scripts/main.luau`, `packages/<id>/plugins/<name>.asi`, ...) in the same `{path, sha256}` map. A package can live in either location - active `packages/<id>/` or disabled `packages/.disabled/<id>/` - so record which location the install owns for each package and resolve every record against both roots (`<packages-root>/<id>/<relative>` and `<packages-root>/.disabled/<id>/<relative>`). Hash, update, back up, or remove the copy at the recorded location; keep a disabled package disabled when updating it, keep one record per package when it moves between the two locations, and never create a second record for the disabled path. If both locations hold the same recorded file, stop and report the conflict - do not choose a copy; the user decides which folder to keep. Accept only `packages/<id>/**` and `packages/.disabled/<id>/**` through a strict per-extension allowlist that rejects `..`, absolute paths, drive letters, symlinks/reparse points, and ids the `vise.mod.v1` folder-name rule rejects. Replace only unchanged recorded files, back up a user-edited one like an edited script, and on uninstall remove only unchanged recorded files - never an unrecorded package or an unrecorded `.disabled/<id>` folder. Prune a package directory only when the install emptied it and no unrecorded files remain, in whichever location it occupied.
- A package is one install transaction: one record, one version, one delete. Do not merge package files into a flat `scripts/<id>.luau` receipt.

For read-only health checks, plugin/script inventories, and log diagnostics in JSON, launchers can also invoke `tools/vise-manage.py doctor --target "<dir>" --json` (see [`docs/installer-cli.md`](installer-cli.md)).

---

## 4. Coexisting With Third-Party Hooks (ViceHook, Kerosene, Custom Bridges)

Multiple modding frameworks cannot safely own `xinput1_4.dll` at the same time — overwriting `xinput1_4.dll` silently disables whichever framework was replaced, and installing competing inline detours on `scrThread_interp` (RVA `0x03DE2550`) or `IDXGISwapChain3::Present` causes crashes or double-dispatch.

### Recommended Integration Model: VISE C ABI 1.7 Bridge Plugin

Instead of replacing `xinput1_4.dll`, ship third-party hook adapters or compatibility shims (for example, a ViceHook or Kerosene loader bridge) as a **VISE C ABI 1.7 plugin** inside `plugins/*.asi`:

- **Single entry proxy:** VISE owns `xinput1_4.dll` -> `vise_core.dll`, PE image matching (`VirtualQuery` + `profiles/1.0.2.1.json`), `.pdata` native discovery (`6,829 / 6,829` live handlers), SEH/POSIX fault containment, and the `0x03DE2550` script-thread tick bridge.
- **Deterministic load order:** `vise_core.dll` loads every `plugins/*.asi` in lexicographical order after the title PE is matched, then loads the native files declared by active packages (`vise.mod.json -> plugins`), sorted by `(load_order, package id, package-relative path)`. Package natives therefore always load after every flat plugin, including the bridges. A flat plugin whose filename a package declares is skipped; the package wins and one log line names the loser.
- **Zero raw ABI coupling:** The bridge plugin links only against `sdk/include/vise.h` (or `vise.hpp`), negotiates ABI 1.7 (strictly backward compatible with ABI 1.0–1.6) at startup, and forwards native calls / ticks cleanly through `vise_host_api_v1`:

```c
#include <vise.h>

static vise_handle_t g_tick = {0, 0};

static void VISE_CALL bridge_tick(void *user, double dt_seconds)
{
    const vise_host_api_v1 *host = (const vise_host_api_v1 *)user;
    /* Drive bridged scripts safely on the title script thread; invoke natives via host->invoke_native */
    (void)host;
    (void)dt_seconds;
}

VISE_PLUGIN_EXPORT vise_status_t VISE_CALL
vise_plugin_init(const vise_host_api_v1 *host, vise_plugin_info_v1 *info)
{
    if (!host || host->abi_major != VISE_ABI_MAJOR || host->abi_minor < VISE_ABI_MINOR ||
        host->size < sizeof(vise_host_api_v1)) {
        return VISE_ERR_ABI_MISMATCH;
    }

    info->size = sizeof(*info);
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = VISE_ABI_MINOR;
    info->name = (vise_str_view_t){"third-party-bridge", 18};
    info->version = (vise_str_view_t){"1.0.0", 5};
    info->author = (vise_str_view_t){"Launcher", 8};

    if (!host->query_capability(host->ctx, (vise_str_view_t){"natives", 7})) {
        return VISE_ERR_UNAVAILABLE;
    }

    return host->register_tick(host->ctx, &bridge_tick, (void *)host, &g_tick);
}
```

### Launcher Rules for Third-Party Hook Coexistence

1. **Never overwrite VISE's `xinput1_4.dll`** when installing a third-party hook if VISE is enabled; install the third-party hook's VISE bridge `.asi` into `plugins/` instead.
2. **If a user already has an unrelated `xinput1_4.dll`** before installing VISE, preserve it as `xinput1_4.dll.pre-vise.bak` (as `Install-VISE.cmd` does) and restore it on uninstall.
3. **Avoid duplicate overlays:** if a third-party plugin renders its own DX12 overlay, keep `enable_overlay = false` in `vise.ini` or route UI drawing through VISE's `register_ui` / Luau UI bridge.

See [`docs/abi.md`](abi.md) and [`docs/natives-abi-1.1.md`](natives-abi-1.1.md) for the complete C ABI 1.7 contract and native dispatch spec.

---

## 5. Linux & SteamOS Integration (`LD_PRELOAD`)

On Linux and SteamOS (for example `xmem` or Linux Vesper), VISE ships as a single ELF64 x86-64 shared object `libvise_core.so` inside `VISE-Linux-Runner-Bundle-<ver>-linux-x64.tar.gz`, accompanied by `vise-bundle.json`, `profiles/`, `plugins/*.so`, `scripts/`, `vise.ini`, and `SHA256SUMS.txt`.

### Launching via `LD_PRELOAD`

Apply `LD_PRELOAD` directly to the runner process (never export it globally into wrapper shells so helper binaries like `bash` or `python3` do not preload `libvise_core.so`):

```bash
VISE_ROOT_DIR=/opt/vise \
LD_PRELOAD=/opt/vise/libvise_core.so \
exec /opt/runner/xmem --game /path/to/game_scarlett_master.exe
```

On **SteamOS / Steam Deck**, set Steam Launch Options to:

```text
VISE_ROOT_DIR=/home/deck/vise LD_PRELOAD=/home/deck/vise/libvise_core.so %command%
```

### Environment Variables

| Variable | Default | Behavior |
| --- | --- | --- |
| `VISE_ROOT_DIR` | Directory of `libvise_core.so` (resolved via `dladdr`) | Root directory for `vise.ini`, `vise.log`, `profiles/`, `plugins/`, `scripts/`, and `packages/` |
| `VISE_LINUX_DISABLE` | unset (`0`) | Set to `1` to prevent `__attribute__((constructor))` from auto-bootstrapping on load (for wrapper child processes or manual `dlopen` control) |
| `VISE_LINUX_SKIP_TLS_CHECK` | unset (`0`) | Set to `1` to bypass the `ARCH_GET_GS` / TEB `[gs:0x58][0]+0x1454` script-thread probe on experimental runners with non-standard TLS layouts |

### Linux Package Root

Package discovery uses the sibling of the configured scripts directory — `$VISE_ROOT_DIR/packages/` by default, or `$VISE_ROOT_DIR/custom/packages/` with `scripts_dir=custom/scripts` — with the same manifest, `.disabled`, load-order, and trust rules as Windows. Core scanning/native loading and Luau discovery both resolve `<scripts_dir>/../packages/`, so they always agree. A package or package root outside `VISE_ROOT_DIR` is not supported: `libvise_core.so` does not follow a symlinked package directory or a manifest/entry that escapes the package, and a launcher must not point `VISE_ROOT_DIR` at a tree it does not own. Disable a package on Linux with `packages/<id>/` <-> `packages/.disabled/<id>/`; the runtime performs no writes under `packages/`.

### Programmatic Linux Bootstrap (`dlopen` + `vise_core_bootstrap_utf8`)

Native Linux launchers that prefer explicit lifecycle control instead of constructor auto-start can set `VISE_LINUX_DISABLE=1`, load `libvise_core.so` with `dlopen(..., RTLD_NOW | RTLD_LOCAL)`, and invoke its C runtime entry points (declared in `core/include/vise/core_runtime.h`):

```c
int  vise_core_bootstrap_utf8(const char *root_dir);  /* 1 on success, 0 on failure; NULL uses VISE_ROOT_DIR / dladdr dir */
int  vise_core_get_status(vise_core_status_info_t *out_status); /* size-tagged V1 (24B) / V2 (40B) status snapshot */
void vise_core_shutdown(void);                        /* idempotent clean drain, unhook, dlclose plugins, flush vise.log */
```

For full Linux build, SteamOS deployment, and troubleshooting instructions, see [`docs/linux-runner-guide.md`](linux-runner-guide.md).
