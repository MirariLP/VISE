# VISE Manager

Standalone native Windows desktop app for **VISE** (*VI Script Extender*). Gives players and
modders one lightweight window to manage VISE installs, configs, mods, Hub installs, tuning
presets, logs, and support reports without touching a terminal.

Built with **Rust + Tauri v2** (native Win32 WebView2, Windows Schannel TLS via `reqwest`,
native file/folder dialogs via `rfd`, single-instance `vise://` deep links, and built-in
self-updater) and ships as a **single standalone `VISE-Manager.exe`** with zero Python,
zero `.NET` CLR, and zero `_internal/` folder.

## Features

| Area | What it does |
| :--- | :--- |
| **Runners & Updates** | Auto-detects 60+ GTA VI runners and launchers (VIctory/Bogdy, VODKA, VIKit, ReVictory/Rodrion, DILIH sidecar, Darner / Darner Native, Hustler / Fidelity-Hustler / Macko AMD, LarpSandwich Native, AmericasLauncher, Ignition, XSEmu, Coroq & Kelvaroq script-hook hosts, and custom folders). Toggles the VISE proxy (`xinput1_4.dll` ⇄ `.off`), launches or opens the runner folder, installs/updates Coroq & Kelvaroq cleanly into a dedicated `VISE-Hook` folder via `VISE-Kelvaroq-*.zip` (never drops `xinput1_4.dll` into Coroq/Kelvaroq root), checks for both **VISE** and **VISE Manager** updates automatically via Windows native TLS with `vise.website` mirror fallback, updates atomically with running-process guard, backup, rollback, and full `SHA256SUMS.txt` verification, and supports clean Uninstall with pre-VISE `xinput1_4.dll` restore. |
| **Mods, Hub & Presets** | One-click installs from [vise.website](https://vise.website) (in-app Hub browser or `vise://install/<slug>` deep links) with SHA-256 verification and tracked uninstalls. Drag-and-drop or browse to install `.asi`, `.luau`, `.dgtex`, `.vpatch.json`, streaming assets, or `.zip` mod packs. Collapses loose streaming asset packs cleanly into grouped entries, manages `vise.mod.v1` packages, toggles `.asi` / `.luau` files via `.disabled/`, and manages `vise.xml_preset.v1` tuning presets with conflict detection. |
| **Config, Logs & Reports** | Comment/format-preserving `vise.ini` editor (guided + raw INI), live `vise.log` tailer with severity + plugin filters and search, and one-click sanitized bug report `.zip` export (redacts user paths and tokens; excludes binaries and saves). |

## Requirements

- Windows 10/11 x64 (Microsoft Edge WebView2 Runtime — preinstalled on Windows 11 and modern Windows 10)
- To build from source: Rust toolchain (`rustup` / `cargo`, stable 1.85+) with MSVC build tools

## Tests

```powershell
cargo test --manifest-path tools/vise-manager/src-tauri/Cargo.toml
```

All tests are offline and isolated (never write to your real `%LOCALAPPDATA%\VISE` profile).

## Build the Windows app

```powershell
cargo build --release --manifest-path tools/vise-manager/src-tauri/Cargo.toml
```

Result: `target\release\VISE-Manager.exe` (or `%CARGO_TARGET_DIR%\release\VISE-Manager.exe`).

Useful CLI flags:

```powershell
.\VISE-Manager.exe --version       # print version
.\VISE-Manager.exe --self-test     # headless backend + asset smoke test (exit 0)
.\VISE-Manager.exe "vise://install/<slug>"
```

## Layout

```text
tools/vise-manager/
├─ src-tauri/
│  ├─ Cargo.toml, Cargo.lock, tauri.conf.json, build.rs
│  ├─ icons/                     # generated hollow-V app icons
│  └─ src/
│     ├─ main.rs, lib.rs         # Tauri v2 entry, single-instance deep links, --self-test
│     ├─ bridge.rs               # JS <-> Rust IPC command dispatcher
│     ├─ runners.rs              # 60+ runner detection, Coroq/Kelvaroq hook routing, launcher
│     ├─ updater.rs              # atomic VISE + VISE-Kelvaroq updater with SHA-256 & rollback
│     ├─ self_update.rs          # Manager self-updater (cleans legacy _internal/ folders)
│     ├─ mods.rs, hub.rs         # mod/package/asset manager + vise.website Hub client
│     ├─ presets.rs, ini_edit.rs # XML preset conflict engine + lossless vise.ini editor
│     ├─ log_tail.rs, bundle.rs  # vise.log tailer + redacted support bundle exporter
│     ├─ protocol.rs, settings.rs, http_client.rs, models.rs
├─ web/                          # Vice Dusk UI (index.html, app.js, styles.css, fonts, art)
└─ assets/vise-manager.ico       # source hollow-V app icon
```

## Safety model

- **No telemetry:** GitHub and `vise.website` are contacted only for release checks, Hub browsing, and user-initiated downloads.
- **Native Windows TLS:** Uses Windows Schannel (`reqwest` `native-tls`) so system root CAs stay up to date automatically — no stale bundled OpenSSL CA stores and no `.NET`/Python Mark-of-the-Web crashes.
- **Non-destructive updates:** Staged writes with rollback, SHA-256 verification of every listed bundle file, pre-update backup directory, and strict preservation of user config, mods, scripts, packages, custom plugins, and runner files.
- **Sanitized reports:** Exported bundles redact user-profile paths, bearer tokens, and `token = ...` values; raw `vise.ini`, binaries, and saves are never included.
