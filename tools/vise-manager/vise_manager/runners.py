"""Runner detection and inspection for VISE runner installs.

Implements Contract 1 from ``ARCHITECTURE.md``. All auto-detection goes through an
injected ``env`` mapping so tests never read (or depend on) the real user profile.
Detection is strictly read-only and never raises on missing or malformed paths.
"""

from __future__ import annotations

import fnmatch
import hashlib
import json
import os
import re
from dataclasses import dataclass
from pathlib import Path, PureWindowsPath
from typing import Any, Mapping

from .models import (
    ACCEPTED_BUNDLE_MANIFEST_SCHEMAS,
    BUNDLE_MANIFEST_SCHEMA,
    InstalledBundle,
    RunnerError,
    RunnerInstall,
)

MANIFEST_FILE_NAME = "vise-bundle.json"
VISE_INI_NAME = "vise.ini"
VISE_LOG_NAME = "vise.log"
CORE_LIBRARY_NAME = "vise_core.dll"
PROXY_ENABLED_NAME = "xinput1_4.dll"
PROXY_DISABLED_NAME = "xinput1_4.dll.off"

# Files that indicate a folder already hosts (part of) a VISE installation.
_VISE_MARKER_FILES: tuple[str, ...] = (
    PROXY_ENABLED_NAME,
    PROXY_DISABLED_NAME,
    CORE_LIBRARY_NAME,
    MANIFEST_FILE_NAME,
    VISE_INI_NAME,
)

# Runner executable patterns (lower-case globs), mirrored from scripts/vise-manage.py.
_RUNNER_EXE_PATTERNS: tuple[str, ...] = (
    "larp*.exe",
    "cointosser*.exe",
    "larpsandwich*.exe",
    "lmb*.exe",
    "larpmorebetter*.exe",
    "cnf*.exe",
    "inevitable*.exe",
    "fidelity-hustler*.exe",
    "cnf-larp*.exe",
    "aura*.exe",
    "scarlett*.exe",
    "thanos*.exe",
    "kittygasm*.exe",
    "dilih*.exe",
    "jaxe*.exe",
    "sousa*.exe",
    "vodka*.exe",
    "gimzzy*.exe",
    "gimmzy*.exe",
    "minixs*.exe",
    "minivi*.exe",
    "darner*.exe",
    "victory*.exe",
    "oceandrive*.exe",
    "revictory*.exe",
    "nvictory*.exe",
    "bandaid.exe",
    "clancy.exe",
    "ctavi.exe",
    "darlinglucia.exe",
    "fatality.exe",
    "flint-vi*.exe",
    "justcity.exe",
    "kestrel-next.exe",
    "kovak.exe",
    "leila.exe",
    "leonida.exe",
    "palmline.exe",
    "pengvin*.exe",
    "port.exe",
    "ravana.exe",
    "revive-runtime.exe",
    "sixmoon.exe",
    "vivid.exe",
    "xcl.exe",
    "whiskey.exe",
    "vice-tay.exe",
    "vesper*.exe",
    "foxhound.exe",
    "ditto.exe",
    "xmem.exe",
    "xmem-win.exe",
    "hustler*.exe",
    "vice.exe",
    "vibox.exe",
    "vibox-*.exe",
    "yotikz.exe",
    "yotikz-*.exe",
    "dagorhir*.exe",
    "off-record.exe",
    "ghostx-engine.exe",
    "shadder-v10-engine.exe",
    "vcrr*.exe",
    "jhx.exe",
    "legend-fac.exe",
    "legend*.exe",
    "larp-viking*.exe",
    "viking-engine.exe",
    "sludgemu.exe",
    "jbox.exe",
    "leonida larp city.exe",
)

# Root GUI shells that sit above bin/, Larp/bin/, runtime/bin/, engine/, or runtime/.
_GUI_WRAPPER_EXE_PATTERNS: tuple[str, ...] = (
    "bandaid.exe",
    "ryuki.exe",
    "dilih-stable.exe",
    "dilih*.exe",
    "gimzzylarp*.exe",
    "gimmzylarp*.exe",
    "goldenhour*.exe",
    "darp.exe",
    "delusion*.exe",
    "classy.exe",
    "kxr.exe",
    "nerr.exe",
    "unvitect.exe",
    "yotikz.exe",
    "cnf - inevitable build.exe",
    "larpslop.exe",
    "vibox.exe",
)

# Names that match the patterns above but are not runnable game runners.
_NON_RUNNER_EXE_PATTERNS: tuple[str, ...] = (
    "*setup*",
    "*install*",
    "unins*",
    "*crash*",
    "*updat*",
    "*launcher*",
    "*helper*",
    "kelvaroq*",
    "coroq*",
    "vc_redist*",
    "build-script-*",
    "game_*",
    "gta6",
    "gtavi",
    "ignition",
    "xsemu",
    "revive",
    "larpgpufixer",
    "shadermaker*",
    "packtool*",
    "dxc",
    "cargo",
    "rustc",
    "*trainer*",
    "probe",
    "larp-pack",
    "sixm-server*",
    "buildengine*",
    "play-series-*",
    "play-ps5-*",
    "quicksilver*",
)

# Subfolders an external runner folder may use for the actual runner directory.
_OBVIOUS_RUNNER_SUBDIRS: tuple[tuple[str, ...], ...] = (
    ("bin",),
    ("Larp", "bin"),
    ("runtime", "bin"),
    ("native",),
    ("amd",),
    ("engine",),
    ("runtime",),
    ("target", "release"),
    ("target", "diag"),
)

_LAUNCH_CMD_NAMES: tuple[str, ...] = ("play.cmd", "start.cmd")
_SECONDARY_CMD_NAMES: tuple[str, ...] = (
    "jaxe launcher.cmd",
    "launcher.cmd",
    "series-x.cmd",
    "series-s.cmd",
)
_SECONDARY_PS1_NAMES: tuple[str, ...] = ("play.ps1", "start.ps1")
_GAME_DIR_FILES: tuple[str, ...] = ("game-dir.txt", "game-folder.txt", "play.txt")
_CURATED_GUI_EXES: tuple[str, ...] = (
    "larpslop.exe",
    "larp-launcher.exe",
    "vespera-launcher.exe",
    "funk-launcher.exe",
    "jhxlauncher.exe",
    "off-record-launcher.exe",
    "sas-launcher.exe",
    "ghostx-launcher.exe",
    "triple-j launcher.exe",
    "jaxe launcher.exe",
    "yotikz-launcher.exe",
    "yotikz.exe",
    "jbox-launcher.exe",
    "vikit-launcher.exe",
    "dilih-stable.exe",
    "gimzzylarp.exe",
    "gimmzylarp.exe",
    "goldenhour.exe",
    "darp.exe",
    "delusion.exe",
    "classy.exe",
    "kxr.exe",
    "nerr.exe",
    "ryuki.exe",
    "bandaid.exe",
    "unvitect.exe",
    "cnf - inevitable build.exe",
    "leonida larp city.exe",
)
_CLI_RUN_EXES: frozenset[str] = frozenset({"larp.exe", "off-record.exe", "vcrr.exe"})
_NESTED_HOST_DIR_NAMES: frozenset[str] = frozenset({"bin", "engine", "runtime", "native", "amd"})

_NATIVE_MODE_DLLS: tuple[str, ...] = ("hustler_game.dll", "darner_native.dll", "render.pack")
_NATIVE_MODE_LAUNCHERS: tuple[str, ...] = ("PLAY.cmd", "START.cmd", "MAKE.cmd")
_KELVAROQ_HOOK_NAME = "vise_kelvaroq_hook.dll"
_COROQ_MARKER_DLLS: tuple[str, ...] = ("coroq_simd.dll",)

_SLUG_RE = re.compile(r"[^a-z0-9._-]+")


# ---------------------------------------------------------------------------
# Small filesystem helpers
# ---------------------------------------------------------------------------


def _env_value(env: Mapping[str, str], key: str) -> str | None:
    """Return a trimmed, non-empty string value from ``env`` or ``None``."""
    value = env.get(key)
    if not isinstance(value, str):
        # Tolerate plain mappings with differently-cased env keys.
        for env_key, env_value in env.items():
            if isinstance(env_key, str) and env_key.upper() == key.upper() and isinstance(env_value, str):
                value = env_value
                break
    if not isinstance(value, str):
        return None
    value = value.strip()
    return value or None


def _is_reparse_point(path: Path) -> bool:
    """Return True when ``path`` is a symlink or Windows junction."""
    try:
        if path.is_symlink():
            return True
        is_junction = getattr(os.path, "isjunction", None)
        return bool(is_junction and is_junction(path))
    except OSError:
        return True


def _safe_dir(path: Path) -> bool:
    """Return True when ``path`` is a real directory (not a reparse point)."""
    try:
        return path.is_dir() and not _is_reparse_point(path)
    except OSError:
        return False


def _iter_files(directory: Path) -> list[Path]:
    """Return regular files directly inside ``directory``, sorted deterministically."""
    try:
        entries = [entry for entry in directory.iterdir() if entry.is_file()]
    except OSError:
        return []
    return sorted(entries, key=lambda entry: (entry.name.lower(), entry.name))


def _count_files(directory: Path, suffix: str) -> int:
    """Count files in ``directory`` whose name ends with ``suffix`` (case-insensitive)."""
    suffix_lower = suffix.lower()
    count = 0
    for entry in _iter_files(directory):
        if entry.name.lower().endswith(suffix_lower):
            count += 1
    return count


def _walk_relative_files(directory: Path) -> list[str]:
    """Return relative POSIX paths for every regular file under ``directory``."""
    files: list[str] = []
    if not _safe_dir(directory):
        return files
    for current, dir_names, file_names in os.walk(directory):
        dir_names[:] = sorted(
            (name for name in dir_names if not (Path(current) / name).is_symlink()),
            key=str.lower,
        )
        for file_name in sorted(file_names, key=str.lower):
            full = Path(current) / file_name
            try:
                if not full.is_file():
                    continue
            except OSError:
                continue
            files.append(full.relative_to(directory).as_posix())
    return files


# ---------------------------------------------------------------------------
# Runner executable / directory recognition
# ---------------------------------------------------------------------------


def _is_non_runner_exe(name: str) -> bool:
    """Return True for setup/launcher/updater names that are never the runner."""
    stem = Path(name).stem.lower()
    if "victory-bogdy-launcher" in stem:
        return True
    return any(fnmatch.fnmatchcase(stem, pattern) for pattern in _NON_RUNNER_EXE_PATTERNS)


def _matches_known_runner_pattern(name: str) -> bool:
    """Return True when ``name`` matches a runtime host glob and is not excluded."""
    if _is_non_runner_exe(name):
        return False
    low = Path(name).name.lower()
    return any(fnmatch.fnmatchcase(low, pattern) for pattern in _RUNNER_EXE_PATTERNS)


def _is_gui_wrapper_exe(name: str) -> bool:
    """Return True for a root GUI shell that is not the DLL host."""
    low = Path(name).name.lower()
    return any(fnmatch.fnmatchcase(low, pattern) for pattern in _GUI_WRAPPER_EXE_PATTERNS)


def _manifest_has_entry_hook(directory: Path) -> bool:
    """Return True when ``vise-bundle.json`` declares a script-hook ``entry_hook``."""
    manifest_path = directory / MANIFEST_FILE_NAME
    try:
        if not manifest_path.is_file() or _is_reparse_point(manifest_path):
            return False
        data = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError, UnicodeError, RecursionError):
        return False
    if not isinstance(data, dict):
        return False
    hook = data.get("entry_hook")
    return isinstance(hook, str) and bool(hook.strip())


def _dir_script_hook_host(directory: Path) -> str | None:
    """Inspect one directory (non-recursive) for Coroq or Kelvaroq script-hook markers."""
    if not _safe_dir(directory):
        return None
    for entry in _iter_files(directory):
        low = entry.name.lower()
        if low in _COROQ_MARKER_DLLS:
            return "Coroq"
        if entry.suffix.lower() == ".exe":
            stem = entry.stem.lower()
            if fnmatch.fnmatchcase(stem, "coroq*"):
                return "Coroq"
            if fnmatch.fnmatchcase(stem, "kelvaroq*"):
                return "Kelvaroq"
    try:
        if (directory / _KELVAROQ_HOOK_NAME).is_file() or _manifest_has_entry_hook(directory):
            return "Kelvaroq / Coroq"
        name_low = directory.name.lower()
        if name_low == "coroq" and (
            (directory / "mods").is_dir()
            or (directory / "settings").is_dir()
            or (directory / "settings").is_file()
        ):
            return "Coroq"
        if name_low in ("mods", "settings") and directory.parent.name.lower() == "coroq":
            return "Coroq"
    except OSError:
        return None
    return None


def detect_script_hook_host(path: str | Path) -> str | None:
    """Identify a non-proxy script-hook host (Coroq / Kelvaroq) from a file or folder.

    Returns ``"Coroq"`` for Coroq installs (``Coroq.exe``, ``coroq-cli.exe``,
    ``coroq-desktop.exe``, ``coroq_simd.dll``) or Coroq user-data folders
    (``%LOCALAPPDATA%\\Coroq``, ``%APPDATA%\\Coroq``), ``"Kelvaroq"`` for
    Kelvaroq installs, ``"Kelvaroq / Coroq"`` for an extracted
    ``vise_kelvaroq_hook.dll`` bundle folder, or ``None`` for standard
    ``xinput1_4.dll`` proxy runners.
    """
    try:
        target = Path(path)
    except (TypeError, ValueError):
        return None
    try:
        if target.is_file():
            low = target.name.lower()
            if low in _COROQ_MARKER_DLLS:
                return "Coroq"
            if target.suffix.lower() == ".exe":
                stem = target.stem.lower()
                if fnmatch.fnmatchcase(stem, "coroq*"):
                    return "Coroq"
                if fnmatch.fnmatchcase(stem, "kelvaroq*"):
                    return "Kelvaroq"
            parent_host = _dir_script_hook_host(target.parent)
            if parent_host is not None:
                return parent_host
            if low == _KELVAROQ_HOOK_NAME:
                return "Kelvaroq / Coroq"
            return None
    except OSError:
        return None

    host = _dir_script_hook_host(target)
    if host is not None:
        return host
    for parts in _OBVIOUS_RUNNER_SUBDIRS:
        sub_host = _dir_script_hook_host(target.joinpath(*parts))
        if sub_host is not None:
            return sub_host
    return None


def script_hook_guidance(host: str) -> str:
    """Return user-facing hook-mode guidance for non-proxy script-hook hosts."""
    if host == "Coroq":
        return (
            "Coroq ignores xinput1_4.dll proxy DLLs and loads VISE as a script hook "
            "via coroq_on_title_mapped. Extract VISE-Kelvaroq-<version>-windows-x64.zip "
            "to its own dedicated folder (do not drop xinput1_4.dll into the Coroq folder) "
            "and add vise_kelvaroq_hook.dll from Coroq's Mods tab (Add a mod...)."
        )
    if host == "Kelvaroq":
        return (
            "Kelvaroq ignores xinput1_4.dll proxy DLLs and loads VISE as a script hook "
            "via kelvaroq_on_title_mapped. Extract VISE-Kelvaroq-<version>-windows-x64.zip "
            "to its own dedicated folder and add vise_kelvaroq_hook.dll from Kelvaroq's "
            "Mods tab (Add a script hook.)."
        )
    return (
        "This folder contains a Kelvaroq / Coroq script-hook bundle "
        "(vise_kelvaroq_hook.dll), not a Windows xinput1_4.dll proxy runner. "
        "Load vise_kelvaroq_hook.dll from Coroq's Mods tab (Add a mod...) or "
        "Kelvaroq's Mods tab (Add a script hook.) instead of installing xinput1_4.dll here."
    )


def find_runner_exe(runner_dir: Path) -> Path | None:
    """Best-effort lookup of the runner executable directly inside ``runner_dir``.

    Known runner executable names win over a single unknown ``.exe`` fallback.
    Installer/setup/launcher names and script-hook hosts (Kelvaroq/Coroq) are
    ignored. Returns ``None`` when nothing plausible is found or the folder does
    not exist.
    """
    directory = Path(runner_dir)
    if not directory.is_dir() or _dir_script_hook_host(directory) is not None:
        return None
    files = [entry for entry in _iter_files(directory) if entry.suffix.lower() == ".exe"]
    if not files:
        return None
    eligible = [entry for entry in files if not _is_non_runner_exe(entry.name)]
    for pattern in _RUNNER_EXE_PATTERNS:
        for entry in eligible:
            if fnmatch.fnmatchcase(entry.name.lower(), pattern):
                return entry
    if len(eligible) == 1:
        return eligible[0]
    return None


def _has_raw_game_files(directory: Path) -> bool:
    """Return True when ``directory`` looks like the raw GTA VI game data root."""
    try:
        if (directory / "game_scarlett_master.exe").is_file():
            return True
        return any(entry.is_file() and entry.suffix.lower() == ".rpf" for entry in directory.iterdir())
    except OSError:
        return False


def is_native_mode_dir(directory: Path) -> bool:
    """Return True when ``directory`` contains native-build runtime markers."""
    try:
        if any((directory / name).is_file() for name in _NATIVE_MODE_DLLS):
            return True
        if directory.name.lower() == "bin" and not _has_raw_game_files(directory.parent):
            if any((directory.parent / name).is_file() for name in _NATIVE_MODE_LAUNCHERS):
                return True
        return False
    except OSError:
        return False


def _named_file(folder: Path, filename: str) -> Path | None:
    """Return a direct child of ``folder`` whose name matches ``filename`` case-insensitively."""
    if not _safe_dir(folder):
        return None
    want = filename.lower()
    for entry in _iter_files(folder):
        if entry.name.lower() != want:
            continue
        try:
            if entry.is_file() and not _is_reparse_point(entry):
                return entry.resolve()
        except OSError:
            continue
    return None


def _wants_parent_launch_search(directory: Path) -> bool:
    """Return True when boot files live in the package root above a nested runtime host."""
    name = directory.name.lower()
    if name in _NESTED_HOST_DIR_NAMES or is_native_mode_dir(directory) or is_dilih_sidecar_dir(directory):
        return not _has_raw_game_files(directory.parent)
    return False


def _launch_search_dirs(directory: Path) -> list[Path]:
    """Package folders to search for boot scripts, parent-first for nested hosts."""
    directory = Path(directory)
    parent = directory.parent
    extra: list[Path] = []
    if _wants_parent_launch_search(directory):
        extra.append(parent)
        parent_name = parent.name.lower()
        if directory.name.lower() == "bin" and parent_name in ("runtime", "larp"):
            extra.append(parent.parent)
        if is_dilih_sidecar_dir(directory):
            extra.append(parent.parent)
    native_bin = is_native_mode_dir(directory) and directory.name.lower() == "bin"
    ordered = (extra + [directory]) if native_bin else ([directory] + extra)
    return _dedupe_dirs(ordered)


def _game_dir_search_dirs(directory: Path) -> list[Path]:
    """Folders that may hold ``game-dir.txt``, ``game-folder.txt``, or ``play.txt``."""
    directory = Path(directory)
    folders = [directory, directory.parent]
    name = directory.name.lower()
    parent_name = directory.parent.name.lower()
    if (name == "bin" and parent_name in ("larp", "runtime")) or (name == "vise" and parent_name == "bin"):
        folders.append(directory.parent.parent)
    return _dedupe_dirs(folders)


def find_launcher_script(runner_dir: Path) -> Path | None:
    """Return ``PLAY.cmd`` or ``START.cmd`` for any runner directory (Bogdy, Native, etc.).

    Matching is case-insensitive (``play.cmd`` / ``Play.cmd``). Only those two
    filenames are accepted. Nested hosts also look at the package root above
    ``bin/``, ``Larp/bin/``, ``runtime/bin/``, and ``bin/vise/``.
    """
    directory = Path(runner_dir)
    if not directory.is_dir():
        return None
    for folder in _launch_search_dirs(directory):
        for name in _LAUNCH_CMD_NAMES:
            found = _named_file(folder, name)
            if found is not None:
                return found
    return None


def find_native_launcher(runner_dir: Path) -> Path | None:
    """Return ``PLAY.cmd`` or ``START.cmd`` for a native-mode runner directory."""
    directory = Path(runner_dir)
    if not is_native_mode_dir(directory):
        return None
    return find_launcher_script(directory)


def read_game_dir_txt(runner_dir: Path) -> Path | None:
    """Read a game-directory pointer from the runner folder or its package root.

    Checks ``game-dir.txt``, then ``game-folder.txt``, then ``play.txt``.
    """
    directory = Path(runner_dir)
    folders = _game_dir_search_dirs(directory)
    for filename in _GAME_DIR_FILES:
        for folder in folders:
            candidate = _named_file(folder, filename)
            if candidate is None:
                continue
            try:
                first = candidate.read_text(encoding="utf-8-sig").splitlines()
            except (OSError, UnicodeError):
                continue
            if not first:
                continue
            raw = first[0].strip().strip('"').strip()
            if raw and "\x00" not in raw:
                return Path(raw)
    return None


def _has_vise_markers(directory: Path) -> bool:
    """Return True when ``directory`` contains any core VISE installation file."""
    for name in _VISE_MARKER_FILES:
        try:
            if (directory / name).is_file():
                return True
        except OSError:
            continue
    return False


def _dedupe_dirs(folders: list[Path]) -> list[Path]:
    """Drop missing, unsafe, and duplicate directories, preserving order."""
    unique: list[Path] = []
    seen: set[str] = set()
    for folder in folders:
        if not _safe_dir(folder):
            continue
        try:
            key = os.path.normcase(str(folder.resolve()))
        except OSError:
            continue
        if key in seen:
            continue
        seen.add(key)
        unique.append(folder)
    return unique


def is_dilih_package_root(root: Path) -> bool:
    """Return True when ``root`` contains the DILIH stable GUI (``dilih-stable.exe``)."""
    for entry in _iter_files(root):
        if entry.name.lower() == "dilih-stable.exe":
            return True
    return False


def _dilih_sidecar_initialized(directory: Path) -> bool:
    """Return True when ``bin\\vise`` already holds a VISE sidecar layout."""
    if not _safe_dir(directory):
        return False
    if _has_vise_markers(directory):
        return True
    for name in ("plugins", "scripts"):
        try:
            if (directory / name).is_dir():
                return True
        except OSError:
            continue
    return False


def is_dilih_sidecar_dir(directory: Path) -> bool:
    """Return True for an initialized-or-not DILIH ``bin\\vise`` sidecar folder.

    ``directory`` is the ``vise`` folder, its parent is ``bin`` (with a runner exe),
    and the package root above ``bin`` contains ``dilih*.exe``.
    """
    if directory.name.lower() != "vise":
        return False
    bin_dir = directory.parent
    if bin_dir.name.lower() != "bin" or find_runner_exe(bin_dir) is None:
        return False
    package = bin_dir.parent
    for entry in _iter_files(package):
        if entry.suffix.lower() == ".exe" and fnmatch.fnmatchcase(entry.name.lower(), "dilih*.exe"):
            return True
    return False


def _looks_like_runner_dir(directory: Path) -> bool:
    """Return True when ``directory`` looks like a VISE-capable runner folder."""
    if not _safe_dir(directory) or _dir_script_hook_host(directory) is not None:
        return False
    return (
        find_runner_exe(directory) is not None
        or _has_vise_markers(directory)
        or is_native_mode_dir(directory)
        or is_dilih_sidecar_dir(directory)
    )


def _find_nested_runtime_dir(root: Path) -> Path | None:
    """Return the runtime host under a GUI package root, if one exists.

    For DILIH >= 1.4 an initialized ``bin\\vise`` sidecar wins over ``bin`` itself.
    """
    if not _safe_dir(root):
        return None
    for parts in _OBVIOUS_RUNNER_SUBDIRS:
        sub = root.joinpath(*parts)
        if not _safe_dir(sub) or _dir_script_hook_host(sub) is not None:
            continue
        if (
            find_runner_exe(sub) is None
            and not is_native_mode_dir(sub)
            and not _has_vise_markers(sub)
        ):
            continue
        if sub.name.lower() == "bin" and is_dilih_package_root(root):
            sidecar = sub / "vise"
            if _safe_dir(sidecar) and _dilih_sidecar_initialized(sidecar):
                return sidecar
        return sub
    return None


def _outer_shadowed_by_nested(directory: Path) -> bool:
    """Return True when ``directory`` is only a GUI shell above a real runtime host."""
    nested = _find_nested_runtime_dir(directory)
    if nested is None or _has_vise_markers(directory):
        return False
    exe = find_runner_exe(directory)
    if exe is None or _is_gui_wrapper_exe(exe.name) or not _matches_known_runner_pattern(exe.name):
        return True
    return False


def _has_victory_exe(directory: Path) -> bool:
    """Return True when ``directory`` contains a non-launcher ``*victory*.exe``."""
    for entry in _iter_files(directory):
        low = entry.name.lower()
        if low.endswith(".exe") and "victory" in low and not _is_non_runner_exe(entry.name):
            return True
    return False


def _has_vodka_exe(directory: Path) -> bool:
    """Return True when ``directory`` contains a runnable ``vodka*.exe``."""
    for entry in _iter_files(directory):
        low = entry.name.lower()
        if low.endswith(".exe") and fnmatch.fnmatchcase(low, "vodka*.exe") and not _is_non_runner_exe(entry.name):
            return True
    return False


# ---------------------------------------------------------------------------
# Manifest inspection
# ---------------------------------------------------------------------------


def _manifest_str(data: Mapping[str, Any], key: str) -> str | None:
    value = data.get(key)
    if isinstance(value, str):
        value = value.strip()
        if value:
            return value
    return None


def inspect_install(runner_dir: Path) -> InstalledBundle:
    """Inspect a runner directory and return its installed VISE bundle state.

    Reads ``vise-bundle.json`` (schema ``vise.bundle_manifest.v1``) and counts
    plugins/scripts in the active and ``.disabled`` folders. A missing or invalid
    manifest sets ``error`` and leaves the manifest-derived fields ``None``; this
    function never raises.
    """
    directory = Path(runner_dir)
    bundle = InstalledBundle(
        enabled=(directory / PROXY_ENABLED_NAME).is_file(),
        has_ini=(directory / VISE_INI_NAME).is_file(),
        has_log=(directory / VISE_LOG_NAME).is_file(),
        plugin_count=_count_files(directory / "plugins", ".asi"),
        disabled_plugin_count=_count_files(directory / "plugins" / ".disabled", ".asi"),
        script_count=_count_files(directory / "scripts", ".luau"),
        disabled_script_count=_count_files(directory / "scripts" / ".disabled", ".luau"),
    )

    manifest_path = directory / MANIFEST_FILE_NAME
    try:
        if not manifest_path.is_file():
            bundle.error = f"{MANIFEST_FILE_NAME} not found"
            return bundle
        text = manifest_path.read_text(encoding="utf-8-sig")
    except OSError as exc:
        bundle.error = f"cannot read {MANIFEST_FILE_NAME}: {exc}"
        return bundle
    except UnicodeError as exc:
        bundle.error = f"invalid {MANIFEST_FILE_NAME}: {exc}"
        return bundle

    try:
        data = json.loads(text)
    except (ValueError, RecursionError) as exc:
        bundle.error = f"invalid {MANIFEST_FILE_NAME}: {exc}"
        return bundle
    if not isinstance(data, dict):
        bundle.error = f"invalid {MANIFEST_FILE_NAME}: expected a JSON object"
        return bundle
    schema = data.get("schema")
    if schema not in ACCEPTED_BUNDLE_MANIFEST_SCHEMAS:
        bundle.error = f"unsupported {MANIFEST_FILE_NAME} schema: {schema!r}"
        return bundle

    bundle.manifest = dict(data)
    bundle.version = _manifest_str(data, "version")
    bundle.abi = _manifest_str(data, "abi")
    bundle.target_build = _manifest_str(data, "target_build")
    bundle.platform = _manifest_str(data, "platform")
    return bundle


# ---------------------------------------------------------------------------
# Auto-detection
# ---------------------------------------------------------------------------


def _is_safe_version_token(name: str) -> bool:
    """Mirror the installer's version-folder token validation."""
    if not name or name in (".", "..") or name.startswith("."):
        return False
    if name != name.strip():
        return False
    if any(ch in name for ch in ("/", "\\", ":", "\x00")):
        return False
    return not any(ord(ch) < 32 or ord(ch) == 127 for ch in name)


def _slug_token(value: str) -> str:
    token = _SLUG_RE.sub("-", value.strip().lower()).strip("-._")
    return token or "unknown"


def _read_bogdy_selected(launcher_root: Path) -> str | None:
    """Read ``config.json -> selected`` for the VIctory-Bogdy launcher."""
    config_path = launcher_root / "config.json"
    try:
        if not config_path.is_file() or _is_reparse_point(config_path):
            return None
        data = json.loads(config_path.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError, UnicodeError, RecursionError):
        return None
    if not isinstance(data, dict):
        return None
    selected = data.get("selected")
    if not isinstance(selected, str):
        return None
    name = selected.strip()
    return name if _is_safe_version_token(name) else None


def _detect_bogdy(env: Mapping[str, str]) -> list[RunnerInstall]:
    """Detect installs under ``%LOCALAPPDATA%/VIctoryBogdy/launcher/versions/*``."""
    local = _env_value(env, "LOCALAPPDATA")
    if not local:
        return []
    launcher_root = Path(local) / "VIctoryBogdy" / "launcher"
    if not _safe_dir(launcher_root):
        return []
    versions = launcher_root / "versions"
    if not _safe_dir(versions):
        return []
    try:
        children = sorted(
            (child for child in versions.iterdir() if child.is_dir()),
            key=lambda child: (child.name.lower(), child.name),
        )
    except OSError:
        return []

    selected = _read_bogdy_selected(launcher_root)
    ordered: list[Path] = []
    if selected:
        selected_lower = selected.lower()
        ordered.extend(child for child in children if child.name.lower() == selected_lower)
        ordered.extend(child for child in children if child.name.lower() != selected_lower)
    else:
        ordered = children

    config_path = launcher_root / "config.json"
    installs: list[RunnerInstall] = []
    seen_ids: set[str] = set()
    for child in ordered:
        if not _looks_like_runner_dir(child):
            continue
        version = child.name
        base_id = f"bogdy-{_slug_token(version)}"
        install_id = base_id
        counter = 2
        while install_id in seen_ids:
            install_id = f"{base_id}-{counter}"
            counter += 1
        seen_ids.add(install_id)
        is_selected = bool(selected and version.lower() == selected.lower())
        label = f"VIctory/Bogdy {version}"
        if is_selected:
            label += " (selected)"
        installs.append(
            RunnerInstall(
                id=install_id,
                launcher="Bogdy",
                label=label,
                runner_dir=child.resolve(),
                launcher_dir=launcher_root.resolve(),
                runner_exe=find_runner_exe(child),
                detected_by="bogdy-versions",
                source_path=config_path if config_path.is_file() else versions,
                is_custom=False,
            )
        )
    return installs


def _is_absolute_path_text(raw: str) -> bool:
    """Return True for an absolute host path or an absolute Windows drive path."""
    try:
        if Path(raw).is_absolute():
            return True
    except OSError:
        pass
    try:
        pure = PureWindowsPath(raw)
        return bool(pure.drive) and bool(pure.root)
    except Exception:
        return False


def _first_path_string(mapping: Mapping[str, Any], keys: tuple[str, ...]) -> str | None:
    """Return the first non-empty string stored under ``keys``."""
    for key in keys:
        raw = mapping.get(key)
        if isinstance(raw, str) and raw.strip():
            return raw.strip()
    return None


_VODKA_PATH_KEYS: tuple[str, ...] = (
    "larpExe",
    "larp_exe",
    "vodkaExe",
    "vodka_exe",
    "exePath",
    "exe_path",
)


def _read_vodka_exe(config_path: Path) -> Path | None:
    """Read the runtime exe from a VODKA or vodka-rdna ``launcher-config.json``."""
    try:
        if not config_path.is_file() or _is_reparse_point(config_path):
            return None
        data = json.loads(config_path.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError, UnicodeError, RecursionError):
        return None
    if not isinstance(data, dict):
        return None
    raw: str | None = None
    paths = data.get("paths")
    if isinstance(paths, dict):
        raw = _first_path_string(paths, _VODKA_PATH_KEYS)
    if raw is None:
        raw = _first_path_string(data, _VODKA_PATH_KEYS)
    if not isinstance(raw, str):
        return None
    raw = raw.strip()
    if not raw or "\x00" in raw or not _is_absolute_path_text(raw):
        return None
    exe = Path(raw)
    if exe.suffix.lower() != ".exe" or _is_non_runner_exe(exe.name):
        return None
    return exe


def _appdata_children(base: Path) -> list[Path]:
    """Return direct child directories of ``base`` (sorted) or an empty list."""
    try:
        if not _safe_dir(base):
            return []
        return sorted(
            (child for child in base.iterdir() if child.is_dir()),
            key=lambda child: (child.name.lower(), child.name),
        )
    except OSError:
        return []


def _vodka_layout_roots(env: Mapping[str, str]) -> list[Path]:
    """Plausible VODKA folders (``*vodka*``) under LOCALAPPDATA/APPDATA and Programs."""
    roots: list[Path] = []
    seen: set[str] = set()
    for key in ("LOCALAPPDATA", "APPDATA"):
        base = _env_value(env, key)
        if not base:
            continue
        base_path = Path(base)
        for container in (base_path, base_path / "Programs"):
            for child in _appdata_children(container):
                if "vodka" not in child.name.lower():
                    continue
                resolved_key = os.path.normcase(str(child.resolve()))
                if resolved_key in seen:
                    continue
                seen.add(resolved_key)
                roots.append(child)
    return roots


def _candidate_vodka_dirs(root: Path) -> list[Path]:
    """Candidate runner folders inside one VODKA root, in priority order."""
    candidates: list[Path] = []
    for parts in ((), *(_OBVIOUS_RUNNER_SUBDIRS)):
        candidate = root.joinpath(*parts)
        if _safe_dir(candidate):
            candidates.append(candidate)
    return candidates


def _detect_vodka(env: Mapping[str, str]) -> list[RunnerInstall]:
    """Detect VODKA installs from its launcher config and ``*vodka*`` folders."""
    roaming = _env_value(env, "APPDATA")
    local = _env_value(env, "LOCALAPPDATA")
    configs: list[Path] = []
    if roaming:
        configs.append(Path(roaming) / "app.skuza.vodka" / "launcher-config.json")
        configs.append(Path(roaming) / "app.vglalala.vodka-rdna" / "launcher-config.json")
    if local:
        configs.extend(
            Path(local) / name / "launcher-config.json"
            for name in ("VODKA", "app.skuza.vodka", "app.vglalala.vodka-rdna")
        )
    candidates: list[tuple[Path, Path | None]] = []  # (runner_dir, source_path)
    seen_dirs: set[str] = set()

    for config_path in configs:
        exe = _read_vodka_exe(config_path)
        if exe is not None and _safe_dir(exe.parent):
            parent = exe.parent
            exe_exists = exe.is_file()
            runner_exe = find_runner_exe(parent)
            if exe_exists or runner_exe is not None or _has_vise_markers(parent) or _has_vodka_exe(parent):
                key = os.path.normcase(str(parent.resolve()))
                if key not in seen_dirs:
                    seen_dirs.add(key)
                    candidates.append((parent.resolve(), config_path))

    # Also honor sibling ``vodka*.exe``-style layouts (e.g. %LOCALAPPDATA%\Programs\VODKA Launcher).
    for root in _vodka_layout_roots(env):
        for candidate in _candidate_vodka_dirs(root):
            if not (_has_vodka_exe(candidate) or _has_vise_markers(candidate)):
                continue
            key = os.path.normcase(str(candidate.resolve()))
            if key in seen_dirs:
                break
            seen_dirs.add(key)
            candidates.append((candidate.resolve(), root.resolve()))
            break

    installs: list[RunnerInstall] = []
    single = len(candidates) == 1
    for index, (runner_dir, source_path) in enumerate(candidates):
        if index == 0:
            install_id = "vodka"
        else:
            digest = hashlib.sha1(str(runner_dir).encode("utf-8")).hexdigest()[:8]
            install_id = f"vodka-{digest}"
        origin = f"{source_path} {runner_dir}".lower()
        brand = "VODKA-RDNA" if "vodka-rdna" in origin else "VODKA"
        label = brand if single else f"{brand} ({runner_dir.name})"
        installs.append(
            RunnerInstall(
                id=install_id,
                launcher=brand,
                label=label,
                runner_dir=runner_dir,
                launcher_dir=runner_dir,
                runner_exe=find_runner_exe(runner_dir),
                detected_by="vodka-config",
                source_path=source_path,
                is_custom=False,
            )
        )
    return installs


def _is_revictory_root_name(name: str) -> bool:
    """Return True for plausible ReVictory/VIctory folder names (not Bogdy or the trainer)."""
    low = name.lower()
    if "bogdy" in low or "trainer" in low:
        return False
    return low.startswith("revictory") or low.startswith("victory")


def _revictory_brand(root: Path) -> str:
    """Return ``Rodrion`` when the VIctory tree is a Rodrion install."""
    if "rodrion" in root.name.lower():
        return "Rodrion"
    for directory in _iter_scan_dirs(root, max_depth=2, max_dirs=40):
        try:
            if (directory / "victory.toml").is_file():
                return "Rodrion"
        except OSError:
            continue
    return "ReVictory"


def _revictory_roots(env: Mapping[str, str]) -> list[Path]:
    """Plausible ReVictory/VIctory roots under LOCALAPPDATA/APPDATA (and Programs)."""
    roots: list[Path] = []
    seen: set[str] = set()
    for key in ("LOCALAPPDATA", "APPDATA"):
        base = _env_value(env, key)
        if not base:
            continue
        base_path = Path(base)
        for container in (base_path, base_path / "Programs"):
            for child in _appdata_children(container):
                if not _is_revictory_root_name(child.name):
                    continue
                resolved_key = os.path.normcase(str(child.resolve()))
                if resolved_key in seen:
                    continue
                seen.add(resolved_key)
                roots.append(child)
    return roots


def _iter_scan_dirs(root: Path, *, max_depth: int = 3, max_dirs: int = 200) -> list[Path]:
    """Breadth-first, deterministic directory scan that never follows reparse points."""
    found: list[Path] = []
    queue: list[tuple[Path, int]] = [(root, 0)]
    while queue and len(found) < max_dirs:
        directory, depth = queue.pop(0)
        if not _safe_dir(directory):
            continue
        found.append(directory)
        if depth >= max_depth:
            continue
        try:
            children = sorted(
                (child for child in directory.iterdir() if child.is_dir()),
                key=lambda child: (child.name.lower(), child.name),
            )
        except OSError:
            continue
        for child in children:
            if child.name.startswith("."):
                continue
            if child.name.lower() in ("node_modules", "__pycache__"):
                continue
            queue.append((child, depth + 1))
    return found


def _detect_revictory(env: Mapping[str, str]) -> list[RunnerInstall]:
    """Scan plausible ReVictory/VIctory appdata roots for runner directories."""
    installs: list[RunnerInstall] = []
    seen_ids: set[str] = set()
    seen_dirs: set[str] = set()
    matched: list[tuple[Path, Path]] = []  # (runner_dir, root)

    for root in _revictory_roots(env):
        vise_dirs: list[Path] = []
        exe_dirs: list[Path] = []
        for directory in _iter_scan_dirs(root):
            if _outer_shadowed_by_nested(directory):
                continue
            has_markers = _has_vise_markers(directory)
            has_exe = _has_victory_exe(directory)
            if has_markers:
                vise_dirs.append(directory)
            elif has_exe:
                exe_dirs.append(directory)
        chosen = vise_dirs if vise_dirs else exe_dirs
        for directory in chosen:
            key = os.path.normcase(str(directory.resolve()))
            if key in seen_dirs:
                continue
            seen_dirs.add(key)
            matched.append((directory.resolve(), root.resolve()))

    single = len(matched) == 1
    for directory, root in matched:
        if "revictory" not in seen_ids:
            install_id = "revictory"
        else:
            digest = hashlib.sha1(str(directory).encode("utf-8")).hexdigest()[:8]
            install_id = f"revictory-{digest}"
        seen_ids.add(install_id)
        brand = _revictory_brand(root)
        label = brand if single else f"{brand} ({directory.name})"
        installs.append(
            RunnerInstall(
                id=install_id,
                launcher=brand,
                label=label,
                runner_dir=directory,
                launcher_dir=root,
                runner_exe=find_runner_exe(directory),
                detected_by="revictory",
                source_path=root,
                is_custom=False,
            )
        )
    return installs


def _add_install(installs: list[RunnerInstall], seen: set[str], install: RunnerInstall) -> None:
    """Append ``install`` unless its resolved runner directory was already seen."""
    try:
        resolved = install.runner_dir.resolve()
    except OSError:
        resolved = install.runner_dir
    key = os.path.normcase(str(resolved))
    if key in seen:
        return
    seen.add(key)
    install.runner_dir = resolved
    installs.append(install)


def _detect_other_runners(env: Mapping[str, str]) -> list[RunnerInstall]:
    """Detect Windows proxy targets under launcher and runner folders."""
    # More-specific prefixes must precede the shorter ones they would shadow
    # (``larpslop`` before ``larp``, ``darner`` before ``darp``).
    known_launchers = {
        "americaslauncher": "AmericasLauncher",
        "ignition": "Ignition",
        "xsemu": "XSEmu",
        "vilauncher": "VILauncher",
        "vicelauncher": "ViceLauncher",
        "larplauncher": "LarpLauncher",
        "larp-launcher": "LarpLauncher",
        "darner": "Darner",
        "larpsandwich": "LarpSandwich",
        "larpslop": "LARPSLOP",
        "larp-lite": "Larp-Lite",
        "larp-zer0": "Larp-Zer0",
        "larp-winner": "Larp-Winner",
        "larp-frontier": "Larp-Frontier",
        "larp-battlemage": "Larp-Battlemage",
        "larp-dilih": "DILIH",
        "fidelity-hustler": "Fidelity-Hustler",
        "fidelity": "Fidelity",
        "hustler": "Hustler",
        "cointosser": "Hustler",
        "lmb": "LMB",
        "larpmorebetter": "LMB",
        "cnf-kittygasm": "KittyGasm",
        "cnf": "CNF",
        "inevitable": "Inevitable",
        "kittygasm": "KittyGasm",
        "pengvin": "PengVIn",
        "vibox": "VIBox",
        "bandaid": "Bandaid",
        "jaxe": "Jaxe",
        "rodrion": "Rodrion",
        "ryuki": "Ryuki",
        "jordsplayset": "Jord's Playset",
        "delusion": "Delusion",
        "sludgemu": "sludgemu",
        "vespera": "Vespera",
        "vcrr": "VCRR",
        "jhx": "JHX",
        "dilih": "DILIH",
        "gimzzy": "GimzzyLarp",
        "gimmzy": "GimzzyLarp",
        "goldenhour": "Golden Hour",
        "golden-hour": "Golden Hour",
        "jbox": "J-Box",
        "j-box": "J-Box",
        "darp": "Darp",
        "legend": "Legend",
        "funk": "FUNK",
        "leonida": "Leonida",
        "yotikz": "Yotikz",
        "dagorhir": "Dagorhir",
        "sas": "SAS",
        "kxr": "KXR",
        "nerr": "Nerr",
        "sacirema": "Sacirema",
        "triple-j": "Sacirema",
        "ghostx": "GhostX",
        "offrecord": "Off Record",
        "off-record": "Off Record",
        "classy": "Classy",
        "foxhound": "Foxhound",
        "unvitect": "UnVItect",
        "battlemage": "Battlemage",
        "slopsoup": "SlopSoup",
        "soggybiscot": "LarpFork",
        "larp": "Larp",
    }
    roots: list[tuple[Path, str]] = []
    seen_roots: set[str] = set()
    for key in ("LOCALAPPDATA", "APPDATA"):
        base = _env_value(env, key)
        if not base:
            continue
        base_path = Path(base)
        for container in (base_path, base_path / "Programs"):
            for child in _appdata_children(container):
                low = child.name.lower()
                if "vodka" in low or "bogdy" in low or low.startswith(("revictory", "victory", "kelvaroq", "coroq")):
                    continue
                matched_label: str | None = None
                for prefix, label in known_launchers.items():
                    if low.startswith(prefix):
                        matched_label = label
                        break
                if matched_label is None:
                    continue
                resolved_key = os.path.normcase(str(child.resolve()))
                if resolved_key in seen_roots:
                    continue
                seen_roots.add(resolved_key)
                roots.append((child, matched_label))

    installs: list[RunnerInstall] = []
    seen_ids: set[str] = set()
    for root, launcher_name in roots:
        for directory in _iter_scan_dirs(root, max_depth=3, max_dirs=120):
            # The desktop manager installs the Windows xinput1_4.dll proxy bundle.
            # Kelvaroq and Coroq ignore xinput1_4.dll and load vise_kelvaroq_hook.dll
            # from their Mods tab instead (see docs/kelvaroq.md and docs/runner-integration.md).
            if _dir_script_hook_host(directory) is not None:
                continue
            if _outer_shadowed_by_nested(directory):
                continue
            if (
                directory.name.lower() == "bin"
                and is_dilih_sidecar_dir(directory / "vise")
                and _dilih_sidecar_initialized(directory / "vise")
                and not _has_vise_markers(directory)
            ):
                continue
            exe = find_runner_exe(directory)
            native_mode = is_native_mode_dir(directory)
            dilih_sidecar = is_dilih_sidecar_dir(directory) and _dilih_sidecar_initialized(directory)
            if exe is None and not native_mode and not dilih_sidecar:
                continue
            resolved = directory.resolve()
            digest = hashlib.sha1(str(resolved).encode("utf-8")).hexdigest()[:8]
            slug = _slug_token(launcher_name)
            install_id = f"{slug}-native-{digest}" if native_mode else f"{slug}-{digest}"
            if install_id in seen_ids:
                continue
            seen_ids.add(install_id)
            suffix = " (Native mode)" if native_mode else ""
            folder_note = f" · {resolved.name}" if resolved != root.resolve() else ""
            installs.append(
                RunnerInstall(
                    id=install_id,
                    launcher=f"{launcher_name} Native" if native_mode else launcher_name,
                    label=f"{launcher_name}{folder_note}{suffix}",
                    runner_dir=resolved,
                    launcher_dir=root.resolve(),
                    runner_exe=exe,
                    detected_by="native-runner" if native_mode else "launcher-scan",
                    source_path=root.resolve(),
                    is_custom=False,
                )
            )
    return installs


_VIKIT_TOP_KEYS: tuple[str, ...] = (
    "victory_path",
    "victoryPath",
    "runtime_path",
    "runtimePath",
    "larp_exe",
    "larpExe",
)
_VIKIT_COLLECTION_KEYS: tuple[str, ...] = (
    "runtimes",
    "runtime_profiles",
    "runtimeProfiles",
    "profiles",
    "games",
)
_VIKIT_ITEM_KEYS: tuple[str, ...] = (
    "path",
    "exe",
    "exe_path",
    "exePath",
    "victory_path",
    "victoryPath",
    "runtime_path",
    "runtimePath",
)


def _plausible_runtime_exe(raw: object) -> Path | None:
    """Validate a config exe path the way VODKA does, plus a live host check."""
    if not isinstance(raw, str):
        return None
    text = raw.strip()
    if not text or "\x00" in text or not _is_absolute_path_text(text):
        return None
    exe = Path(text)
    if exe.suffix.lower() != ".exe" or _is_non_runner_exe(exe.name):
        return None
    if exe.name.lower() == "vikit-launcher.exe":
        return None
    parent = exe.parent
    if not _safe_dir(parent) or _dir_script_hook_host(parent) is not None:
        return None
    try:
        exists = exe.is_file()
    except OSError:
        exists = False
    if exists or find_runner_exe(parent) is not None or _has_vise_markers(parent):
        return exe
    return None


def _iter_vikit_path_strings(data: Mapping[str, Any]) -> list[str]:
    """Pull runtime path strings out of a VIKit config object."""
    found: list[str] = []
    for key in _VIKIT_TOP_KEYS:
        raw = data.get(key)
        if isinstance(raw, str):
            found.append(raw)
    for key in _VIKIT_COLLECTION_KEYS:
        collection = data.get(key)
        items: list[Any]
        if isinstance(collection, list):
            items = list(collection)
        elif isinstance(collection, dict):
            items = list(collection.values())
        else:
            continue
        for item in items:
            if not isinstance(item, dict):
                continue
            for item_key in _VIKIT_ITEM_KEYS:
                raw = item.get(item_key)
                if isinstance(raw, str):
                    found.append(raw)
    return found


def _vikit_launcher_dir(env: Mapping[str, str], config_path: Path, exe: Path) -> Path:
    """Best-effort folder that contains ``vikit-launcher.exe``."""
    candidates: list[Path] = []
    local = _env_value(env, "LOCALAPPDATA")
    if local:
        candidates.append(Path(local) / "VIKitLauncher")
        programs = Path(local) / "Programs"
        for child in _appdata_children(programs):
            if child.name.lower().startswith("vikit"):
                candidates.append(child)
    candidates.append(config_path.parent)
    candidates.append(exe.parent.parent)
    for folder in candidates:
        if not _safe_dir(folder):
            continue
        if _named_file(folder, "vikit-launcher.exe") is not None:
            try:
                return folder.resolve()
            except OSError:
                return folder
    try:
        return exe.parent.resolve()
    except OSError:
        return exe.parent


def _detect_vikit(env: Mapping[str, str]) -> list[RunnerInstall]:
    """Detect VIKit runtimes from ``VIKitLauncher\\config.json``."""
    configs: list[Path] = []
    local = _env_value(env, "LOCALAPPDATA")
    roaming = _env_value(env, "APPDATA")
    if local:
        configs.append(Path(local) / "VIKitLauncher" / "config.json")
    if roaming:
        configs.append(Path(roaming) / "VIKitLauncher" / "config.json")

    installs: list[RunnerInstall] = []
    seen_dirs: set[str] = set()
    for config_path in configs:
        try:
            if not config_path.is_file() or _is_reparse_point(config_path):
                continue
            data = json.loads(config_path.read_text(encoding="utf-8-sig"))
        except (OSError, ValueError, UnicodeError, RecursionError):
            continue
        if not isinstance(data, dict):
            continue
        for raw in _iter_vikit_path_strings(data):
            exe = _plausible_runtime_exe(raw)
            if exe is None:
                continue
            try:
                runner_dir = exe.parent.resolve()
            except OSError:
                runner_dir = exe.parent
            key = os.path.normcase(str(runner_dir))
            if key in seen_dirs:
                continue
            seen_dirs.add(key)
            if not installs:
                install_id = "vikit"
            else:
                digest = hashlib.sha1(str(runner_dir).encode("utf-8")).hexdigest()[:8]
                install_id = f"vikit-{digest}"
            launcher_dir = _vikit_launcher_dir(env, config_path, exe)
            label = "VIKit" if len(seen_dirs) == 1 else f"VIKit ({runner_dir.name})"
            try:
                runner_exe = exe.resolve() if exe.is_file() else find_runner_exe(runner_dir)
            except OSError:
                runner_exe = find_runner_exe(runner_dir)
            installs.append(
                RunnerInstall(
                    id=install_id,
                    launcher="VIKit",
                    label=label,
                    runner_dir=runner_dir,
                    launcher_dir=launcher_dir,
                    runner_exe=runner_exe,
                    detected_by="vikit-config",
                    source_path=config_path,
                    is_custom=False,
                )
            )
    if len(installs) == 1:
        installs[0].label = "VIKit"
    elif len(installs) > 1:
        for item in installs:
            item.label = f"VIKit ({item.runner_dir.name})"
    return installs


def detect_runners(env: Mapping[str, str] | None = None) -> list[RunnerInstall]:
    """Auto-detect VISE runner installs using ``env`` (defaults to ``os.environ``).

    Order is deterministic: Bogdy versions (selected version first), then VODKA,
    then VIKit, then ReVictory, then other launcher folders. Installs are
    deduplicated by resolved ``runner_dir``. Missing folders and malformed
    launcher configs are skipped silently.
    """
    environment: Mapping[str, str] = os.environ if env is None else env
    installs: list[RunnerInstall] = []
    seen: set[str] = set()
    for detector in (_detect_bogdy, _detect_vodka, _detect_vikit, _detect_revictory, _detect_other_runners):
        try:
            found = detector(environment)
        except Exception:
            # Detection must never take down the UI.
            found = []
        for install in found:
            _add_install(installs, seen, install)
    return installs


# ---------------------------------------------------------------------------
# Custom runners
# ---------------------------------------------------------------------------


def _resolve_runner_dir(root: Path) -> Path | None:
    """Find the actual runner directory: nested runtime host, sidecar, or ``root``."""
    nested = _find_nested_runtime_dir(root)
    root_exe = find_runner_exe(root)
    if nested is not None and not _has_vise_markers(root):
        if (
            root_exe is None
            or _is_gui_wrapper_exe(root_exe.name)
            or not _matches_known_runner_pattern(root_exe.name)
        ):
            return nested
    if (
        root.name.lower() == "bin"
        and is_dilih_sidecar_dir(root / "vise")
        and _dilih_sidecar_initialized(root / "vise")
        and not _has_vise_markers(root)
    ):
        return root / "vise"
    if _looks_like_runner_dir(root):
        return root
    return nested


def add_custom_runner(path: str | Path) -> RunnerInstall:
    """Validate and wrap a user-supplied runner folder or executable as a RunnerInstall.

    Accepts a runner folder, a runner ``.exe`` path, or a folder whose obvious
    subfolder (``bin/``, ``target/release/``, ...) is the runner folder. Raises
    :class:`RunnerError` when the path is missing or does not look like a runner.
    """
    if isinstance(path, str) and not path.strip():
        raise RunnerError("Runner path is empty.")
    try:
        raw = Path(path)
    except (TypeError, ValueError) as exc:
        raise RunnerError(f"Invalid runner path: {path!r}") from exc

    try:
        exists = raw.exists()
    except OSError as exc:
        raise RunnerError(f"Cannot access runner path '{raw}': {exc}") from exc
    if not exists:
        raise RunnerError(f"Runner path does not exist: {raw}")

    if raw.is_file():
        low_name = raw.name.lower()
        if raw.suffix.lower() != ".exe" and low_name not in (_KELVAROQ_HOOK_NAME, *_COROQ_MARKER_DLLS):
            raise RunnerError(f"Expected a runner folder or .exe file: {raw}")
        script_hook_host = detect_script_hook_host(raw)
        if script_hook_host is not None:
            raise RunnerError(script_hook_guidance(script_hook_host))
        candidate_root = raw.parent
    elif raw.is_dir():
        script_hook_host = detect_script_hook_host(raw)
        if script_hook_host is not None:
            raise RunnerError(script_hook_guidance(script_hook_host))
        candidate_root = raw
    else:
        raise RunnerError(f"Runner path is not a file or folder: {raw}")

    resolved_root = _resolve_runner_dir(candidate_root)
    if resolved_root is None:
        raise RunnerError(
            f"'{raw}' does not look like a VISE runner folder "
            "(expected a runner executable, xinput1_4.dll, vise_core.dll, or vise-bundle.json)."
        )

    runner_dir = resolved_root.resolve()
    digest = hashlib.sha1(str(runner_dir).encode("utf-8")).hexdigest()[:8]
    launcher_dir = raw.resolve() if raw.is_dir() else raw.parent.resolve()
    try:
        source_path = raw.resolve()
    except OSError:
        source_path = raw
    native_mode = is_native_mode_dir(runner_dir)
    base_name = runner_dir.name or str(runner_dir)
    label = f"Custom Runner ({base_name}) (Native mode)" if native_mode else f"Custom Runner ({base_name})"
    return RunnerInstall(
        id=f"custom-{digest}",
        launcher="Custom Native" if native_mode else "Custom",
        label=label,
        runner_dir=runner_dir,
        launcher_dir=launcher_dir,
        runner_exe=find_runner_exe(runner_dir),
        detected_by="custom",
        source_path=source_path,
        is_custom=True,
    )


# ---------------------------------------------------------------------------
# Launch target resolution
# ---------------------------------------------------------------------------


@dataclass(frozen=True, slots=True)
class LaunchTarget:
    """What VISE Manager should spawn to boot a runner."""

    path: Path
    cwd: Path
    kind: str  # "script_cmd" | "script_ps1" | "gui" | "exe"
    args: tuple[str, ...] = ()
    env_overrides: tuple[tuple[str, str], ...] = ()


def _is_bogdy_launcher_root(directory: Path) -> bool:
    """Return True for the VIctory-Bogdy downloader folder, not a game version."""
    if any(part.lower() == "victorybogdy" for part in directory.parts):
        return True
    for entry in _iter_files(directory):
        if entry.name.lower().startswith("victory-bogdy-launcher") and entry.suffix.lower() == ".exe":
            return True
    return False


def _is_env_profile_root(directory: Path, env: Mapping[str, str]) -> bool:
    """Return True when ``directory`` is %LOCALAPPDATA%, %APPDATA%, or Programs."""
    try:
        resolved = os.path.normcase(str(directory.resolve()))
    except OSError:
        return False
    for key in ("LOCALAPPDATA", "APPDATA"):
        base = _env_value(env, key)
        if not base:
            continue
        base_path = Path(base)
        for candidate in (base_path, base_path / "Programs"):
            try:
                if os.path.normcase(str(candidate.resolve())) == resolved:
                    return True
            except OSError:
                continue
    return False


def _package_search_dirs(
    runner_dir: Path,
    launcher_dir: Path | None,
    env: Mapping[str, str],
) -> list[Path]:
    """Deduplicated package folders, runner dir first, then parents and launcher."""
    folders: list[Path] = [runner_dir]
    name = runner_dir.name.lower()
    if name in _NESTED_HOST_DIR_NAMES or is_native_mode_dir(runner_dir):
        folders.append(runner_dir.parent)
    if name == "bin" and runner_dir.parent.name.lower() in ("runtime", "larp"):
        folders.append(runner_dir.parent.parent)
    if is_dilih_sidecar_dir(runner_dir):
        folders.append(runner_dir.parent)
        folders.append(runner_dir.parent.parent)
    if (
        launcher_dir is not None
        and _safe_dir(launcher_dir)
        and launcher_dir != runner_dir
        and not _is_bogdy_launcher_root(launcher_dir)
        and not _is_env_profile_root(launcher_dir, env)
    ):
        folders.append(launcher_dir)
    return _dedupe_dirs(folders)


def _is_safe_gui_candidate(entry: Path) -> bool:
    """Return True for a desktop GUI exe that is safe to spawn."""
    if entry.suffix.lower() != ".exe":
        return False
    stem = entry.stem.lower()
    if "victory-bogdy-launcher" in stem:
        return False
    banned = ("*setup*", "*install*", "unins*", "*updat*", "*crash*", "*trainer*", "coroq*", "kelvaroq*")
    return not any(fnmatch.fnmatchcase(stem, pattern) for pattern in banned)


def _gui_target(entry: Path) -> LaunchTarget:
    return LaunchTarget(path=entry.resolve(), cwd=entry.parent.resolve(), kind="gui")


def _same_path(left: Path, right: Path) -> bool:
    try:
        return os.path.normcase(str(left.resolve())) == os.path.normcase(str(right.resolve()))
    except OSError:
        return os.path.normcase(str(left)) == os.path.normcase(str(right))


def _find_exe_named(folders: list[Path], filename: str) -> Path | None:
    want = filename.lower()
    for folder in folders:
        found = _named_file(folder, want)
        if found is not None and found.suffix.lower() == ".exe":
            return found
    return None


def _vodka_gui_target(runner_dir: Path, exe: Path, env: Mapping[str, str]) -> LaunchTarget | None:
    """Pick vodka-launcher, or skuza's VODKA.exe when this is not Jord's or rdna."""
    sibling_dirs = [runner_dir, runner_dir.parent]
    sibling = _find_exe_named(sibling_dirs, "vodka-launcher.exe")
    if sibling is not None and not _same_path(sibling, exe):
        return _gui_target(sibling)

    def _has_configure(folder: Path) -> bool:
        try:
            return (folder / "configure.cmd").is_file()
        except OSError:
            return False

    is_jords = any(_has_configure(folder) for folder in sibling_dirs) and _find_exe_named(
        sibling_dirs, "vodka-launcher.exe"
    ) is None
    runner_text = str(runner_dir).lower()
    is_rdna = "vodka-rdna" in runner_text or any(
        _named_file(runner_dir, name) is not None for name in ("play.ps1", "play.txt")
    )
    if is_jords or is_rdna:
        return None

    candidates = [runner_dir.parent / "VODKA.exe"]
    local = _env_value(env, "LOCALAPPDATA")
    if local:
        candidates.extend(
            [
                Path(local) / "VODKA" / "vodka-launcher.exe",
                Path(local) / "VODKA" / "VODKA.exe",
                Path(local) / "Programs" / "vodka" / "vodka-launcher.exe",
                Path(local) / "Programs" / "vodka" / "VODKA.exe",
            ]
        )
    for cand in candidates:
        try:
            if not cand.is_file() or _is_reparse_point(cand):
                continue
            if _same_path(cand, exe):
                continue
            return _gui_target(cand)
        except OSError:
            continue
    return None


def _vikit_gui_target(
    runner_dir: Path,
    package_dirs: list[Path],
    launcher_dir: Path | None,
    env: Mapping[str, str],
) -> LaunchTarget | None:
    mentions = bool(launcher_dir and "vikit" in str(launcher_dir).lower())
    if not mentions:
        for folder in package_dirs:
            if _named_file(folder, "vikit-launcher.exe") is not None:
                mentions = True
                break
    if not mentions:
        return None
    folders: list[Path] = []
    if launcher_dir is not None:
        folders.append(launcher_dir)
    local = _env_value(env, "LOCALAPPDATA")
    if local:
        folders.append(Path(local) / "VIKitLauncher")
    folders.extend(package_dirs)
    found = _find_exe_named(_dedupe_dirs(folders), "vikit-launcher.exe")
    if found is None:
        return None
    return _gui_target(found)


def _curated_gui_target(runner_dir: Path, exe: Path, package_dirs: list[Path]) -> LaunchTarget | None:
    """Search curated GUI names, preferring the package root over the runtime dir."""
    parents = [folder for folder in package_dirs if not _same_path(folder, runner_dir)]
    parent_first = parents + [runner_dir]
    for filename in _CURATED_GUI_EXES:
        beside = filename == "larpslop.exe" or "launcher" in filename
        if filename == "yotikz.exe":
            search = parents
        elif beside:
            search = parent_first
        else:
            search = parents
        found = _find_exe_named(search, filename)
        if found is None or _same_path(found, exe):
            continue
        if filename == "yotikz.exe" and _same_path(found.parent, runner_dir):
            continue
        return _gui_target(found)
    for folder in parents:
        for entry in _iter_files(folder):
            if "launcher" not in entry.name.lower():
                continue
            if not _is_safe_gui_candidate(entry):
                continue
            if _same_path(entry, exe):
                continue
            return _gui_target(entry)
    return None


def _secondary_script_target(
    runner_dir: Path,
    exe: Path | None,
    package_dirs: list[Path],
    env: Mapping[str, str],
) -> LaunchTarget | None:
    """Boot .cmd/.ps1 files that are not PLAY.cmd/START.cmd."""
    parents = [folder for folder in package_dirs if not _same_path(folder, runner_dir)]
    nested = (
        runner_dir.name.lower() in _NESTED_HOST_DIR_NAMES
        or is_native_mode_dir(runner_dir)
        or is_dilih_sidecar_dir(runner_dir)
    )
    ordered = (parents + [runner_dir]) if nested else list(package_dirs)
    for filename in _SECONDARY_CMD_NAMES:
        for folder in ordered:
            candidate = _named_file(folder, filename)
            if candidate is not None:
                return LaunchTarget(path=candidate, cwd=candidate.parent, kind="script_cmd")
    for filename in ("play.ps1",):
        for folder in ordered:
            candidate = _named_file(folder, filename)
            if candidate is not None:
                return LaunchTarget(path=candidate, cwd=candidate.parent, kind="script_ps1")
    start_dirs = list(ordered)
    if (
        exe is not None
        and exe.name.lower() == "larp.exe"
        and (
            read_game_dir_txt(runner_dir) is not None
            or (runner_dir.parent / "config" / "settings.ini").is_file()
        )
    ):
        local = _env_value(env, "LOCALAPPDATA")
        if local:
            start_dirs.append(Path(local) / "larp")
    for folder in start_dirs:
        candidate = _named_file(folder, "start.ps1")
        if candidate is not None:
            return LaunchTarget(path=candidate, cwd=candidate.parent, kind="script_ps1")
    return None


def _direct_exe_target(runner_dir: Path, exe: Path) -> LaunchTarget:
    game_path = read_game_dir_txt(runner_dir)
    env_overrides: tuple[tuple[str, str], ...] = ()
    game_exe: Path | None = None
    if game_path is not None:
        if game_path.suffix.lower() == ".exe":
            game_dir_val = str(game_path.parent)
            game_exe = game_path
        else:
            game_dir_val = str(game_path)
            game_exe = game_path / "game_scarlett_master.exe"
        env_overrides = (("LARP_GAME_DIR", game_dir_val),)
    args: tuple[str, ...] = ()
    if (
        not is_native_mode_dir(runner_dir)
        and exe.name.lower() in _CLI_RUN_EXES
        and game_path is not None
        and game_exe is not None
    ):
        try:
            game_exists = game_exe.is_file()
        except OSError:
            game_exists = False
        if game_exists:
            args = ("run", str(game_exe), "--execute")
    return LaunchTarget(
        path=exe.resolve(),
        cwd=exe.parent.resolve(),
        kind="exe",
        args=args,
        env_overrides=env_overrides,
    )


def find_launch_target(
    runner_dir: Path,
    runner_exe: Path | None = None,
    *,
    launcher_dir: Path | None = None,
    env: Mapping[str, str] | None = None,
) -> LaunchTarget | None:
    """Resolve the process that should actually boot this runner.

    Priority is ``PLAY.cmd``/``START.cmd``, then a companion GUI, then a
    secondary boot script, then the runtime executable. Script-hook hosts
    (Coroq / Kelvaroq) return ``None``.
    """
    directory = Path(runner_dir)
    if detect_script_hook_host(directory) is not None:
        return None
    environment: Mapping[str, str] = os.environ if env is None else env
    exe: Path | None
    if runner_exe is not None:
        try:
            exe = runner_exe if runner_exe.is_file() else find_runner_exe(directory)
        except OSError:
            exe = find_runner_exe(directory)
    else:
        exe = find_runner_exe(directory)

    script = find_launcher_script(directory)
    if script is not None:
        return LaunchTarget(path=script, cwd=script.parent, kind="script_cmd")

    package_dirs = _package_search_dirs(directory, launcher_dir, environment)
    if exe is not None and fnmatch.fnmatchcase(exe.name.lower(), "vodka*.exe") and not _is_non_runner_exe(exe.name):
        vodka_gui = _vodka_gui_target(directory, exe, environment)
        if vodka_gui is not None:
            return vodka_gui
    vikit_gui = _vikit_gui_target(directory, package_dirs, launcher_dir, environment)
    if vikit_gui is not None:
        return vikit_gui
    if exe is not None:
        curated = _curated_gui_target(directory, exe, package_dirs)
        if curated is not None:
            return curated
    else:
        curated = _curated_gui_target(directory, directory / "__missing__.exe", package_dirs)
        if curated is not None:
            return curated

    secondary = _secondary_script_target(directory, exe, package_dirs, environment)
    if secondary is not None:
        return secondary

    if exe is None:
        return None
    try:
        if not exe.is_file():
            return None
    except OSError:
        return None
    return _direct_exe_target(directory, exe)
