# Linux & SteamOS Compatibility Runner Guide (`LD_PRELOAD`)

This guide explains how to build, install, diagnose, and run VISE on Linux and SteamOS — both with the native Linux `LD_PRELOAD` runtime (`libvise_core.so`) for **PengVIn** (native ELF), **`xmem`**, and Linux Vesper, and with **PengVIn** or Windows forks running under **Proton / Wine**.

VISE is MIT-licensed and never patches or redistributes runner binaries or title assets. `libvise_core.so` attaches cleanly at process startup via the dynamic linker, discovers the mapped PE64 title image through `/proc/self/maps`, enumerates embedded `.pdata` native handlers, isolates plugin faults with POSIX signal telemetry, and hosts native ABI 1.7 plugins (`plugins/*.so`) alongside hot-reloadable Luau mods (`scripts/*.luau`).

---

## 1. Architecture Overview (Linux vs Windows)

| Component | Windows (`xinput1_4.dll` + `vise_core.dll`) | Linux / SteamOS (`libvise_core.so` via `LD_PRELOAD`) |
| --- | --- | --- |
| Entry point | `xinput1_4.dll` proxy -> `vise_core_bootstrap` | `__attribute__((constructor))` / `__attribute__((destructor))` |
| Process image discovery | `VirtualQuery` (`MEM_COMMIT` + executable `.text` verification) | `/proc/self/maps` parser (`r-xp` / `rwxp` verification, rejecting `rw-p` heap copies and handling split Wine/Proton segments) |
| Safe memory probing | Isolated SEH (`__try` / `__except`) | `process_vm_readv(getpid(), ...)` + shared POSIX signal guard (`vise::core::invoke_guarded`) |
| Plugin fault isolation & crash telemetry | SEH with `GetModuleHandleExW` / `GetModuleFileNameW` module+RVA telemetry | Chaining POSIX `sigaction` (`SIGSEGV`, `SIGBUS`, `SIGILL`, `SIGFPE`) + `sigsetjmp`/`siglongjmp` with `ucontext_t` IP/access capture and `dladdr` module+RVA telemetry |
| `.pdata` native discovery | `IMAGE_DIRECTORY_ENTRY_EXCEPTION` via `<windows.h>` | Portable C++20 PE64 `.pdata` parser (`linux_pdata_scanner.{hpp,cpp}`) |
| Inline script-thread hook | `VirtualAlloc` + `VirtualProtect` | W^X `mmap` near-RIP trampoline + `mprotect` (`LinuxInlineHook`) |
| Calling convention bridge | Native Win64 ABI | `__attribute__((ms_abi))` <-> System V AMD64 ABI |
| Title TLS thread probe | `__readgsqword(0x58)` -> `slot0 + 0x1454` | `arch_prctl(ARCH_GET_GS)` -> `[gs_base + 0x58][0] + 0x1454` |
| Plugin loading | `LoadLibraryExW` (`plugins/*.asi`) | `dlopen(..., RTLD_NOW \| RTLD_LOCAL)` (`plugins/*.so`) |
| Luau scripting plugin | `plugins/vise-luau.asi` (`scripts/*.luau`) | `plugins/libvise-luau.so` (`scripts/*.luau`) |
| Installer & diagnostics CLI | `Install-VISE.cmd`, `tools/vise-manage.ps1` | `Install-VISE.sh`, `tools/vise-manage.sh` (`install`, `doctor`, `plugins`, `scripts`, `new-mod`) |

### Boot Lifecycle on Linux

```text
LD_PRELOAD=./libvise_core.so ./xmem ...
  └─ ld-linux-x86-64.so.2 runs vise_linux_preload_init() constructor
       ├─ Stays single-threaded (PengVIn calls unshare before it creates threads)
       ├─ Starts the worker after unshare() returns 0, or on the first pthread_create
       │    (VISE_LINUX_EAGER_WORKER=1 or VISE_LINUX_EAGER_INIT=1 spawns it here instead)
       ├─ Resolves VISE root directory (VISE_ROOT_DIR or dladdr() directory of libvise_core.so)
       ├─ Opens <root>/vise.log and parses optional <root>/vise.ini
       ├─ Loads <root>/profiles/*.json (build profiles + natives*.json catalogs)
       └─ Worker thread:
            ├─ Polls /proc/self/maps until target PE64 image matches
            │    (SizeOfImage, COFF TimeDateStamp, executable code region, script_tick prologue)
            ├─ Verifies named native RVAs and discovers all 6,829 .pdata natives
            ├─ Attaches ABI 1.7 NativeRegistry ({ args, result, arg_count, pad } via ms_abi)
            ├─ Loads <root>/plugins/*.so in lexicographical order via dlopen
            │    (every plugin init/tick/UI/shutdown callback runs inside POSIX signal isolation)
            ├─ Discovers optional vise_luau_watch_directory via dlsym and watches <root>/scripts/
            ├─ Installs script-thread inline detour at RVA 0x03DE2550 (or steady-clock fallback)
            └─ Cleanly drains, unhooks, dlcloses plugins, and flushes vise.log in destructor
```

### POSIX Plugin Fault Isolation & `dladdr` Telemetry

`libvise_core.so` and `vise::offline::Core` share a single nested POSIX signal guard (`vise::core::invoke_guarded`) covering `SIGSEGV`, `SIGBUS`, `SIGILL`, and `SIGFPE`:

- **Clean runner signal chaining:** Signals raised outside a VISE-guarded callback chain directly to any previously installed runner or Wine/Proton signal handler.
- **Actionable crash diagnostics:** When a `.so` plugin faults during `vise_plugin_init`, a tick callback, a UI callback, or `vise_plugin_shutdown`, VISE captures the faulting instruction pointer (`REG_RIP`) and access-violation direction (read/write/DEP from `REG_ERR`), resolves the faulting shared object and RVA via `dladdr`, logs a single-line summary to `vise.log` (for example `EXCEPTION_ACCESS_VIOLATION (0xC0000005) reading 0x0000000000000000 at my_plugin.so+0x12A0 (ip=0x...)`), and quarantines the faulting plugin while keeping the runner and other plugins alive.
- **Nested native trampoline safety:** Native calls made from inside a plugin tick run inside a nested guard frame so a faulting native handler cleanly returns `VISE_ERR_INTERNAL` without corrupting outer plugin frames.

---

## 2. Native Linux tarball layout

The archive `VISE-Linux-Runner-Bundle-0.5.0-linux-x64.tar.gz` extracts to one directory.

```text
VISE-Linux-Runner-Bundle-0.5.0-linux-x64/
|-- Install-VISE.sh
|-- README-LINUX.txt
|-- libvise_core.so
|-- vise.ini
|-- vise-bundle.json
|-- README.md
|-- LICENSE
|-- SHA256SUMS.txt
|-- profiles/
|   |-- 1.0.2.1.json
|   `-- natives.1.0.2.1.json
|-- plugins/
|   |-- libvise-luau.so
|   `-- .disabled/
|       `-- hello.so
|-- scripts/
|   |-- lib/
|   |   `-- *.luau and *.png modules and assets
|   `-- examples/
|       |-- *.luau
|       |-- game_ui_quadrants.png
|       |-- game_ui_demo/
|       |   |-- icon.png
|       |   |-- wallpaper.png
|       |   |-- wallpaper_blurred.png
|       |   `-- click.wav
|       `-- ui_kit_examples/
|           `-- *.png
|-- sdk/
|   |-- luau/
|   |   `-- vise.d.luau
|   `-- vscode/
|       `-- bundled VS Code files, including vise.ini.schema.json
|-- tools/
|   |-- ragetools-pr-patches.json
|   |-- validate-luau-scripts.py
|   |-- vise-manage.py
|   |-- vise-manage.sh
|   `-- vise-manage.ps1
`-- licenses/
    `-- Luau.txt
```

The packager includes `plugins/libvise-luau.so` by default, `plugins/.disabled/hello.so` if built and enabled for packaging, and `licenses/Luau.txt` if found in the Luau build dependency. The `ui_kit_examples/` directory is included when it contains PNGs. The runtime creates `vise.log` after launch.

`README-LINUX.txt` is the short warning that ships in the tarball. `libvise_core.so` and `plugins/libvise-luau.so` are an `LD_PRELOAD` runtime. They are not PengVIn launcher plugins. Importing either `.so` in the PengVIn launcher plugin UI uses a different ABI and reports `Built for an old PengVIn`. Install with `./Install-VISE.sh`, then start the runner with the generated `run-with-vise.sh` (that script is not inside the tarball; the installer writes it next to the runner).

## 3. Building on Linux

### Prerequisites

- Linux x86_64 with GCC 11+ or Clang 14+ (C++20 required)
- CMake 3.24+ and Ninja (or Make)

### Configure & Build

```bash
cmake -S . -B build-linux \
  -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DVISE_BUILD_CORE=ON \
  -DVISE_BUILD_ADAPTERS=ON \
  -DVISE_BUILD_HOSTS=ON \
  -DVISE_BUILD_PLUGINS=OFF \
  -DVISE_BUILD_LUAU_PLUGIN=ON \
  -DVISE_BUILD_LUAU_TESTS=ON \
  -DCMAKE_COMPILE_WARNING_AS_ERROR=ON

cmake --build build-linux
ctest --test-dir build-linux --output-on-failure
```

Artifacts produced:
- `build-linux/adapters/linux_preload/libvise_core.so` — the `LD_PRELOAD` runtime shared library
- `build-linux/plugins/luau/libvise-luau.so` — the native Linux first-party Luau scripting plugin (`vise_plugin_init`, `vise_luau_watch_directory`, etc.)
- `build-linux/adapters/linux_preload/vise_linux_portability_tests` — CTest unit suite (`vise.adapter.linux_portability`) verifying `/proc/self/maps` parsing, `rw-p` heap rejection, PE64 `.pdata` scanning, GTA VI short/near `js` hash extraction, and near-RIP detour encoding
- `build-linux/hosts/test-host/luau/vise_offline_luau` — CTest suite (`vise.offline.luau_*`) verifying Luau sandboxing, coroutine `WAIT()` scheduling, hot-reload directory watching, ABI 1.7 native marshaling, and UI bridge lifecycle

> **Note:** The portable library (`vise_linux_preload_portable`) and `vise.adapter.linux_portability` test suite also build and run on Windows x64 so regressions are caught on both platforms.

### Packaging the Linux Runner Bundle

To package a self-contained drop-in tarball from your Linux Release build directory, run `scripts/package-linux-bundle.sh`:

```bash
bash scripts/package-linux-bundle.sh --build-dir build-linux --out-dir build-linux/dist --version 0.5.0
```

The command writes `build-linux/dist/VISE-Linux-Runner-Bundle-0.5.0-linux-x64.tar.gz`. Omit `--version` to take the version from `CMakeLists.txt`. Use `--no-luau` to omit the Luau plugin and `--no-hello` to omit the optional sample plugin. The packager verifies the ELF64 x86-64 headers, archive inventory, and SHA-256 checksums.

## 4. Install and launch

### One-step Linux installer (`Install-VISE.sh`)

Both `VISE-Linux-Runner-Bundle-*-linux-x64.tar.gz` (for native Linux ELF runners) and `VISE-Runner-Bundle-*-windows-x64.zip` (for Proton/Wine runners such as PengVIn `run.sh`) ship **`Install-VISE.sh`** at the archive root. Extract the archive and run:

```bash
# Interactive menu (or press Enter at the prompt to auto-detect PengVIn / xmem / Vesper)
./Install-VISE.sh

# Non-interactive install, health check, and clean uninstall
./Install-VISE.sh --install /path/to/runner
./Install-VISE.sh --doctor /path/to/runner
./Install-VISE.sh --uninstall /path/to/runner
```

`Install-VISE.sh` verifies `SHA256SUMS.txt`, automatically redirects into runner subfolders (`bin/`, `target/release/`, `target/x86_64-pc-windows-msvc/release/`, `target/x86_64-unknown-linux-gnu/release/`), preserves `vise.ini` and user edits, backs up pre-existing binaries, and prints the exact launch command for your runner. It requires Python 3.8+.

VODKA auto-detection also checks `~/Games`, `~/.local/share` (or `XDG_DATA_HOME`), the VODKA launcher configuration at `~/.config/app.skuza.vodka/launcher-config.json` (or `XDG_CONFIG_HOME`), and common Wine/Steam Proton prefixes. Use the Windows ZIP for `vodka.exe` under Wine/Proton and the Linux tarball for native `vodka`. For custom prefixes, set `WINEPREFIX` or `STEAM_COMPAT_DATA_PATH`, or pass `--target /path/to/runner` directly.

#### Change the VISE Menu key when PengVIn captures Insert

Close the runner and run this command from the extracted VISE bundle.

```bash
python3 tools/vise-manage.py menu-key Home --target /path/to/runner
```

The command creates or updates `plugins/vise-menu-settings.json` beside the installed menu, preserving other settings. From a source checkout, use `python3 scripts/vise-manage.py` instead. On Windows, use `python tools/vise-manage.py` with the same arguments.

For a manual edit, set the numeric `toggle_vk` field inside the existing `ui` object. If the settings file is missing, create it with the following contents.

```json
{"version": 1, "ui": {"toggle_vk": 36}}
```

Available keys are Insert (45), F4 (115), F5 (116), F8 (119), F9 (120), and Home (36). F4 also accepts Insert, so choose Home or another unclaimed key to avoid the conflict. Launch the runner again to apply the change.

### PengVIn (Linux)

> **Note:** Do not add `github.com/letilav0/VISE` inside PengVIn's built-in Mod Manager ("Add Source") — PengVIn will reject it with `has no catalog.json or mod.toml`. VISE is installed from GitHub Releases using `Install-VISE.sh` below.

**PengVIn** installs appear in two layouts on Linux/SteamOS — pick the bundle that matches the executable inside your PengVIn directory (`vise-manage doctor` warns if the bundle and runner mode do not match):

#### Option A: PengVIn via Proton / Wine (`run.sh` + `.exe` runner)

If your PengVIn folder contains `run.sh` alongside a Windows runner binary (for example `target/x86_64-pc-windows-msvc/release/victory.exe` or `pengvin.exe`), use the **Windows runner bundle** so you get the full DX12 overlay trainer (`vise-menu.asi`), `vise-vfs.asi`, `vise-mnk.asi`, `vise-luau.asi`, and ViceHook/ScriptHook-VI compatibility:

1. Download **`VISE-Runner-Bundle-<version>-windows-x64.zip`** from GitHub Releases and extract it to a separate folder.
2. Run the one-step installer against your PengVIn root folder (it redirects into `target/x86_64-pc-windows-msvc/release/` or `bin/` automatically):

   ```bash
   bash ./Install-VISE.sh --install ~/Games/PengVIn
   bash ./Install-VISE.sh --doctor ~/Games/PengVIn
   ```

3. Launch PengVIn with `xinput1_4=n,b` included in `WINEDLLOVERRIDES` alongside PengVIn's existing overrides:

   ```bash
   cd ~/Games/PengVIn
   ./run.sh play 'WINEDLLOVERRIDES=mmdevapi=b;d3dcompiler_47=n,b;xinput1_4=n,b;winemenubuilder.exe=d'
   ```

   If you already pass custom overrides (such as `dxgi=n,b` for ultrawide fixes or `winmm=n,b`), keep them and append `;xinput1_4=n,b`.
4. After launch, confirm `vise.log` next to the runner `.exe` reports `matched target image: build='1.0.2.1'` and press **F4** or **Insert** to open **VISE Menu**.

#### Option B: PengVIn Native Linux ELF (`pengvin` / `pengvin-linux`)

If your PengVIn build produces a native Linux x86_64 ELF binary (`pengvin` or `pengvin-linux`, directly in the folder, `bin/`, `target/release/`, or `target/x86_64-unknown-linux-gnu/release/`), use the **Linux runner bundle**:

1. Download **`VISE-Linux-Runner-Bundle-<version>-linux-x64.tar.gz`**, extract it, and install:

   ```bash
   tar -xzf VISE-Linux-Runner-Bundle-0.5.0-linux-x64.tar.gz
   cd VISE-Linux-Runner-Bundle-0.5.0-linux-x64
   ./Install-VISE.sh --install /path/to/PengVIn
   ./Install-VISE.sh --doctor /path/to/PengVIn
   ./Install-VISE.sh --pengvin /path/to/PengVIn
   ```

   `--game-dir` and `--runner-dir` are aliases of `--target`.

2. Launch with the generated wrapper, or with an absolute `LD_PRELOAD` path pointing to `libvise_core.so`:

   ```bash
   cd /path/to/PengVIn
   ./run-with-vise.sh
   # same attach, written out:
   LD_PRELOAD="$PWD/libvise_core.so" VISE_ROOT_DIR="$PWD" ./pengvin
   ```

   PengVIn calls `unshare(CLONE_NEWUSER | CLONE_NEWNET)` before it creates any thread. `libvise_core.so` does not spawn its worker from the constructor, so that `unshare` still sees a single-threaded process. The worker starts after `unshare` returns 0, or on the runner's first `pthread_create` when the process never calls `unshare`. No extra environment variable is required for that deferral. A process whose name contains `pengvin` (`pengvin`, `pengvin-linux`) takes the same path. Shells, `bwrap`, `steam-runtime`, and the PengVIn launcher GUI stay dormant even when they inherit `LD_PRELOAD`. `run-with-vise.sh` also exports `VISE_LINUX_TARGET_COMM` set to the runner basename, so a helper whose name is not that binary does not start the worker. After `fork`, the child only forwards `unshare` and `pthread_create` until `exec` loads a fresh image. `exec` of `bwrap`, `sh`, or `steam-runtime` loads the library again and applies the same helper rule. Set `VISE_LINUX_EAGER_WORKER=1` (or `VISE_LINUX_EAGER_INIT=1`) only if you need the historical constructor spawn on the game process itself.

   Steam launch options, when the shortcut already starts `pengvin`:

   ```text
   LD_PRELOAD="/absolute/path/to/PengVIn/libvise_core.so" VISE_ROOT_DIR="/absolute/path/to/PengVIn" VISE_LINUX_TARGET_COMM="pengvin" %command%
   ```

> **Auto-detection tip:** `Install-VISE.sh` and `vise-manage.sh` scan `~/pengvin`, `~/PengVIn`, `~/Games/PengVIn`, `~/opt/`, `~/.local/share/pengvin`, `launcher/versions/<version>/bin`, `nightly/`, and `/opt/` when `--target` is omitted. Set `PENGVIN_DIR=/path/to/PengVIn` (or `VISE_LINUX_RUNNERS_DIR`) to point directly at a custom location.

### Native Linux or SteamOS runner (`xmem` / Linux Vesper)

1. Download the Linux runner tarball or build it as shown above. Extract and verify it from the directory containing the archive.

   ```bash
   archive="$PWD/VISE-Linux-Runner-Bundle-0.5.0-linux-x64.tar.gz"
   tar -xzf "$archive"
   bundle="$PWD/VISE-Linux-Runner-Bundle-0.5.0-linux-x64"
   (cd "$bundle" && sha256sum -c SHA256SUMS.txt)
   ```

2. Copy the contents to the directory containing your native runner. Replace `/path/to/native-runner` with that directory. The trailing `/.` copies the contents of the archive root, including disabled plugins. Review existing settings and back up any files you intend to replace. For an existing installation, the manager command below preserves `vise.ini` and tracks installed runtime files.

   ```bash
   runner_dir="/path/to/native-runner"
   cp -a -- "$bundle/." "$runner_dir/"
   ```

   The resulting layout places `libvise_core.so`, `vise.ini`, `profiles/`, `plugins/`, and `scripts/` directly beside the runner binary.

3. Start the native runner from its directory with an absolute preload path. Append the arguments you normally pass to your runner.

   ```bash
   cd "$runner_dir"
   LD_PRELOAD="$PWD/libvise_core.so" ./xmem
   # Nativ64, using the executable name from the installed release
   LD_PRELOAD="$PWD/libvise_core.so" ./nativ64
   ```

   For a native runner started directly by Steam, use `LD_PRELOAD="/absolute/path/to/native-runner/libvise_core.so" %command%` in its launch options. When a wrapper starts the native binary, set the variable on the wrapper's `exec` invocation of the binary. The library uses its own directory as the VISE root. Set `VISE_ROOT_DIR` to an absolute directory containing the runtime assets if you store them separately.

   Nativ64 uses the same deferred startup. For a single-threaded host that never calls `unshare` or `pthread_create`, add `VISE_LINUX_EAGER_WORKER=1` to the game process launch command. The preload log reports a matching title image or that it is still waiting for one.

### Managed native Linux installation

Run the CLI from the extracted bundle. It requires Python 3.

```bash
bash "$bundle/tools/vise-manage.sh" install \
  --target "$runner_dir" --bundle "$archive" --platform linux
bash "$bundle/tools/vise-manage.sh" doctor --target "$runner_dir" --platform linux
bash "$bundle/tools/vise-manage.sh" plugins list --target "$runner_dir"
bash "$bundle/tools/vise-manage.sh" scripts list --target "$runner_dir"
```

Pass `--dry-run` to `install` to preview file changes. After launch, inspect `vise.log` in the runner directory. Use the same `LD_PRELOAD` command for a managed install.

### Windows runner under Wine or Proton

1. Use `VISE-Runner-Bundle-0.5.0-windows-x64.zip` and copy the contents of its top-level directory next to the Windows runner executable. Some runners keep their executable under `bin/`. Keep `xinput1_4.dll`, `vise_core.dll`, `vise.ini`, `profiles/`, `plugins/`, and `scripts/` together. Windows plugins use `.asi` and Luau scripts go in `scripts/`.
2. Run the existing Wine launch command with the override scoped to that invocation. For example, from the Windows runner directory:

   ```bash
   WINEDLLOVERRIDES="xinput1_4=n,b" wine ./larp.exe
   ```

   For a Windows runner launched through Proton in Steam, set the launch options to `WINEDLLOVERRIDES="xinput1_4=n,b" %command%`. The override tries the VISE proxy before Wine's built-in XInput. Keep the runner's usual Wine prefix and launch arguments. If you already set DLL overrides, add `xinput1_4=n,b` to the list and keep the other entries.
3. Check `vise.log` after launch. The bundled trainer uses its DX12 overlay backend under Wine/Proton and opens with **F4** or **Insert** when loaded. Overlay availability depends on the runner and graphics stack.

### Environment Variables

| Variable | Default | Purpose |
| --- | --- | --- |
| `VISE_ROOT_DIR` | Directory of `libvise_core.so` (via `dladdr`) | Root directory for `vise.ini`, `vise.log`, `profiles/`, `plugins/`, and `scripts/` |
| `VISE_LINUX_DISABLE` | unset (`0`) | Set to `1` to keep `libvise_core.so` dormant (useful when wrapping shell launchers that spawn helper processes before `xmem`). `unshare` / `pthread_create` do not start the worker while this is set |
| `VISE_LINUX_EAGER_WORKER` | unset | Set to `1` to spawn the worker inside the constructor. `VISE_LINUX_EAGER_INIT=1` is the same switch. Use this for a single-threaded host that never calls `unshare` or `pthread_create` |
| `VISE_LINUX_DEFER_WORKER` | deferred already | Set to `1` to force the deferred worker (also `VISE_LINUX_DEFER_UNSHARE=1`). The constructor already defers unless an eager switch above is set |
| `VISE_LINUX_TARGET_COMM` | unset (no allow-list) | Comma-separated basenames. `run-with-vise.sh` sets this to the runner name. A helper that inherits `LD_PRELOAD` stays dormant when its name is not in the list. `pengvin` also matches `pengvin-linux`. An empty value does not filter |
| `VISE_LINUX_SKIP_TLS_CHECK` | unset (`0`) | Set to `1` to bypass the `ARCH_GET_GS` / TEB `[gs:0x58][0]+0x1454` script-thread probe on experimental runners with custom TLS layouts |
| `PENGVIN_DIR` | unset | Explicit PengVIn directory used by `Install-VISE.sh` and `vise-manage` when `--target` is omitted |
| `VISE_LINUX_RUNNERS_DIR` | unset | Extra directory (or `:`-separated list) searched by `Install-VISE.sh` and `vise-manage` for Linux/PengVIn runners |

---

## 5. Running Hot-Reloadable Luau Scripts (`scripts/*.luau`)

1. Check that the native bundle includes `<vise-root>/plugins/libvise-luau.so`. If you built it separately, copy `build-linux/plugins/luau/libvise-luau.so` from your build tree into `<vise-root>/plugins/`.
2. Place direct `.luau` files in `<vise-root>/scripts/`. The bundle ships inactive examples under `scripts/examples/`. To try the heartbeat example, run `cp "$runner_dir/scripts/examples/heartbeat.luau" "$runner_dir/scripts/"`. The shipped helper modules live in `scripts/lib/`.
3. Ensure `enable_luau_watch` is enabled in `<vise-root>/vise.ini` (it defaults to `true`, and `scripts_dir` defaults to `scripts`):

```ini
[vise]
enable_luau_watch = true
scripts_dir = scripts
```

When `libvise_core.so` matches the title image and loads `plugins/*.so`, it automatically probes loaded plugins with `dlsym(..., "vise_luau_watch_directory")` and binds `<vise-root>/<scripts_dir>` to `libvise-luau.so`. Confirm it in `vise.log`:

```text
[INFO] loaded plugin 'libvise-luau.so'
[INFO] luau directory watch active: '/opt/vise/scripts'
```

### Hot-Reload & Linux Notes

- **Live edits:** Save changes to any direct regular `.luau` file in `<vise-root>/scripts/` while `xmem` is running. `libvise-luau.so` polls the directory on the host tick and commits changes once two consecutive snapshots (250 ms apart) match.
- **Fault tolerance:** Syntax errors, init errors, and execution/memory budget violations reject the edit and keep the previous working VM running.
- **Linux input API:** `vise.input.is_key_down(vk)` safely returns `false` on Linux without linking X11 or Win32 libraries. Use `vise.on_tick`, `WAIT(ms)`, `vise.log`, `vise.joaat`, `vise.native.call`, and `vise.native.interface_call` identically to Windows.
- **Directory constraints:** `<vise-root>/scripts` must be a regular directory (not a symlink) containing direct regular `.luau` files (64 scripts by default, 256 max, 256 KiB each).

---

## 6. Writing Linux `.so` Plugins

Linux plugins use the exact same VISE ABI 1.7 header (`<vise.h>` / `<vise.hpp>`) as Windows `.asi` plugins:

```cpp
#include <vise.hpp>

static vise_handle_t g_tick{};

static void VISE_CALL on_tick(void*, double)
{
    // Call natives via host->invoke_native(...)
}

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    if (!vise_host_compatible(host))
        return VISE_ERR_ABI_MISMATCH;

    info->size = sizeof(*info);
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = VISE_ABI_MINOR;
    info->name = vise::view("example-linux");
    info->version = vise::view("0.1.0");
    info->author = vise::view("VISE");

    return host->register_tick(host->ctx, &on_tick, nullptr, &g_tick);
}
```

From a source checkout with the SDK headers, compile a position-independent shared object into the runner's plugin directory.

```bash
g++ -std=c++20 -O2 -shared -fPIC -I sdk/include my_plugin.cpp -o "$runner_dir/plugins/my_plugin.so"
```

---

## 7. Troubleshooting

- **`vise.log` stays in `WAITING_FOR_IMAGE`:**
  Check that `profiles/1.0.2.1.json` is present under `<root>/profiles/` and that the runner has mapped `game_scarlett_master.exe` with executable (`r-xp` or `rwxp`) permissions on its code section. `proc_maps_parser` intentionally ignores non-executable `rw-p` staging/heap buffers.
- **Script-thread hook logs `script-thread inline hook skipped`:**
  Verify the runner does not enforce strict SELinux/W^X denial on `mprotect(PROT_READ|PROT_WRITE|PROT_EXEC)` or patch the `0x03DE2550` prologue before VISE attaches. VISE automatically falls back to its worker tick loop when the hook is skipped.
- **Native calls return `unavailable` (`VISE_ERR_UNAVAILABLE`):**
  Native calls must execute on the title's script thread (inside your tick callback when the `0x03DE2550` detour is active). If your runner emulates Xbox TLS without setting `%gs` via `arch_prctl(ARCH_SET_GS)`, test with `VISE_LINUX_SKIP_TLS_CHECK=1`.
- **Plugin crashes or quarantines in `vise.log`:**
  Look for `plugin init faulted:` / `plugin tick faulted:` lines containing the `dladdr`-resolved `module+0xRVA` and faulting `ip=0x...` address (mapped from `SIGSEGV`/`SIGBUS`/`SIGILL`/`SIGFPE`). You can symbolize the RVA with `addr2line -e "$runner_dir/plugins/my_plugin.so" 0x12A0` (substitute the logged module and RVA) or run `bash "$bundle/tools/vise-manage.sh" doctor --target "$runner_dir" --platform linux` to inspect recent log errors.
- **Child processes spawned by wrapper scripts:**
  If you invoke `xmem` through a shell script, apply `LD_PRELOAD` directly on the `exec ./xmem` command rather than exporting it globally so intermediate utilities (`bash`, `python`, etc.) do not load `libvise_core.so`.
