#!/usr/bin/env python3
"""VISE One-Command Installer, Diagnostics Doctor & Mod Manager CLI.

Zero-dependency Python 3 standard library tool for installing, diagnosing,
and managing VISE plugins, Luau scripts, and .vmod packages on Windows
(ReVIctory/Vesper) and Linux (PengVIn/xmem/Linux Vesper).
"""

from __future__ import annotations

import argparse
import difflib
import hashlib
import json
import math
import os
import re
import shutil
import signal
import stat
import string
import struct
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import zipfile
import zlib
from dataclasses import dataclass, field
from fnmatch import fnmatchcase
from pathlib import Path, PureWindowsPath
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple

CLI_VERSION = "0.1.0"

DEFAULT_VISE_INI = (
    "[vise]\n"
    "tick_hz = 60\n"
    "game_tick = frame\n"
    "poll_interval_ms = 25\n"
    "log_level = info\n"
    "enable_luau_watch = true\n"
    "enable_plugin_watch = false\n"
    "enable_overlay = true\n"
    "# Optional QoL: set any to true to enable.\n"
    "hide_cursor = false\n"
    "auto_skip_intro = false\n"
    "skip_intro_videos = false\n"
    "profiles_dir = profiles\n"
    "plugins_dir = plugins\n"
    "scripts_dir = scripts\n"
    "\n[luau]\n"
    "max_scripts = 64\n"
)

DEFAULT_VICEHOOK_INI = b"[keys]\r\nreload_key=145\r\n"

DEFAULT_CONFIG: Dict[str, Any] = {
    "tick_hz": 60,
    "game_tick": "frame",
    "poll_interval_ms": 25,
    "log_level": "info",
    "enable_luau_watch": True,
    "enable_plugin_watch": False,
    "enable_overlay": True,
    "overlay_defer_until_ready": True,
    "overlay_init_delay_ms": 2000,
    "frame_gen_compat": "auto",
    "enable_save_blob": True,
    "stop_game_watchdog": False,
    "hide_cursor": False,
    "auto_skip_intro": False,
    "skip_intro_videos": False,
    "game_ui_phone": True,
    "game_ui_text": True,
    "pause_plugins_submenu": True,
    "text_label_max_overrides": 1024,
    "text_label_store_kib": 256,
    "profiles_dir": "profiles",
    "plugins_dir": "plugins",
    "scripts_dir": "scripts",
    "max_scripts": 64,
    "max_source_bytes": 256 * 1024,
    "max_storage_bytes": 64 * 1024,
    "max_memory_bytes": 16 * 1024 * 1024,
}

VALID_LOG_LEVELS = frozenset({"trace", "debug", "info", "warn", "error"})
VALID_GAME_TICKS = frozenset({"frame", "fixed"})
VALID_FRAME_GEN_MODES = frozenset({"auto", "automatic", "safe", "off"})
LUAU_MAX_SCRIPT_BYTES = 256 * 1024
LUAU_MAX_DIRECTORY_ENTRIES = 64
LUAU_MIN_SCRIPTS = 1
LUAU_MAX_SCRIPTS_UPPER = 256
LUAU_MIN_SOURCE_BYTES = 4 * 1024
LUAU_MAX_SOURCE_BYTES_UPPER = 1024 * 1024
LUAU_MIN_STORAGE_BYTES = 4 * 1024
LUAU_MAX_STORAGE_BYTES_UPPER = 1024 * 1024
LUAU_MIN_MEMORY_BYTES = 8 * 1024 * 1024
LUAU_MAX_MEMORY_BYTES_UPPER = 32 * 1024 * 1024
LUAU_MAX_MODULE_NAME_BYTES = 128
LUAU_MAX_MODULE_SEGMENT_BYTES = 64
LUAU_MAX_MODULE_DEPTH = 4
LUAU_MAX_REQUIRE_DEPTH = 16
LUAU_LIMIT_BOUNDS: Dict[str, Tuple[int, int]] = {
    "max_scripts": (LUAU_MIN_SCRIPTS, LUAU_MAX_SCRIPTS_UPPER),
    "max_source_bytes": (LUAU_MIN_SOURCE_BYTES, LUAU_MAX_SOURCE_BYTES_UPPER),
    "max_storage_bytes": (LUAU_MIN_STORAGE_BYTES, LUAU_MAX_STORAGE_BYTES_UPPER),
    "max_memory_bytes": (LUAU_MIN_MEMORY_BYTES, LUAU_MAX_MEMORY_BYTES_UPPER),
}
MAX_CONFIG_BYTES = 256 * 1024
MAX_BUNDLE_FILES = 512
MAX_BUNDLE_ENTRY_BYTES = 128 * 1024 * 1024
MAX_BUNDLE_TOTAL_BYTES = 256 * 1024 * 1024
MAX_BINARY_INSPECT_BYTES = 256 * 1024 * 1024

CORE_INT_BOUNDS: Dict[str, Tuple[int, int]] = {
    "tick_hz": (1, 240),
    "poll_interval_ms": (5, 1000),
    "overlay_init_delay_ms": (0, 120000),
}
TEXT_LABEL_LIMIT_BOUNDS: Dict[str, Tuple[int, int]] = {
    "text_label_max_overrides": (1, 4096),
    "text_label_store_kib": (64, 2048),
}
ALL_KNOWN_INI_KEYS: Tuple[str, ...] = (
    "tick_hz",
    "game_tick",
    "poll_interval_ms",
    "log_level",
    "enable_luau_watch",
    "enable_plugin_watch",
    "enable_overlay",
    "overlay_defer_until_ready",
    "overlay_init_delay_ms",
    "frame_gen_compat",
    "enable_save_blob",
    "stop_game_watchdog",
    "hide_cursor",
    "auto_skip_intro",
    "skip_intro_videos",
    "game_ui_phone",
    "game_ui_text",
    "pause_plugins_submenu",
    *TEXT_LABEL_LIMIT_BOUNDS,
    "profiles_dir",
    "plugins_dir",
    "scripts_dir",
    "max_scripts",
    "max_source_bytes",
    "max_storage_bytes",
    "max_memory_bytes",
)
INI_KEY_ALIAS_HINTS: Dict[str, str] = {
    "tick_rate": "tick_hz",
    "tickrate": "tick_hz",
    "tick_fps": "tick_hz",
    "tick_mode": "game_tick",
    "frame_tick": "game_tick",
    "poll_ms": "poll_interval_ms",
    "poll_interval": "poll_interval_ms",
    "max_script_bytes": "max_source_bytes",
    "max_script_size": "max_source_bytes",
    "script_max_bytes": "max_source_bytes",
    "max_scripts_count": "max_scripts",
    "storage_max_bytes": "max_storage_bytes",
    "max_memory": "max_memory_bytes",
    "memory_max_bytes": "max_memory_bytes",
    "max_memory_mib": "max_memory_bytes",
    "overlay": "enable_overlay",
    "overlay_enabled": "enable_overlay",
    "luau_watch": "enable_luau_watch",
    "loglevel": "log_level",
}

WINDOWS_RESERVED_NAMES = frozenset(
    {
        "con",
        "prn",
        "aux",
        "nul",
        *(f"com{i}" for i in range(1, 10)),
        *(f"lpt{i}" for i in range(1, 10)),
    }
)

MANIFEST_FILE_NAME = ".vise-manage-manifest.json"
MANIFEST_SCHEMA = "vise.manage-manifest.v1"
WINDOWS_INSTALL_RECORD = ".vise-install-manifest.json"
VMOD_SCHEMA = "vise.vmod.v1"
VMOD_MANIFEST_FILE_NAME = ".vise-mods-manifest.json"
VMOD_MANIFEST_SCHEMA = "vise.mods-manifest.v1"
VMOD_PACK_SCHEMA = "vise.vmod-pack.v1"
VMOD_INSTALL_SCHEMA = "vise.vmod-install.v1"
VMOD_LIST_SCHEMA = "vise.vmod-list.v1"
VMOD_VERIFY_SCHEMA = "vise.vmod-verify.v1"
VMOD_REMOVE_SCHEMA = "vise.vmod-remove.v1"
NEW_SCAFFOLD_SCHEMA = "vise.new.v1"
MOD_PACKAGE_SCHEMA = "vise.mod.v1"
MOD_PACKAGE_MAX_ID_BYTES = 64
MOD_PACKAGE_RESERVED_IDS = frozenset({"lib", "examples", ".data", ".disabled"})
MOD_PACKAGE_ID_RE = re.compile(r"^[a-z0-9][a-z0-9_-]{0,63}$")
TRAINER_PLUGIN = "plugins/vise-menu.asi"
VODKA_NON_RUNNER_EXES = ("vodka-launcher.exe", "vodka-setup.exe")

WINDOWS_RUNNER_PATTERNS: Tuple[str, ...] = (
    "larp*.exe",
    "cointosser*.exe",
    "larpsandwich*.exe",
    "lmb*.exe",
    "larpmorebetter*.exe",
    "coroq*.exe",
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
    "vesper.exe",
    "foxhound.exe",
    "ditto.exe",
    "xmem.exe",
    "xmem-win.exe",
    "hustler*.exe",
    "vice.exe",
)
# Downloaded setup programs and uninstallers match the patterns above (vodka-setup.exe) but are
# not runners: a folder that only holds one of them (Downloads) is not a runner folder.
NOT_RUNNER_PATTERNS: Tuple[str, ...] = (
    "*setup*", "*install*", "unins*", "*crash*", "*updat*", "*launcher*", "*helper*",
    "vc_redist*", "build-script-*", "game_*", "gta6", "gtavi", "ignition", "xsemu",
    "revive", "larpgpufixer", "shadermaker*", "packtool*", "dxc", "cargo", "rustc",
)
RUNNER_FOLDER_PATTERNS = (
    "cnf*", "app.skuza.vodka", "cgbj*", "sandbar*", "slaktarnvi*", "whiplash*",
    "smoothlarp*", "darlinglucia*", "delusion*", "project*kovak*", "project*revive*", "revive*", "mandy*",
    "hitman-v7*", "longroad*", "kilo-nvidia*", "cool_fox*", "oldwolf*", "razda4a*", "fidelity*",
) + tuple(pattern[:-4].rstrip("*") + "*" for pattern in WINDOWS_RUNNER_PATTERNS)
LAUNCHER_FOLDERS = (
    "americaslauncher", "ignition", "xsemu", "vilauncher", "vicelauncher",
    "larplauncher", "larp-launcher", "victorybogdy",
)
BOGDY_CONFLICT_MESSAGE = (
    "Bundled mods/BogdyMenu.asi and mods/ViceHook.dll steal F4 and Insert and conflict "
    "with VISE's ViceHook.dll bridge and the VFS mods/ folder. "
    "Re-run with --disable-bundled-vicehook or use Install-VISE.cmd to move "
    "mods/ViceHook.dll, mods/BogdyMenu.asi, mods/BogdyMenu, and the launcher marker into mods_disabled_external/."
)
BOGDY_LAUNCHER_MARKER = ".victory-launcher-bogdy-menu.txt"
BUNDLED_BOGDY_NAMES = ("ViceHook.dll", "BogdyMenu.asi", "BogdyMenu", BOGDY_LAUNCHER_MARKER)
BOGDY_REINJECTION_WARNING = (
    "If Bogdy Menu stays enabled, the VIctory-Bogdy Launcher will re-copy mods/BogdyMenu.asi "
    "and mods/ViceHook.dll on the next launch."
)
BOGDY_REINJECTION_FIX = 'Toggle OFF "Bogdy Menu" in the VIctory-Bogdy Launcher Mods tab before clicking Play.'
RUST_OUTPUT_FOLDERS = ("release", "diag", "dist", "fast")
RUNNER_MARKERS = (
    "config.toml", "victory.toml", "larp.toml", "pengvin.toml", ".larp-root",
    "game-dir.txt", "PLAY.cmd", "START.cmd", "MAKE.cmd", "render.pack", "made.txt",
)
RUNNER_ASSET_DIRS = ("game", "larp", "xenon", "scarlett", "xmem", "mods", "shaders")
LINUX_RUNNER_BINS: Tuple[str, ...] = (
    "pengvin",
    "pengvin-linux",
    "nativ64",
    "xmem",
    "vesper",
    "victory",
    "revictory",
    "larp",
    "larpcity",
    "vodka",
    "minixs",
    "jaxe",
    "dilih",
    "darner",
    "foxhound",
    "oceandrive",
)
PENGVIN_PROTON_WINEDLLOVERRIDES = "mmdevapi=b;d3dcompiler_47=n,b;xinput1_4=n,b;winemenubuilder.exe=d"
_RUN_WITH_VISE_REL = "run-with-vise.sh"
_RUNNER_BASENAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._+-]{0,63}$")

# Layer 1 & Layer 2 VFS limits (mirrors plugins/vise-vfs/src/vfs_index.hpp & stream_index.hpp)
VFS_MAX_LOCAL_PATH_BYTES = 250
RSC8_MAGIC = 0x38435352  # Little-endian "RSC8"
STREAM_IGNORED_EXTENSIONS = frozenset({"txt", "md", "ini"})

# Mouse & Keyboard config defaults & clamp bounds (mirrors plugins/vise-mnk/src/mnk_config.hpp)
MNK_DEFAULTS: Dict[str, Any] = {
    "enabled": True,
    "mouse_look_on_start": False,
    "sensitivity": 1.00,
    "aim_sens_mult": 0.60,
    "deadzone_comp": 0.14,
    "mouse_smoothing": 0.35,
    "invert_y": False,
    "walk_scale": 0.45,
    "mouse_wheel_enabled": False,
}
MNK_FLOAT_BOUNDS: Dict[str, Tuple[float, float]] = {
    "sensitivity": (0.10, 5.00),
    "aim_sens_mult": (0.15, 1.50),
    "deadzone_comp": (0.00, 0.35),
    "mouse_smoothing": (0.00, 0.80),
    "walk_scale": (0.20, 0.80),
}

# ---------------------------------------------------------------------------
# Path & Input Validation
# ---------------------------------------------------------------------------


class CliError(Exception):
    """User-facing CLI error."""


def is_safe_relative_subdir(value: str) -> bool:
    """Matches core/src/core_config.cpp is_safe_relative_subdir."""
    if not value:
        return False
    for ch in value:
        code = ord(ch)
        if code < 0x20 or code == 0x7F or ch == ":":
            return False
    if value[0] in ("/", "\\"):
        return False
    parts = re.split(r"[/\\]", value)
    if any(part == ".." for part in parts):
        return False
    p = Path(value)
    if p.is_absolute() or p.anchor:
        return False
    if ".." in p.parts:
        return False
    return True


def normalize_archive_relpath(raw_path: str) -> Optional[str]:
    """Validate and normalize a relative archive path; return None if unsafe."""
    if not raw_path or "\x00" in raw_path:
        return None
    normalized = raw_path.replace("\\", "/")
    # Reject drive letters or absolute paths
    if normalized.startswith("/") or re.match(r"^[A-Za-z]:", normalized):
        return None
    parts = [part for part in normalized.split("/") if part not in ("", ".")]
    if not parts:
        return None
    for part in parts:
        if part == ".." or ":" in part:
            return None
        if any(ord(c) < 0x20 or ord(c) == 0x7F for c in part):
            return None
        if windows_cannot_store(part):
            return None
    return "/".join(parts)


def windows_cannot_store(part: str) -> bool:
    """True for a path part Windows would not keep as named: it drops a trailing dot or space
    (so 'a.dll.' writes over 'a.dll'), and CON, NUL, AUX.txt, COM1.log ... open devices."""
    if part.endswith((".", " ")):
        return True
    return part.split(".", 1)[0].rstrip(" ").lower() in WINDOWS_RESERVED_NAMES


def validate_single_filename(raw_name: str, kind: str) -> str:
    """Strictly validate a plugin or script name (no path traversal or separators)."""
    name = raw_name.strip()
    if not name:
        raise CliError(f"Invalid {kind} name: name must not be empty.")
    if "\x00" in name or any(ord(c) < 0x20 or ord(c) == 0x7F for c in name):
        raise CliError(f"Invalid {kind} name '{raw_name}': control characters are not allowed.")
    if "/" in name or "\\" in name or ":" in name:
        raise CliError(
            f"Invalid {kind} name '{raw_name}': path separators and drive letters are not allowed."
        )
    if name in (".", "..", ".disabled") or ".." in name:
        raise CliError(
            f"Invalid {kind} name '{raw_name}': path traversal segments are not allowed."
        )
    if name.startswith("."):
        raise CliError(f"Invalid {kind} name '{raw_name}': hidden filenames are not allowed.")
    stem = Path(name).stem.lower()
    if name.lower() in WINDOWS_RESERVED_NAMES or stem in WINDOWS_RESERVED_NAMES:
        raise CliError(f"Invalid {kind} name '{raw_name}': reserved filename.")
    return name


def ensure_within_dir(base_dir: Path, candidate: Path) -> Path:
    """Resolve candidate and guarantee it stays strictly inside base_dir."""
    base_resolved = base_dir.resolve()
    cand_resolved = candidate.resolve()
    try:
        cand_resolved.relative_to(base_resolved)
    except ValueError as exc:
        raise CliError(f"Path '{candidate}' escapes managed directory '{base_dir}'.") from exc
    if cand_resolved == base_resolved:
        raise CliError(f"Path '{candidate}' must reference a file inside '{base_dir}'.")
    return cand_resolved


def ensure_safe_write_target(base_dir: Path, candidate: Path) -> Path:
    """Ensure candidate is strictly inside base_dir and traverses no symlinks below base_dir."""
    base_resolved = base_dir.resolve()
    if candidate.is_absolute():
        try:
            rel = candidate.relative_to(base_resolved)
        except ValueError:
            try:
                rel = candidate.relative_to(base_dir)
            except ValueError as exc:
                raise CliError(
                    f"Path '{candidate}' escapes managed directory '{base_dir}'."
                ) from exc
    else:
        rel = candidate

    if not rel.parts or ".." in rel.parts:
        raise CliError(f"Path '{candidate}' must reference a file inside '{base_dir}'.")

    cur = base_resolved
    for part in rel.parts:
        cur = cur / part
        if cur.is_symlink():
            raise CliError(
                f"Refusing to follow symlink inside managed directory: '{cur}'."
            )

    return ensure_within_dir(base_resolved, cur)


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest().lower()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest().lower()


# ---------------------------------------------------------------------------
# vise.ini Parser (mirrors core/src/core_config.cpp)
# ---------------------------------------------------------------------------


@dataclass
class ConfigParseResult:
    ok: bool = True
    file_found: bool = False
    config: Dict[str, Any] = field(default_factory=lambda: dict(DEFAULT_CONFIG))
    errors: List[str] = field(default_factory=list)
    error_details: List[Dict[str, Any]] = field(default_factory=list)
    explicit_keys: Dict[str, str] = field(default_factory=dict)
    duplicate_keys: List[Dict[str, Any]] = field(default_factory=list)
    clamped_limits: List[Dict[str, Any]] = field(default_factory=list)
    # Keys under [luau] other than the Luau limits: the core skips them, so they have no effect.
    ignored_luau_keys: List[Dict[str, Any]] = field(default_factory=list)


def _strip_inline_comment(line: str) -> str:
    for idx, ch in enumerate(line):
        if ch in ("#", ";"):
            line = line[:idx]
            break
    return line.strip(" \t\r")


def _suggest_vise_ini_key(raw_key: str) -> Optional[str]:
    lower = raw_key.lower()
    if lower in INI_KEY_ALIAS_HINTS:
        return INI_KEY_ALIAS_HINTS[lower]
    matches = difflib.get_close_matches(lower, ALL_KNOWN_INI_KEYS, n=1, cutoff=0.6)
    return matches[0] if matches else None


def _ascii_lower(text: str) -> str:
    """Fold A-Z only, as core_config.cpp does. str.lower() also folds e.g. U+212A to 'k'."""
    return text.translate(str.maketrans(string.ascii_uppercase, string.ascii_lowercase))


def _int_in_range(digits: str, min_v: int, max_v: int) -> bool:
    """Range check that never hands int() an unbounded string (it raises past 4300 digits)."""
    significant = digits.lstrip("0") or "0"
    return len(significant) <= len(str(max_v)) and min_v <= int(significant) <= max_v


def _dev_bridge_line_problem(key: str, value: str) -> Optional[str]:
    """Return what core_config.cpp would reject in one [dev_bridge] entry, if anything."""
    unquoted = value[1:-1] if len(value) >= 2 and value[0] == value[-1] == '"' else value
    if key == "token":
        too_long = len(unquoted.encode("utf-8")) > 512
        if too_long or any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in unquoted):
            return "dev_bridge token contains control characters or exceeds 512 bytes"
        return None
    if not value:
        return f"empty value for key '{key}'"
    if key == "enabled":
        if value.lower() not in ("true", "false", "1", "0"):
            return "dev_bridge enabled must be true, false, 1, or 0"
    elif key == "port":
        if not re.fullmatch(r"[0-9]+", value) or not _int_in_range(value, 1, 65535):
            return "dev_bridge port must be an integer in [1, 65535]"
    elif key in ("bind", "host"):
        if unquoted != "127.0.0.1":
            return "dev_bridge only allows loopback bind address 127.0.0.1"
    else:
        return f"unknown key '{key}' in [dev_bridge]"
    return None


def parse_vise_ini_text(text: str) -> ConfigParseResult:
    result = ConfigParseResult(ok=True, file_found=True, config=dict(DEFAULT_CONFIG))

    def _add_error(kind: str, line_no: int, message: str, fix: str, key: Optional[str] = None) -> None:
        result.ok = False
        full_msg = f"line {line_no}: {message}"
        result.errors.append(full_msg)
        result.error_details.append(
            {
                "kind": kind,
                "line": line_no,
                "key": key,
                "message": full_msg,
                "fix": fix,
            }
        )

    if "\x00" in text:
        _add_error(
            "nul_byte",
            1,
            "unexpected NUL byte in config",
            "Save vise.ini as plain UTF-8 text without binary NUL bytes.",
        )
        return result

    if text.startswith("\ufeff"):
        text = text[1:]

    seen_keys: Dict[str, Tuple[int, str]] = {}
    active_section = "vise"  # Keys before any header belong to [vise], as in core_config.cpp.
    lines = text.split("\n")
    for line_no, raw_line in enumerate(lines, start=1):
        line = _strip_inline_comment(raw_line)
        if not line:
            continue

        if line.startswith("["):
            if not line.endswith("]") or len(line) < 2:
                _add_error(
                    "malformed_section",
                    line_no,
                    "malformed section header",
                    "Use a properly closed '[vise]' or '[luau]' section header in vise.ini.",
                )
                continue
            section = line[1:-1].strip(" \t\r")
            if line == "[tracer]":
                # core_dll.cpp reads this section itself (exact spelling only).
                active_section = "tracer"
            elif _ascii_lower(section) in ("vise", "luau", "dev_bridge"):
                active_section = _ascii_lower(section)
            else:
                _add_error(
                    "unknown_section",
                    line_no,
                    f"unsupported section '[{section}]'",
                    f"Remove unsupported section '[{section}]'. vise.ini accepts [vise] for core "
                    "settings, [luau] for " + ", ".join(LUAU_LIMIT_BOUNDS)
                    + ", [dev_bridge] and [tracer].",
                )
            continue

        if active_section == "tracer":
            continue

        if "=" not in line:
            _add_error(
                "syntax",
                line_no,
                "expected 'key = value'",
                "Format each entry as 'key = value' or comment it out with '#' or ';'.",
            )
            continue

        raw_key, raw_val = line.split("=", 1)
        raw_key = raw_key.strip(" \t\r")
        value = raw_val.strip(" \t\r")
        if not raw_key:
            _add_error(
                "syntax",
                line_no,
                "empty key name",
                "Provide a valid vise.ini key name before '=' or remove the line.",
            )
            continue
        if active_section == "dev_bridge":
            problem = _dev_bridge_line_problem(_ascii_lower(raw_key), value)
            if problem:
                _add_error(
                    "dev_bridge",
                    line_no,
                    problem,
                    "Fix or remove this [dev_bridge] line in vise.ini.",
                    key=_ascii_lower(raw_key),
                )
            continue
        if not value:
            _add_error(
                "empty_value",
                line_no,
                f"empty value for key '{raw_key}'",
                f"Assign a valid value to '{raw_key}' or remove the line to use the default.",
                key=raw_key.lower(),
            )
            continue

        key = _ascii_lower(raw_key)
        # Same alias as core_config.cpp. Last assignment wins on enable_overlay.
        if key == "overlay_enabled":
            key = "enable_overlay"
        if active_section == "luau" and key not in LUAU_LIMIT_BOUNDS:
            suggestion = _suggest_vise_ini_key(raw_key)
            result.ignored_luau_keys.append(
                {
                    "key": key,
                    "line": line_no,
                    "value": value,
                    "suggestion": suggestion if suggestion in LUAU_LIMIT_BOUNDS else None,
                    "core_key": key in ALL_KNOWN_INI_KEYS,
                }
            )
            continue

        if key in seen_keys:
            first_line, first_value = seen_keys[key]
            result.duplicate_keys.append(
                {
                    "key": key,
                    "first_line": first_line,
                    "line": line_no,
                    "first_value": first_value,
                    "value": value,
                }
            )
        else:
            seen_keys[key] = (line_no, value)
        result.explicit_keys[key] = value

        if key in CORE_INT_BOUNDS:
            min_v, max_v = CORE_INT_BOUNDS[key]
            if re.fullmatch(r"[+-]?\d+", value):
                if not value.isdigit() or not _int_in_range(value, min_v, max_v):
                    _add_error(
                        "out_of_range",
                        line_no,
                        f"{key}={value} is out of range [{min_v}, {max_v}]",
                        f"Set {key} in vise.ini to an integer between {min_v} and {max_v} (default {DEFAULT_CONFIG[key]}).",
                        key=key,
                    )
                else:
                    result.config[key] = int(value.lstrip("0") or "0")
            else:
                _add_error(
                    "invalid_type",
                    line_no,
                    f"invalid integer for {key}: '{value}' (expected integer in [{min_v}, {max_v}])",
                    f"Set {key} in vise.ini to a plain integer between {min_v} and {max_v} (default {DEFAULT_CONFIG[key]}).",
                    key=key,
                )
        elif key in TEXT_LABEL_LIMIT_BOUNDS:
            min_v, max_v = TEXT_LABEL_LIMIT_BOUNDS[key]
            if re.fullmatch(r"[0-9]+", value):
                digits = value.lstrip("0") or "0"
                # Very long decimal integers still clamp to the ceiling.
                configured = int(digits) if len(digits) <= 10 else digits
                clamped = max(min_v, min(max_v, configured)) if isinstance(configured, int) else max_v
                result.config[key] = clamped
                if configured != clamped:
                    result.clamped_limits.append(
                        {
                            "key": key,
                            "line": line_no,
                            "configured": configured,
                            "clamped": clamped,
                            "min": min_v,
                            "max": max_v,
                        }
                    )
            else:
                _add_error(
                    "invalid_type",
                    line_no,
                    f"invalid integer for {key}: '{value}' (expected unsigned integer)",
                    f"Set {key} in vise.ini to a plain integer in [{min_v}, {max_v}].",
                    key=key,
                )
        elif key == "game_tick":
            lower = value.lower()
            if lower not in VALID_GAME_TICKS:
                _add_error(
                    "invalid_type",
                    line_no,
                    f"invalid game_tick '{value}' (must be frame or fixed)",
                    "Set game_tick in vise.ini to frame (tick on every game frame) or fixed (tick at tick_hz).",
                    key=key,
                )
            else:
                result.config["game_tick"] = lower
        elif key == "log_level":
            lower = value.lower()
            if lower not in VALID_LOG_LEVELS:
                _add_error(
                    "invalid_type",
                    line_no,
                    f"invalid log_level '{value}' (must be one of trace, debug, info, warn, error)",
                    "Set log_level in vise.ini to one of: trace, debug, info, warn, error.",
                    key=key,
                )
            else:
                result.config["log_level"] = lower
        elif key == "frame_gen_compat":
            lower = value.lower()
            if lower not in VALID_FRAME_GEN_MODES:
                _add_error(
                    "invalid_type",
                    line_no,
                    f"invalid frame_gen_compat '{value}' (must be one of auto, safe, off)",
                    "Set frame_gen_compat in vise.ini to auto, safe, or off.",
                    key=key,
                )
            else:
                result.config["frame_gen_compat"] = "auto" if lower == "automatic" else lower
        elif key in (
            "enable_luau_watch",
            "enable_plugin_watch",
            "enable_overlay",
            "overlay_defer_until_ready",
            "enable_save_blob",
            "stop_game_watchdog",
            "hide_cursor",
            "auto_skip_intro",
            "skip_intro_videos",
            "game_ui_phone",
            "game_ui_text",
            "pause_plugins_submenu",
        ):
            lower = value.lower()
            if lower in ("true", "1"):
                result.config[key] = True
            elif lower in ("false", "0"):
                result.config[key] = False
            else:
                _add_error(
                    "invalid_type",
                    line_no,
                    f"invalid boolean for {key}: '{value}' (must be true, false, 1, or 0)",
                    f"Set {key} in vise.ini to true, false, 1, or 0.",
                    key=key,
                )
        elif key in ("profiles_dir", "plugins_dir", "scripts_dir"):
            if not is_safe_relative_subdir(value):
                _add_error(
                    "invalid_path",
                    line_no,
                    f"{key}='{value}' must be a safe relative subdirectory",
                    f"Set {key} to a relative folder inside the runner directory (e.g. '{DEFAULT_CONFIG[key]}').",
                    key=key,
                )
            else:
                result.config[key] = value
        elif key in LUAU_LIMIT_BOUNDS:
            min_v, max_v = LUAU_LIMIT_BOUNDS[key]
            if re.fullmatch(r"[+-]?\d+", value):
                raw_int = int(value)
                if not value.isdigit() or not (min_v <= raw_int <= max_v):
                    _add_error(
                        "out_of_range",
                        line_no,
                        f"{key}={value} is out of range [{min_v}, {max_v}]",
                        f"Set {key} in vise.ini to an integer in [{min_v}, {max_v}] (default {DEFAULT_CONFIG[key]}).",
                        key=key,
                    )
                    if value.isdigit():
                        clamped_val = max(min_v, min(max_v, raw_int))
                        result.config[key] = clamped_val
                        result.clamped_limits.append(
                            {
                                "key": key,
                                "line": line_no,
                                "configured": raw_int,
                                "clamped": clamped_val,
                                "min": min_v,
                                "max": max_v,
                            }
                        )
                else:
                    result.config[key] = raw_int
            else:
                _add_error(
                    "invalid_type",
                    line_no,
                    f"invalid integer for {key}: '{value}' (expected integer in [{min_v}, {max_v}])",
                    f"Set {key} in vise.ini to a plain integer in [{min_v}, {max_v}] (default {DEFAULT_CONFIG[key]}).",
                    key=key,
                )
        else:
            suggestion = _suggest_vise_ini_key(raw_key)
            if suggestion:
                fix_hint = f"Replace unknown key '{raw_key}' with '{suggestion}' in vise.ini."
            else:
                fix_hint = (
                    f"Remove unknown key '{raw_key}' from vise.ini (valid keys: "
                    + ", ".join(ALL_KNOWN_INI_KEYS)
                    + ")."
                )
            _add_error(
                "unknown_key",
                line_no,
                f"unknown key '{raw_key}'",
                fix_hint,
                key=key,
            )

    return result


def load_vise_ini(path: Path) -> ConfigParseResult:
    if not path.exists() and not path.is_symlink():
        return ConfigParseResult(ok=True, file_found=False, config=dict(DEFAULT_CONFIG))
    if path.is_symlink() and not path.exists():
        msg = "vise.ini is a broken symlink"
        return ConfigParseResult(
            ok=False,
            file_found=True,
            config=dict(DEFAULT_CONFIG),
            errors=[msg],
            error_details=[
                {
                    "kind": "broken_symlink",
                    "line": 0,
                    "key": None,
                    "message": msg,
                    "fix": "Remove the broken vise.ini symlink or regenerate it with 'vise-manage install --force-config'.",
                }
            ],
        )
    if not path.is_file():
        msg = "vise.ini path is not a regular file"
        return ConfigParseResult(
            ok=False,
            file_found=True,
            config=dict(DEFAULT_CONFIG),
            errors=[msg],
            error_details=[
                {
                    "kind": "not_regular_file",
                    "line": 0,
                    "key": None,
                    "message": msg,
                    "fix": "Ensure vise.ini is a regular UTF-8 text file.",
                }
            ],
        )
    size = path.stat().st_size
    if size > MAX_CONFIG_BYTES:
        msg = f"vise.ini exceeds maximum allowed size ({MAX_CONFIG_BYTES} bytes)"
        return ConfigParseResult(
            ok=False,
            file_found=True,
            config=dict(DEFAULT_CONFIG),
            errors=[msg],
            error_details=[
                {
                    "kind": "file_size",
                    "line": 0,
                    "key": None,
                    "message": msg,
                    "fix": f"Trim vise.ini below {MAX_CONFIG_BYTES:,} bytes.",
                }
            ],
        )
    raw_bytes = path.read_bytes()
    if b"\x00" in raw_bytes:
        return parse_vise_ini_text("\x00")
    text = raw_bytes.decode("utf-8", errors="replace")
    return parse_vise_ini_text(text)


def apply_install_ini_defaults(raw_bytes: Optional[bytes]) -> bytes:
    """Apply the current defaults to a bundle config used for a fresh or forced install."""
    if raw_bytes is None:
        return DEFAULT_VISE_INI.encode("utf-8")

    text = raw_bytes.decode("utf-8-sig", errors="replace")
    if not parse_vise_ini_text(text).ok:
        return DEFAULT_VISE_INI.encode("utf-8")

    defaults = {"[vise]": "enable_overlay = true", "[luau]": "max_scripts = 64"}
    written = set()
    lines = []
    # Split on newlines only, as the validator and Core do. splitlines() would also
    # break a value at U+2028 and friends and rewrite it (e.g. empty a token).
    source = [line.rstrip("\r") for line in text.split("\n")]
    if source and not source[-1]:
        source.pop()
    for line in source:
        content = _strip_inline_comment(line)
        key = content.partition("=")[0].strip().lower()
        if "=" in content and key in ("enable_overlay", "max_scripts"):
            continue
        lines.append(line)
        section = content.strip().lower()
        if section in defaults and section not in written:
            lines.append(defaults[section])
            written.add(section)
    for section, setting in defaults.items():
        if section not in written:
            lines.extend(("", section, setting))
    return ("\n".join(lines) + "\n").encode("utf-8")


# ---------------------------------------------------------------------------
# Pure-Python PE64 & ELF64 Binary Inspector
# ---------------------------------------------------------------------------


@dataclass
class BinaryInfo:
    format: str  # "PE64", "ELF64", "UNKNOWN"
    valid: bool
    arch: str
    error: Optional[str] = None
    exports: List[str] = field(default_factory=list)
    imports: List[str] = field(default_factory=list)

    @property
    def exports_vise_plugin_init(self) -> bool:
        return "vise_plugin_init" in self.exports

    @property
    def exports_vise_plugin_shutdown(self) -> bool:
        return "vise_plugin_shutdown" in self.exports

    @property
    def exports_vise_luau_watch(self) -> bool:
        return "vise_luau_watch_directory" in self.exports

    @property
    def exports_vise_core_bootstrap(self) -> bool:
        return (
            "vise_core_bootstrap" in self.exports
            or "vise_core_bootstrap_utf8" in self.exports
        )

    @property
    def exports_shvi_plugin_load(self) -> bool:
        return "shvi_plugin_load" in self.exports

    @property
    def imports_vicehook_dll(self) -> bool:
        return any(imp.lower() == "vicehook.dll" for imp in self.imports)

    @property
    def exports_vicehook_bridge(self) -> bool:
        return "scriptRegister" in self.exports and "nativeCall" in self.exports

    @property
    def exports_vise_vicehook_bind(self) -> bool:
        return "vise_compat_vicehook_init" in self.exports


def _read_c_string(data: bytes, offset: int, max_len: int = 512) -> Optional[str]:
    if offset < 0 or offset >= len(data):
        return None
    end = data.find(b"\x00", offset, min(len(data), offset + max_len))
    if end == -1:
        return None
    return data[offset:end].decode("ascii", errors="replace")


def _rva_to_offset(rva: int, sections: Sequence[Tuple[int, int, int, int]]) -> Optional[int]:
    for virt_addr, virt_size, raw_ptr, raw_size in sections:
        span = max(virt_size, raw_size)
        if virt_addr <= rva < virt_addr + span:
            file_off = raw_ptr + (rva - virt_addr)
            if file_off < raw_ptr + raw_size:
                return file_off
    return None


def inspect_pe64_bytes(data: bytes) -> BinaryInfo:
    if len(data) < 64 or data[:2] != b"MZ":
        return BinaryInfo(format="UNKNOWN", valid=False, arch="unknown", error="missing MZ header")

    e_lfanew = struct.unpack_from("<I", data, 60)[0]
    if e_lfanew < 64 or e_lfanew + 24 > len(data):
        return BinaryInfo(
            format="PE64", valid=False, arch="unknown", error=f"invalid PE offset ({e_lfanew})"
        )
    if data[e_lfanew : e_lfanew + 4] != b"PE\x00\x00":
        return BinaryInfo(format="PE64", valid=False, arch="unknown", error="missing PE signature")

    coff_off = e_lfanew + 4
    machine, num_sections, _, _, _, opt_header_size, _ = struct.unpack_from(
        "<HHIIIHH", data, coff_off
    )
    if machine != 0x8664:
        return BinaryInfo(
            format="PE64",
            valid=False,
            arch=f"0x{machine:04X}",
            error=f"not x86_64 PE image (machine=0x{machine:04X})",
        )

    opt_off = coff_off + 20
    if opt_header_size < 112 or opt_off + opt_header_size > len(data):
        return BinaryInfo(
            format="PE64", valid=False, arch="x86_64", error="truncated PE optional header"
        )

    opt_magic = struct.unpack_from("<H", data, opt_off)[0]
    if opt_magic != 0x020B:
        return BinaryInfo(
            format="PE64",
            valid=False,
            arch="x86_64",
            error=f"not PE32+ image (magic=0x{opt_magic:04X})",
        )

    num_rva_and_sizes = struct.unpack_from("<I", data, opt_off + 108)[0]
    export_rva = 0
    export_size = 0
    import_rva = 0
    import_size = 0
    delay_import_rva = 0
    delay_import_size = 0
    if num_rva_and_sizes >= 1 and opt_header_size >= 120:
        export_rva, export_size = struct.unpack_from("<II", data, opt_off + 112)
    if num_rva_and_sizes >= 2 and opt_header_size >= 128:
        import_rva, import_size = struct.unpack_from("<II", data, opt_off + 120)
    if num_rva_and_sizes >= 14 and opt_header_size >= 224:
        delay_import_rva, delay_import_size = struct.unpack_from("<II", data, opt_off + 216)

    sec_off = opt_off + opt_header_size
    sections: List[Tuple[int, int, int, int]] = []
    for i in range(num_sections):
        entry_off = sec_off + i * 40
        if entry_off + 40 > len(data):
            break
        virt_size, virt_addr, raw_size, raw_ptr = struct.unpack_from(
            "<IIII", data, entry_off + 8
        )
        sections.append((virt_addr, virt_size, raw_ptr, raw_size))

    exports: List[str] = []
    if export_rva and export_size:
        exp_off = _rva_to_offset(export_rva, sections)
        if exp_off is not None and exp_off + 40 <= len(data):
            num_names = struct.unpack_from("<I", data, exp_off + 24)[0]
            addr_of_names_rva = struct.unpack_from("<I", data, exp_off + 32)[0]
            names_off = _rva_to_offset(addr_of_names_rva, sections)
            if names_off is not None:
                # Cap iteration defensively against corrupt headers
                limit = min(num_names, 65536)
                for idx in range(limit):
                    ptr_off = names_off + idx * 4
                    if ptr_off + 4 > len(data):
                        break
                    name_rva = struct.unpack_from("<I", data, ptr_off)[0]
                    name_file_off = _rva_to_offset(name_rva, sections)
                    if name_file_off is None:
                        continue
                    sym = _read_c_string(data, name_file_off)
                    if sym:
                        exports.append(sym)

    imports: List[str] = []
    seen_imports: set[str] = set()

    def _record_import(dll_name: Optional[str]) -> None:
        if not dll_name:
            return
        low_dll = dll_name.lower()
        if low_dll not in seen_imports:
            seen_imports.add(low_dll)
            imports.append(dll_name)

    if import_rva and import_size:
        imp_off = _rva_to_offset(import_rva, sections)
        if imp_off is not None:
            for idx in range(4096):
                desc_off = imp_off + idx * 20
                if desc_off + 20 > len(data):
                    break
                orig_ft, ts, fwd, name_rva, first_ft = struct.unpack_from("<IIIII", data, desc_off)
                if orig_ft == 0 and ts == 0 and fwd == 0 and name_rva == 0 and first_ft == 0:
                    break
                if name_rva:
                    name_file_off = _rva_to_offset(name_rva, sections)
                    if name_file_off is not None:
                        _record_import(_read_c_string(data, name_file_off))

    if delay_import_rva and delay_import_size:
        dimp_off = _rva_to_offset(delay_import_rva, sections)
        if dimp_off is not None:
            for idx in range(4096):
                desc_off = dimp_off + idx * 32
                if desc_off + 32 > len(data):
                    break
                fields = struct.unpack_from("<IIIIIIII", data, desc_off)
                if all(f == 0 for f in fields):
                    break
                attrs, dll_name_rva = fields[0], fields[1]
                if (attrs & 1) and dll_name_rva:
                    name_file_off = _rva_to_offset(dll_name_rva, sections)
                    if name_file_off is not None:
                        _record_import(_read_c_string(data, name_file_off))

    return BinaryInfo(format="PE64", valid=True, arch="x86_64", exports=exports, imports=imports)


# Strings every VISE xinput1_4.dll has carried, from the first proxy through v0.9.
# VISE_XINPUT is case-sensitive (it is also the prefix of VISE_XINPUT_NO_BOOTSTRAP).
# vise_xinput_ and vise_core.dll match either case, in ASCII or UTF-16LE.
_VISE_XINPUT_EXACT = b"VISE_XINPUT"
_VISE_XINPUT_EXACT_UTF16 = "VISE_XINPUT".encode("utf-16le")
_VISE_XINPUT_PREFIX = b"vise_xinput_"
_VISE_CORE_DLL = b"vise_core.dll"
XINPUT_ORIG_REL = "xinput1_4_orig.dll"


def _utf16le_ascii(text: str) -> bytes:
    return text.encode("utf-16le")


def is_vise_xinput_bytes(data: bytes) -> bool:
    """True when these bytes are a VISE xinput proxy of any vintage. Non-PE blobs are not."""
    if not data:
        return False
    if _VISE_XINPUT_EXACT in data or _VISE_XINPUT_EXACT_UTF16 in data:
        return True
    lowered = data.lower()
    if _VISE_XINPUT_PREFIX in lowered or _VISE_CORE_DLL in lowered:
        return True
    if _utf16le_ascii("vise_xinput_") in lowered or _utf16le_ascii("vise_core.dll") in lowered:
        return True
    for name in inspect_pe64_bytes(data).exports:
        if name.lower().startswith("vise_xinput_"):
            return True
    return False


def _read_xinput_image(path: Path) -> bytes:
    """Whole file, or CliError. An unreadable image is not safe to chain or to copy onto orig."""
    try:
        size = path.stat().st_size
    except OSError as exc:
        raise CliError(f"Cannot inspect '{path}': {exc.strerror or exc}.") from exc
    if size > MAX_BINARY_INSPECT_BYTES:
        raise CliError(
            f"'{path}' exceeds maximum inspection size ({MAX_BINARY_INSPECT_BYTES} bytes)."
        )
    try:
        return path.read_bytes()
    except OSError as exc:
        raise CliError(f"Cannot read '{path}': {exc.strerror or exc}.") from exc


def is_vise_xinput_binary(path: Path) -> bool:
    """Positive identification of a VISE xinput1_4.dll. Raises CliError if the file cannot be read."""
    return is_vise_xinput_bytes(_read_xinput_image(path))


def _parse_preserved_xinput_orig(data: object) -> Optional[Dict[str, str]]:
    if not isinstance(data, dict):
        return None
    record = data.get("preserved_xinput_orig")
    if not isinstance(record, dict):
        return None
    rel = record.get("path")
    digest = record.get("sha256")
    action = record.get("action")
    if rel != XINPUT_ORIG_REL or not isinstance(digest, str) or not re.fullmatch(r"[0-9a-fA-F]{64}", digest):
        return None
    if action not in ("preserved", "replaced_vise_orig"):
        action = "preserved"
    return {"path": XINPUT_ORIG_REL, "sha256": digest.lower(), "action": str(action)}


def _load_preserved_xinput_orig(target_dir: Path) -> Optional[Dict[str, str]]:
    """Journal entry whose sha256 still matches xinput1_4_orig.dll, newest manifest winning."""
    found: List[Tuple[int, Dict[str, str]]] = []
    for name in (MANIFEST_FILE_NAME, WINDOWS_INSTALL_RECORD):
        path = target_dir / name
        try:
            if not path.is_file() or path.is_symlink():
                continue
            record = _parse_preserved_xinput_orig(json.loads(path.read_text(encoding="utf-8")))
            if record is None:
                continue
            found.append((path.stat().st_mtime_ns, record))
        except (OSError, ValueError, RecursionError):
            continue
    orig = target_dir / XINPUT_ORIG_REL
    try:
        if not orig.is_file() or orig.is_symlink():
            return None
        digest = sha256_file(orig)
    except OSError:
        return None
    matches = [item for item in found if item[1]["sha256"] == digest]
    if not matches:
        return None
    matches.sort(key=lambda item: item[0])
    return matches[-1][1]


def _restore_preserved_xinput_orig(
    target_dir: Path, preserved: Optional[Dict[str, str]], *, kept_proxy: bool
) -> None:
    """Put a journaled orig back only when uninstall removed the VISE proxy and nothing newer replaced it."""
    if kept_proxy or not preserved:
        return
    orig = target_dir / XINPUT_ORIG_REL
    try:
        if not orig.is_file() or orig.is_symlink() or sha256_file(orig) != preserved["sha256"]:
            return
        xinput = ensure_safe_write_target(target_dir, target_dir / "xinput1_4.dll")
        if xinput.is_symlink():
            return
        if not xinput.exists():
            os.replace(orig, xinput)
            return
        if xinput.is_file() and sha256_file(xinput) == preserved["sha256"]:
            orig.unlink()
    except (OSError, CliError):
        return


def inspect_elf64_bytes(data: bytes) -> BinaryInfo:
    if len(data) < 64 or data[:4] != b"\x7fELF":
        return BinaryInfo(
            format="UNKNOWN", valid=False, arch="unknown", error="missing ELF magic"
        )

    ei_class = data[4]
    ei_data = data[5]
    if ei_class != 2:
        return BinaryInfo(
            format="ELF64", valid=False, arch="unknown", error=f"not ELF64 (class={ei_class})"
        )
    if ei_data != 1:
        return BinaryInfo(
            format="ELF64",
            valid=False,
            arch="unknown",
            error=f"not little-endian ELF64 (data={ei_data})",
        )

    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    if e_machine != 62:  # EM_X86_64
        return BinaryInfo(
            format="ELF64",
            valid=False,
            arch=f"machine={e_machine}",
            error=f"not x86_64 ELF64 (e_machine={e_machine})",
        )
    if e_type != 3:  # ET_DYN
        return BinaryInfo(
            format="ELF64",
            valid=False,
            arch="x86_64",
            error=f"not ELF shared object (e_type={e_type}, expected ET_DYN=3)",
        )

    e_phoff, e_shoff = struct.unpack_from("<QQ", data, 32)
    e_phentsize, e_phnum, e_shentsize, e_shnum = struct.unpack_from("<HHHH", data, 54)

    exports: List[str] = []

    # Primary path: parse SHT_DYNSYM (11) section headers
    if e_shoff and e_shnum and e_shentsize >= 64:
        shdrs: List[Tuple[int, int, int, int, int]] = []
        for idx in range(min(e_shnum, 4096)):
            off = e_shoff + idx * e_shentsize
            if off + 64 > len(data):
                break
            sh_type = struct.unpack_from("<I", data, off + 4)[0]
            sh_offset, sh_size = struct.unpack_from("<QQ", data, off + 24)
            sh_link = struct.unpack_from("<I", data, off + 40)[0]
            sh_entsize = struct.unpack_from("<Q", data, off + 56)[0]
            shdrs.append((sh_type, sh_offset, sh_size, sh_link, sh_entsize))

        for sh_type, sh_offset, sh_size, sh_link, sh_entsize in shdrs:
            if sh_type != 11:  # SHT_DYNSYM
                continue
            if sh_link >= len(shdrs):
                continue
            _, str_off, str_size, _, _ = shdrs[sh_link]
            if str_off + str_size > len(data):
                continue
            strtab = data[str_off : str_off + str_size]
            entsize = sh_entsize if sh_entsize >= 24 else 24
            count = min(sh_size // entsize, 65536)
            for s_idx in range(count):
                sym_off = sh_offset + s_idx * entsize
                if sym_off + 24 > len(data):
                    break
                st_name, st_info, _, st_shndx = struct.unpack_from("<IBBH", data, sym_off)
                st_bind = st_info >> 4
                # Defined global (1) or weak (2) symbol
                if st_shndx == 0 or st_bind not in (1, 2):
                    continue
                sym = _read_c_string(strtab, st_name)
                if sym:
                    exports.append(sym)

    # Fallback path: if section headers stripped, walk PT_DYNAMIC
    if not exports and e_phoff and e_phnum and e_phentsize >= 56:
        loads: List[Tuple[int, int, int]] = []  # (p_vaddr, p_offset, p_filesz)
        dyn_off = None
        dyn_size = 0
        for idx in range(min(e_phnum, 1024)):
            off = e_phoff + idx * e_phentsize
            if off + 56 > len(data):
                break
            p_type = struct.unpack_from("<I", data, off)[0]
            p_offset, p_vaddr, _, p_filesz = struct.unpack_from("<QQQQ", data, off + 8)
            if p_type == 1:  # PT_LOAD
                loads.append((p_vaddr, p_offset, p_filesz))
            elif p_type == 2:  # PT_DYNAMIC
                dyn_off = p_offset
                dyn_size = p_filesz

        def vaddr_to_off(vaddr: int) -> Optional[int]:
            for pv, po, pfs in loads:
                if pv <= vaddr < pv + pfs:
                    return po + (vaddr - pv)
            return None

        if dyn_off is not None and dyn_off + dyn_size <= len(data):
            dt_strtab = None
            dt_symtab = None
            dt_strsz = None
            dt_syment = 24
            dt_hash = None
            for off in range(dyn_off, dyn_off + dyn_size - 15, 16):
                d_tag, d_val = struct.unpack_from("<qQ", data, off)
                if d_tag == 0:
                    break
                if d_tag == 5:  # DT_STRTAB
                    dt_strtab = d_val
                elif d_tag == 6:  # DT_SYMTAB
                    dt_symtab = d_val
                elif d_tag == 10:  # DT_STRSZ
                    dt_strsz = d_val
                elif d_tag == 11:  # DT_SYMENT
                    dt_syment = d_val or 24
                elif d_tag == 4:  # DT_HASH
                    dt_hash = d_val

            if dt_strtab is not None and dt_symtab is not None and dt_strsz:
                str_off = vaddr_to_off(dt_strtab)
                sym_off = vaddr_to_off(dt_symtab)
                if str_off is not None and sym_off is not None and str_off + dt_strsz <= len(data):
                    strtab = data[str_off : str_off + dt_strsz]
                    nchain = 0
                    if dt_hash is not None:
                        h_off = vaddr_to_off(dt_hash)
                        if h_off is not None and h_off + 8 <= len(data):
                            _, nchain = struct.unpack_from("<II", data, h_off)
                    if nchain == 0 and str_off > sym_off:
                        nchain = (str_off - sym_off) // dt_syment
                    for s_idx in range(min(nchain, 65536)):
                        cur = sym_off + s_idx * dt_syment
                        if cur + 24 > len(data):
                            break
                        st_name, st_info, _, st_shndx = struct.unpack_from("<IBBH", data, cur)
                        st_bind = st_info >> 4
                        if st_shndx == 0 or st_bind not in (1, 2):
                            continue
                        sym = _read_c_string(strtab, st_name)
                        if sym:
                            exports.append(sym)

    return BinaryInfo(format="ELF64", valid=True, arch="x86_64", exports=exports)


def inspect_binary_file(path: Path) -> BinaryInfo:
    try:
        st = path.stat()
        if st.st_size > MAX_BINARY_INSPECT_BYTES:
            return BinaryInfo(
                format="UNKNOWN",
                valid=False,
                arch="unknown",
                error=f"binary exceeds maximum inspection size ({MAX_BINARY_INSPECT_BYTES} bytes)",
            )
        data = path.read_bytes()
    except OSError as exc:
        return BinaryInfo(format="UNKNOWN", valid=False, arch="unknown", error=str(exc))

    if len(data) == 0:
        return BinaryInfo(
            format="EMPTY",
            valid=False,
            arch="unknown",
            error="zero-byte binary file",
        )
    if data[:2] == b"MZ":
        return inspect_pe64_bytes(data)
    if data[:4] == b"\x7fELF":
        return inspect_elf64_bytes(data)
    return BinaryInfo(
        format="UNKNOWN",
        valid=False,
        arch="unknown",
        error="unrecognized binary magic (expected PE64 'MZ' or ELF64 '\\x7fELF')",
    )


# ---------------------------------------------------------------------------
# Platform Detection
# ---------------------------------------------------------------------------


def detect_platform(
    requested: str,
    target_dir: Optional[Path] = None,
    bundle_paths: Optional[Iterable[str]] = None,
) -> str:
    if requested in ("windows", "linux"):
        return requested

    if target_dir is not None and target_dir.is_dir():
        win_hints = (
            (target_dir / "vise_core.dll").is_file()
            or (target_dir / "xinput1_4.dll").is_file()
            or (target_dir / "xinput1_4.dll.off").is_file()
            or (target_dir / "victory.exe").is_file()
            or any(target_dir.glob("*.exe"))
            or any((target_dir / "plugins").glob("*.asi"))
        )
        linux_hints = (
            (target_dir / "libvise_core.so").is_file()
            or any(_is_linux_runner_bin(entry) for entry in _runner_dir_entries(target_dir))
            or any((target_dir / "plugins").glob("*.so"))
        )
        if win_hints and not linux_hints:
            return "windows"
        if linux_hints and not win_hints:
            return "linux"

    if bundle_paths is not None:
        paths = list(bundle_paths)
        has_win = any(
            p.lower() in ("vise_core.dll", "xinput1_4.dll") or p.lower().endswith(".asi")
            for p in paths
        )
        has_linux = any(
            p == "libvise_core.so" or p.endswith(".so")
            for p in paths
        )
        if has_win and not has_linux:
            return "windows"
        if has_linux and not has_win:
            return "linux"

    return "windows" if os.name == "nt" else "linux"


# ---------------------------------------------------------------------------
# vise.log Parser & Actionable Fix Recommendations
# ---------------------------------------------------------------------------

RE_BOOTSTRAP = re.compile(
    r"^(?:\[INFO\]\s+)?(?:vise_core|libvise_core\.so)\s+bootstrap started;\s+root=(.+)$"
)
RE_MATCHED_IMAGE = re.compile(
    r"matched target image(?:\s+via\s+/proc/self/maps)?:\s*"
    r"build='([^']+)'\s+executable='([^']+)'\s+base=(0x[0-9A-Fa-f]+)"
    r"(?:\s+image_size=(\d+))?(?:\s+coff_timestamp=(0x[0-9A-Fa-f]+))?"
)
RE_NATIVE_VERIFY = re.compile(
    r"live native handler verification:\s*verified=(\d+),\s*skipped=(\d+)"
)
RE_NATIVE_DISCOVERY = re.compile(
    r"live native discovery complete:\s*named=(\d+),\s*pdata_total=(\d+),\s*total_registered=(\d+)"
)
RE_NATIVE_REGISTRY = re.compile(r"native registry attached to core\s*\(count=(\d+)\)")
RE_LOADED_PLUGIN = re.compile(r"loaded plugin\s+'([^']+)'")
RE_PLUGIN_SUMMARY = re.compile(
    r"plugin directory load complete:\s*loaded=(\d+),\s*failed=(\d+)"
)
RE_LUAU_WATCH_ACTIVE = re.compile(r"luau directory watch active:\s*'([^']+)'")
RE_LUAU_WATCH_SKIPPED = re.compile(r"luau directory watch skipped;\s*(.+)")
RE_HOOK_INSTALLED = re.compile(
    r"script-thread inline hook installed at\s+(0x[0-9A-Fa-f]+)\s*"
    r"\(rva=(0x[0-9A-Fa-f]+),\s*patch_len=(\d+)\)"
)
RE_HOOK_SKIPPED = re.compile(r"script-thread inline hook skipped\s*\((.+)\)")
RE_HOOK_UNINSTALLED = re.compile(r"script-thread inline hook uninstalled")
RE_OVERLAY_STATUS = re.compile(r"DX12 ImGui overlay\s+(.+)")


def suggest_fix_for_log_line(level: str, message: str) -> str:
    low = message.lower()
    if "vicehook compatibility overlay draw skipped" in low or (
        "enable_overlay=false" in low and ("vicehook" in low or "kerosene" in low)
    ):
        return (
            "Set enable_overlay = true in vise.ini so ViceHook plugins (such as Kerosene) can render."
        )
    if "menu open but vicehook" in low and "overlay" in low:
        return (
            "Set enable_overlay = true in vise.ini so ViceHook plugins (such as Kerosene) can render."
        )
    if "vise.ini" in low or "config" in low:
        return "Check vise.ini syntax/keys or regenerate a clean config with 'vise-manage install --force-config'."
    if "script-thread inline hook skipped" in low:
        return (
            "Verify runner W^X/SELinux permissions and ensure nothing else patched RVA 0x03DE2550; "
            "VISE fell back to its worker tick loop."
        )
    if "luau directory watch skipped" in low:
        return "Create the scripts/ directory as a regular folder (not a symlink) and ensure enable_luau_watch = true."
    if "profile" in low or "native map" in low:
        return "Verify profiles/1.0.2.1.json and profiles/natives.1.0.2.1.json or reinstall profiles via 'vise-manage install'."
    if "vise_plugin_init" in low or "abi" in low or "plugin" in low or "failed to load" in low:
        return (
            "Rebuild the failing plugin against VISE C ABI 1.1 or temporarily disable it with "
            "'vise-manage plugins disable <name> --target <runner_dir>'."
        )
    if "1.0.2.1" in low:
        return "Verify profiles/1.0.2.1.json and profiles/natives.1.0.2.1.json or reinstall profiles via 'vise-manage install'."
    if "vise_linux_skip_tls_check" in low:
        return "Unset VISE_LINUX_SKIP_TLS_CHECK unless your Linux runner uses a non-standard %gs TLS layout."
    if "overlay" in low or "dx12" in low:
        return "Set enable_overlay = false in vise.ini to disable the DX12 ImGui overlay."
    if level == "ERROR":
        return "Inspect vise.log around this error and verify installed core binaries, plugins, and profiles."
    return "Review this warning in vise.log to confirm it is expected for your runner setup."


def parse_vise_log(path: Path) -> Dict[str, Any]:
    info: Dict[str, Any] = {
        "exists": path.is_file(),
        "path": str(path),
        "line_count": 0,
        "bootstrap_root": None,
        "matched_image": None,
        "verified_natives": None,
        "skipped_natives": None,
        "pdata_natives": None,
        "total_registered_natives": None,
        "loaded_plugins": [],
        "plugin_load_counts": None,
        "luau_watch": {"status": "not_observed", "path": None, "detail": None},
        "script_thread_hook": {
            "status": "not_observed",
            "address": None,
            "rva": None,
            "patch_len": None,
            "detail": None,
        },
        "overlay_status": None,
        "vicehook_overlay_hidden": False,
        "warnings": [],
        "errors": [],
    }
    if not path.is_file():
        return info

    text = path.read_text(encoding="utf-8", errors="replace")
    lines = text.splitlines()
    info["line_count"] = len(lines)

    for idx, raw_line in enumerate(lines, start=1):
        line = raw_line.strip()
        if not line:
            continue

        level = "INFO"
        body = line
        m_lvl = re.match(r"^\[(TRACE|DEBUG|INFO|WARN|ERROR)\]\s*(.*)$", line)
        if m_lvl:
            level = m_lvl.group(1)
            body = m_lvl.group(2)

        if level == "ERROR":
            info["errors"].append(
                {
                    "line": idx,
                    "message": body,
                    "fix": suggest_fix_for_log_line("ERROR", body),
                }
            )
        elif level == "WARN":
            info["warnings"].append(
                {
                    "line": idx,
                    "message": body,
                    "fix": suggest_fix_for_log_line("WARN", body),
                }
            )

        m = RE_BOOTSTRAP.match(line)
        if m:
            info["bootstrap_root"] = m.group(1).strip()
            continue

        m = RE_MATCHED_IMAGE.search(body)
        if m:
            info["matched_image"] = {
                "build": m.group(1),
                "executable": m.group(2),
                "base": m.group(3),
                "image_size": int(m.group(4)) if m.group(4) else None,
                "coff_timestamp": m.group(5),
            }
            continue

        m = RE_NATIVE_VERIFY.search(body)
        if m:
            info["verified_natives"] = int(m.group(1))
            info["skipped_natives"] = int(m.group(2))
            continue

        m = RE_NATIVE_DISCOVERY.search(body)
        if m:
            info["pdata_natives"] = int(m.group(2))
            info["total_registered_natives"] = int(m.group(3))
            if info["verified_natives"] is None:
                info["verified_natives"] = int(m.group(1))
            continue

        m = RE_NATIVE_REGISTRY.search(body)
        if m and info["total_registered_natives"] is None:
            info["total_registered_natives"] = int(m.group(1))
            continue

        m = RE_LOADED_PLUGIN.search(body)
        if m:
            plugin_name = m.group(1)
            if plugin_name not in info["loaded_plugins"]:
                info["loaded_plugins"].append(plugin_name)
            continue

        m = RE_PLUGIN_SUMMARY.search(body)
        if m:
            info["plugin_load_counts"] = {
                "loaded": int(m.group(1)),
                "failed": int(m.group(2)),
            }
            continue

        m = RE_LUAU_WATCH_ACTIVE.search(body)
        if m:
            info["luau_watch"] = {"status": "active", "path": m.group(1), "detail": None}
            continue

        m = RE_LUAU_WATCH_SKIPPED.search(body)
        if m:
            info["luau_watch"] = {"status": "skipped", "path": None, "detail": m.group(1)}
            continue

        m = RE_HOOK_INSTALLED.search(body)
        if m:
            info["script_thread_hook"] = {
                "status": "installed",
                "address": m.group(1),
                "rva": m.group(2),
                "patch_len": int(m.group(3)),
                "detail": None,
            }
            continue

        m = RE_HOOK_SKIPPED.search(body)
        if m:
            info["script_thread_hook"] = {
                "status": "skipped",
                "address": None,
                "rva": None,
                "patch_len": None,
                "detail": m.group(1),
            }
            continue

        if RE_HOOK_UNINSTALLED.search(body):
            if info["script_thread_hook"]["status"] == "not_observed":
                info["script_thread_hook"]["status"] = "uninstalled"
            else:
                info["script_thread_hook"]["detail"] = "cleanly uninstalled on exit"
            continue

        m = RE_OVERLAY_STATUS.search(body)
        if m:
            info["overlay_status"] = m.group(1)

    low_text = text.lower()
    hidden_warn = "vicehook compatibility overlay draw skipped" in low_text
    hidden_phrase = (
        "enable_overlay=false" in low_text
        and "menu open but vicehook's overlay isn't showing" in low_text
    )
    info["vicehook_overlay_hidden"] = hidden_warn or hidden_phrase

    return info


LOG_TAIL_BYTES = 64 * 1024
RE_LOG_RUNTIME_FAULT = re.compile(r"\[ERROR\]|\b(?:SEH|fault(?:ed|s)?|exception|unhandled)\b", re.IGNORECASE)


def scan_vise_log_runtime_faults(path: Path) -> Dict[str, Any]:
    """Tail-scan vise.log for runtime fault lines. Missing logs are non-fatal."""
    info: Dict[str, Any] = {
        "exists": path.is_file(),
        "path": str(path),
        "scanned_bytes": 0,
        "fault_count": 0,
        "last_snippet": None,
    }
    if not path.is_file():
        return info
    try:
        size = path.stat().st_size
        with path.open("rb") as fh:
            if size > LOG_TAIL_BYTES:
                fh.seek(size - LOG_TAIL_BYTES)
            raw = fh.read(LOG_TAIL_BYTES)
        if size > LOG_TAIL_BYTES:
            nl = raw.find(b"\n")
            if nl != -1:
                raw = raw[nl + 1 :]
        info["scanned_bytes"] = len(raw)
        text = raw.decode("utf-8", errors="replace")
    except OSError as exc:
        info["error"] = str(exc)
        return info

    last: Optional[str] = None
    count = 0
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if line and RE_LOG_RUNTIME_FAULT.search(line):
            count += 1
            last = line
    info["fault_count"] = count
    if last is not None and len(last) > 180:
        last = last[:177] + "..."
    info["last_snippet"] = last
    return info


# ---------------------------------------------------------------------------
# Bundle Loading (Directory, ZIP, TAR.GZ) & Safe Installer
# ---------------------------------------------------------------------------


def _strip_single_top_dir(entries: Dict[str, bytes]) -> Dict[str, bytes]:
    """Strip a single wrapper folder like 'VISE-Runner-Bundle-0.1.0-windows-x64/' if present."""
    if not entries:
        return entries
    first_segments = {rel.split("/", 1)[0] for rel in entries}
    if len(first_segments) == 1 and all("/" in rel for rel in entries):
        top = next(iter(first_segments))
        if top.lower() not in ("plugins", "profiles", "scripts", "licenses"):
            prefix = top + "/"
            return {rel[len(prefix) :]: data for rel, data in entries.items()}
    return entries


def _read_bounded_stream(
    stream: Any,
    max_entry_bytes: int,
    remaining_total_bytes: int,
    entry_label: str,
) -> bytes:
    limit = min(max_entry_bytes, remaining_total_bytes)
    chunks: List[bytes] = []
    read_total = 0
    while True:
        chunk = stream.read(min(65536, limit - read_total + 1))
        if not chunk:
            break
        read_total += len(chunk)
        if read_total > max_entry_bytes:
            raise CliError(
                f"Bundle entry '{entry_label}' exceeds maximum allowed size ({max_entry_bytes} bytes)."
            )
        if read_total > remaining_total_bytes:
            raise CliError(
                f"Bundle total uncompressed size exceeds maximum allowed limit ({MAX_BUNDLE_TOTAL_BYTES} bytes)."
            )
        chunks.append(chunk)
    return b"".join(chunks)


def _record_bundle_entry(
    entries: Dict[str, bytes],
    seen_lower: Dict[str, str],
    rel: str,
    payload: bytes,
    source_label: str,
) -> None:
    if len(entries) >= MAX_BUNDLE_FILES:
        raise CliError(
            f"{source_label} exceeds maximum allowed file count ({MAX_BUNDLE_FILES})."
        )
    low = rel.lower()
    if low in seen_lower:
        raise CliError(
            f"Duplicate or case-colliding entry in {source_label}: "
            f"'{rel}' conflicts with '{seen_lower[low]}'."
        )
    seen_lower[low] = rel
    entries[rel] = payload


def load_bundle_from_zip(zip_path: Path) -> Dict[str, bytes]:
    entries: Dict[str, bytes] = {}
    seen_lower: Dict[str, str] = {}
    total_bytes = 0
    try:
        with zipfile.ZipFile(zip_path, "r") as zf:
            for info in zf.infolist():
                if info.is_dir():
                    continue
                # Reject symlinks and special Unix file types stored in ZIP external_attr
                unix_mode = (info.external_attr >> 16) & 0xFFFF
                if stat.S_ISLNK(unix_mode):
                    raise CliError(f"Unsafe symlink entry in ZIP archive: '{info.filename}'")
                if (
                    stat.S_ISFIFO(unix_mode)
                    or stat.S_ISCHR(unix_mode)
                    or stat.S_ISBLK(unix_mode)
                    or stat.S_ISSOCK(unix_mode)
                ):
                    raise CliError(f"Unsafe special file entry in ZIP archive: '{info.filename}'")
                rel = normalize_archive_relpath(info.filename)
                if rel is None:
                    raise CliError(
                        f"Unsafe entry in ZIP archive (path traversal, an absolute path, or a name "
                        f"Windows cannot store): '{info.filename}'"
                    )
                if info.file_size > MAX_BUNDLE_ENTRY_BYTES:
                    raise CliError(
                        f"Bundle entry '{info.filename}' exceeds maximum allowed size ({MAX_BUNDLE_ENTRY_BYTES} bytes)."
                    )
                with zf.open(info, "r") as fh:
                    payload = _read_bounded_stream(
                        fh,
                        MAX_BUNDLE_ENTRY_BYTES,
                        MAX_BUNDLE_TOTAL_BYTES - total_bytes,
                        info.filename,
                    )
                total_bytes += len(payload)
                _record_bundle_entry(entries, seen_lower, rel, payload, "ZIP archive")
    except CliError:
        raise
    except (zipfile.BadZipFile, zipfile.LargeZipFile, zlib.error, EOFError, OSError) as exc:
        raise CliError(f"Failed to read ZIP bundle '{zip_path}': {exc}") from exc
    return _strip_single_top_dir(entries)


def load_bundle_from_tar(tar_path: Path) -> Dict[str, bytes]:
    entries: Dict[str, bytes] = {}
    seen_lower: Dict[str, str] = {}
    total_bytes = 0
    try:
        with tarfile.open(tar_path, "r:*") as tf:
            for member in tf.getmembers():
                if member.isdir():
                    continue
                if member.issym() or member.islnk():
                    raise CliError(f"Unsafe link entry in tar archive: '{member.name}'")
                if member.isdev() or member.isfifo() or member.ischr() or member.isblk():
                    raise CliError(f"Unsafe special file entry in tar archive: '{member.name}'")
                if not member.isfile():
                    continue
                rel = normalize_archive_relpath(member.name)
                if rel is None:
                    raise CliError(
                        f"Unsafe entry in tar archive (path traversal, an absolute path, or a name "
                        f"Windows cannot store): '{member.name}'"
                    )
                if member.size > MAX_BUNDLE_ENTRY_BYTES:
                    raise CliError(
                        f"Bundle entry '{member.name}' exceeds maximum allowed size ({MAX_BUNDLE_ENTRY_BYTES} bytes)."
                    )
                fh = tf.extractfile(member)
                if fh is None:
                    continue
                with fh:
                    payload = _read_bounded_stream(
                        fh,
                        MAX_BUNDLE_ENTRY_BYTES,
                        MAX_BUNDLE_TOTAL_BYTES - total_bytes,
                        member.name,
                    )
                total_bytes += len(payload)
                _record_bundle_entry(entries, seen_lower, rel, payload, "tar archive")
    except CliError:
        raise
    except (tarfile.TarError, EOFError, OSError) as exc:
        raise CliError(f"Failed to read tar bundle '{tar_path}': {exc}") from exc
    return _strip_single_top_dir(entries)


def load_bundle_from_dir(dir_path: Path) -> Dict[str, bytes]:
    entries: Dict[str, bytes] = {}
    seen_lower: Dict[str, str] = {}
    total_bytes = 0
    root = dir_path.resolve()
    try:
        for item in sorted(root.rglob("*")):
            if item.is_symlink():
                raise CliError(f"Refusing to read symlink from bundle directory: '{item}'")
            if not item.is_file():
                continue
            rel = item.relative_to(root).as_posix()
            norm = normalize_archive_relpath(rel)
            if norm is None:
                raise CliError(f"Unsafe path in bundle directory: '{rel}'")
            size = item.stat().st_size
            if size > MAX_BUNDLE_ENTRY_BYTES:
                raise CliError(
                    f"Bundle entry '{rel}' exceeds maximum allowed size ({MAX_BUNDLE_ENTRY_BYTES} bytes)."
                )
            if total_bytes + size > MAX_BUNDLE_TOTAL_BYTES:
                raise CliError(
                    f"Bundle total uncompressed size exceeds maximum allowed limit ({MAX_BUNDLE_TOTAL_BYTES} bytes)."
                )
            payload = item.read_bytes()
            total_bytes += len(payload)
            _record_bundle_entry(entries, seen_lower, norm, payload, "bundle directory")
    except CliError:
        raise
    except OSError as exc:
        raise CliError(f"Failed to read bundle directory '{dir_path}': {exc}") from exc
    return _strip_single_top_dir(entries)


def discover_default_bundle(platform: str) -> Dict[str, bytes]:
    """Auto-discover a built bundle or repo build tree when --bundle is omitted."""
    repo_root = Path(__file__).resolve().parent.parent
    entries: Dict[str, bytes] = {}

    # An extracted release carries its own CLI. Never infer a bundle from an
    # installed runner's tools directory, which may contain unrelated mods.
    if Path(__file__).parent.name == "tools":
        if (repo_root / "vise-bundle.json").is_file() and (repo_root / "SHA256SUMS.txt").is_file():
            return load_bundle_from_dir(repo_root)
        raise CliError("Pass --bundle or run the CLI from a freshly extracted runner bundle.")

    # 1. Prefer packaged runner bundle archive if present under build*/dist/
    dist_patterns = (
        ["VISE-Runner-Bundle-*-windows-x64.zip"]
        if platform == "windows"
        else ["VISE-Linux-Runner-Bundle-*-linux-x64.tar.gz"]
    )
    for build_candidate in ("build", "build/luau-x64", "build-linux", "build-release"):
        dist_dir = repo_root / build_candidate / "dist"
        if not dist_dir.is_dir():
            continue
        for pat in dist_patterns:
            matches = sorted(dist_dir.glob(pat))
            if matches:
                archive = matches[-1]
                if archive.suffix == ".zip":
                    return load_bundle_from_zip(archive)
                return load_bundle_from_tar(archive)

    # 2. Otherwise assemble from build tree + repo profiles/
    if platform == "windows":
        search_roots = [
            repo_root / "build",
            repo_root / "build" / "luau-x64",
            repo_root / "build-release",
        ]
        for bdir in search_roots:
            for cfg in ("Release", "Debug"):
                core_dll = bdir / "core" / cfg / "vise_core.dll"
                if not core_dll.is_file():
                    continue
                entries["vise_core.dll"] = core_dll.read_bytes()
                proxy_dll = bdir / "adapters" / "xinput1_4" / cfg / "xinput1_4.dll"
                if proxy_dll.is_file():
                    entries["xinput1_4.dll"] = proxy_dll.read_bytes()
                for vh_cand in (
                    bdir / "compat" / cfg / "ViceHook.dll",
                    bdir / "compat" / "ViceHook.dll",
                    bdir / "compat" / "vicehook" / cfg / "ViceHook.dll",
                ):
                    if vh_cand.is_file():
                        entries["ViceHook.dll"] = vh_cand.read_bytes()
                        break
                for plugin_rel, sub in (
                    ("plugins/vise-menu.asi", Path("plugins/vise-menu") / cfg / "vise-menu.asi"),
                    ("plugins/vise-vfs.asi", Path("plugins/vise-vfs") / cfg / "vise-vfs.asi"),
                    ("plugins/vise-mnk.asi", Path("plugins/vise-mnk") / cfg / "vise-mnk.asi"),
                    ("plugins/vise-textures.asi", Path("plugins/vise-textures") / cfg / "vise-textures.asi"),
                    ("plugins/vise-luau.asi", Path("plugins/luau") / cfg / "vise-luau.asi"),
                    ("plugins/hello.asi", Path("plugins/hello-asi") / cfg / "hello.asi"),
                ):
                    p = bdir / sub
                    if p.is_file():
                        entries[plugin_rel] = p.read_bytes()
                break
            if "vise_core.dll" in entries:
                break
    else:
        for bdir in (repo_root / "build-linux", repo_root / "build"):
            core_so = bdir / "adapters" / "linux_preload" / "libvise_core.so"
            if not core_so.is_file():
                continue
            entries["libvise_core.so"] = core_so.read_bytes()
            luau_so = bdir / "plugins" / "luau" / "libvise-luau.so"
            if luau_so.is_file():
                entries["plugins/libvise-luau.so"] = luau_so.read_bytes()
            for cand in (
                bdir / "plugins" / "hello-asi" / "hello.so",
                bdir / "plugins" / "hello-asi" / "libhello.so",
            ):
                if cand.is_file():
                    entries["plugins/hello.so"] = cand.read_bytes()
                    break
            break

    if ("vise_core.dll" if platform == "windows" else "libvise_core.so") not in entries:
        names = ("build", "build/luau-x64", "build-release") if platform == "windows" else ("build-linux", "build")
        raise CliError(
            f"No --bundle provided and no {platform} VISE build or runner bundle archive was found under: "
            + ", ".join(str(repo_root / n) for n in names)
            + ". Build VISE first or pass --bundle <dir_or_zip_or_tar.gz>."
        )

    # Always pull profiles from repo if present
    profiles_dir = repo_root / "profiles"
    if profiles_dir.is_dir():
        for prof_name in ("1.0.2.1.json", "natives.1.0.2.1.json"):
            p = profiles_dir / prof_name
            if p.is_file():
                entries[f"profiles/{prof_name}"] = p.read_bytes()

    return entries


def load_bundle_entries(bundle_arg: Optional[str], platform_hint: str) -> Dict[str, bytes]:
    if not bundle_arg:
        return discover_default_bundle(platform_hint)

    bundle_path = Path(bundle_arg)
    if not bundle_path.exists():
        raise CliError(f"Bundle path does not exist: '{bundle_path}'")
    if bundle_path.is_dir():
        return load_bundle_from_dir(bundle_path)
    low_name = bundle_path.name.lower()
    if low_name.endswith(".zip"):
        return load_bundle_from_zip(bundle_path)
    if low_name.endswith((".tar.gz", ".tgz", ".tar", ".tar.xz", ".tar.bz2")):
        return load_bundle_from_tar(bundle_path)
    raise CliError(
        f"Unsupported bundle format '{bundle_path}'. Expected a directory, .zip, or .tar.gz archive."
    )


# Official menu locale packs shipped in the bundle. Matched case-insensitively.
# A custom JSON, a nested path, or ".." is not an installable VISE file.
_OFFICIAL_LOCALE_FILES = frozenset({
    "plugins/locales/de.json",
    "plugins/locales/es.json",
    "plugins/locales/fr.json",
    "plugins/locales/ko-kr.json",
    "plugins/locales/pt-br.json",
    "plugins/locales/ru.json",
    "plugins/locales/tr.json",
    "plugins/locales/vi.json",
    "plugins/locales/zh-tw.json",
    "plugins/locales/readme.txt",
})

# Packs that players had already added by hand before VISE shipped them.
_FORMER_COMMUNITY_LOCALES = frozenset({
    "plugins/locales/ko-kr.json",
    "plugins/locales/vi.json",
})


def _is_official_locale_pack(rel: str) -> bool:
    """True only for a bundled plugins/locales pack. Rejects traversal and nested paths."""
    if not rel or "\\" in rel or "\x00" in rel or rel.startswith("/"):
        return False
    parts = rel.split("/")
    if any(part in ("", ".", "..") for part in parts):
        return False
    return rel.lower() in _OFFICIAL_LOCALE_FILES


def _is_installable_vise_file(rel: str, platform: str) -> bool:
    """Strict allowlist of VISE runtime files so install NEVER touches user save files or runner binaries."""
    low = rel.lower()
    if low in ("vise.ini", "vise-bundle.json") or _is_official_locale_pack(rel):
        return True
    if platform == "windows":
        if low in ("vise_core.dll", "xinput1_4.dll", "vicehook.dll", "vicehook.ini"):
            return True
        if low.startswith("plugins/") and rel.count("/") == 1 and low.endswith(".asi"):
            return True
    else:
        if rel == "libvise_core.so":
            return True
        if low in ("run-with-vise.sh", "readme-linux.txt"):
            return True
        if rel.startswith("plugins/") and rel.count("/") == 1 and rel.endswith(".so"):
            return True

    if low.startswith("profiles/") and rel.count("/") == 1 and low.endswith(".json"):
        return True
    if low in (
        "scripts/examples/game_ui_quadrants.png",
        "scripts/examples/game_ui_demo/icon.png",
        "scripts/examples/game_ui_demo/wallpaper.png",
        "scripts/examples/game_ui_demo/wallpaper_blurred.png",
        "scripts/examples/game_ui_demo/click.wav",
    ):
        return True
    if low.endswith(".png") and low.rpartition("/")[0] in ("scripts/lib", "scripts/examples/ui_kit_examples"):
        return True
    if low.startswith("scripts/") and low.endswith(".luau") and "/.disabled/" not in low:
        return True
    return False


def _vise_ini_backup(target_dir: Path, data: Optional[bytes] = None) -> Path:
    """First free vise.ini.bak-<YYYYmmdd-HHMMSS>[-N]; with data, also creates it holding data.

    Creation is exclusive ("xb"), so a backup another install made first is never replaced:
    a name that turns out to be taken moves on to the next -N.
    """
    base = target_dir / f"vise.ini.bak-{time.strftime('%Y%m%d-%H%M%S')}"
    candidate = base
    counter = 2
    while True:
        if not (candidate.exists() or candidate.is_symlink()):
            if data is None:
                return candidate
            try:
                with open(candidate, "xb") as fh:
                    fh.write(data)
                return candidate
            except FileExistsError:
                pass
        candidate = base.with_name(f"{base.name}-{counter}")
        counter += 1


def _verify_bundle_checksums(entries: Dict[str, bytes], platform: str) -> Optional[int]:
    """Verify raw payloads before config normalization or destination remapping."""
    name = next((key for key in entries if key.lower() == "sha256sums.txt"), None)
    if name is None:
        return None
    checked = set()
    try:
        lines = entries[name].decode("utf-8-sig").splitlines()
    except UnicodeDecodeError as exc:
        raise CliError(f"{name} must be UTF-8.") from exc
    for number, line in enumerate(lines, 1):
        if not line.strip():
            continue
        match = re.fullmatch(r"([0-9a-fA-F]{64}) [ *](.+)", line)
        rel = normalize_archive_relpath(match[2]) if match else None
        if not match or not rel or rel == name:
            raise CliError(f"Invalid {name} entry on line {number}.")
        if rel in checked:
            raise CliError(f"Duplicate {name} entry for '{rel}'.")
        if rel not in entries:
            raise CliError(f"{name} references missing bundle file '{rel}'.")
        if sha256_bytes(entries[rel]) != match[1].lower():
            raise CliError(f"SHA-256 mismatch for '{rel}' in {name}.")
        checked.add(rel)
    for rel in entries:
        if _is_installable_vise_file(rel, platform) and rel not in checked:
            raise CliError(f"{name} has no checksum for '{rel}'.")
    return len(checked)


def _atomic_write(dest: Path, data: bytes, *, executable: bool = False) -> None:
    """Replace only after the new contents and permissions are ready."""
    fh = tempfile.NamedTemporaryFile(dir=dest.parent, prefix=".vise-new-", delete=False)
    tmp = Path(fh.name)
    try:
        with fh:
            fh.write(data)
        if os.name != "nt":
            if executable:
                tmp.chmod(0o755)
            elif dest.is_file():
                shutil.copymode(dest, tmp)
        os.replace(tmp, dest)
    finally:
        tmp.unlink(missing_ok=True)


def _apply_install(target: Path, writes: List[Tuple[Path, Optional[bytes], bool]]) -> None:
    """Snapshot changed files beside their destinations. Commit the manifest last."""
    snapshots: Dict[Path, Optional[Path]] = {}
    committed: List[Path] = []
    interrupted = False

    # Ctrl+C can arrive after os.replace succeeds but before the journal records it.
    # Defer cancellation to file boundaries and let rollback finish uninterrupted.
    def request_cancel(_signum: int, _frame: Any) -> None:
        nonlocal interrupted
        interrupted = True

    handle_interrupt = (threading.current_thread() is threading.main_thread()
                        and signal.getsignal(signal.SIGINT) is signal.default_int_handler)
    if handle_interrupt:
        signal.signal(signal.SIGINT, request_cancel)
    try:
        for dest, _, _ in writes:
            if interrupted:
                raise CliError("cancelled by user")
            ensure_safe_write_target(target, dest)
            dest.parent.mkdir(parents=True, exist_ok=True)
            snapshots[dest] = None
            if dest.exists():
                with tempfile.NamedTemporaryFile(dir=dest.parent, prefix=".vise-old-", delete=False) as fh:
                    backup = Path(fh.name)
                snapshots[dest] = backup
                shutil.copy2(dest, backup)
        for dest, payload, executable in writes:
            if interrupted:
                raise CliError("cancelled by user")
            ensure_safe_write_target(target, dest)
            if payload is None:
                dest.unlink()
            else:
                _atomic_write(dest, payload, executable=executable)
            committed.append(dest)
        if interrupted:
            raise CliError("cancelled by user")
    except (OSError, CliError, KeyboardInterrupt) as exc:
        failures = []
        for dest in reversed(committed):
            backup = snapshots[dest]
            try:
                ensure_safe_write_target(target, dest)
                if backup is None:
                    dest.unlink(missing_ok=True)
                else:
                    os.replace(backup, dest)
            except (OSError, CliError) as error:
                snapshots.pop(dest)  # Keep the recovery copy for manual restoration.
                recovery = f"original saved at {backup}" if backup else "new file remains"
                failures.append(f"{dest} ({recovery}): {error}")
        status = "Rollback incomplete: " + "; ".join(failures) if failures else "No runtime changes retained."
        reason = "cancelled by user" if isinstance(exc, KeyboardInterrupt) else str(exc)
        raise CliError(f"Install failed: {reason}. {status}") from exc
    finally:
        if handle_interrupt:
            signal.signal(signal.SIGINT, signal.default_int_handler)
        for backup in snapshots.values():
            if backup is not None:
                try:
                    backup.unlink(missing_ok=True)
                except OSError as cleanup_error:
                    print(f"Warning: could not remove snapshot {backup}: {cleanup_error}", file=sys.stderr)


def _latest_install_record(target: Path, platform: str) -> Path:
    """The CLI and the one-click installer each commit their own manifest last."""
    cli = target / MANIFEST_FILE_NAME
    if platform == "windows":
        other = target / WINDOWS_INSTALL_RECORD
        if other.is_file() and (not cli.is_file() or other.stat().st_mtime_ns > cli.stat().st_mtime_ns):
            return other
    return cli


def _manifest_hashes(path: Path, platform: str) -> Tuple[Dict[str, str], List[str]]:
    """Keep unambiguous records for upgrades, but never certify a partial manifest."""
    data = json.loads(path.read_text(encoding="utf-8"))
    one_click = path.name == WINDOWS_INSTALL_RECORD and platform == "windows"
    schema = "vise.installer_manifest.v1" if one_click else MANIFEST_SCHEMA
    if not isinstance(data, dict) or data.get("schema") != schema:
        raise ValueError("unrecognized install manifest schema")
    if one_click:
        recorded = data.get("file_hashes")
        if not isinstance(recorded, dict):
            raise ValueError("missing one-click file hashes")
        data = {"platform": "windows", "files": [
            {"path": name, "sha256": digest} for name, digest in recorded.items()
        ]}
    if data.get("platform") != platform:
        raise ValueError(f"install manifest does not describe a {platform} runner")
    if not isinstance(data.get("files"), list) or not data["files"]:
        raise ValueError("empty or missing 'files' list")

    hashes: Dict[str, str] = {}
    seen: Dict[str, str] = {}
    errors: List[str] = []
    for index, row in enumerate(data["files"], 1):
        rel = row.get("path") if isinstance(row, dict) else None
        extra = one_click and isinstance(rel, str) and re.fullmatch(
            r"(?:tools/[^/]+\.(?:py|ps1|sh|json)|mods/(?:stream/)?README\.txt|plugins/\.disabled/[^/]+\.asi)",
            rel, re.IGNORECASE,
        )
        if (not isinstance(rel, str) or normalize_archive_relpath(rel) != rel
                or not (extra or _is_installable_vise_file(rel, platform))):
            errors.append(f"invalid file path at entry {index}")
            continue
        key = rel.lower() if platform == "windows" else rel
        if key in seen:
            errors.append(f"duplicate file '{rel}'")
            hashes.pop(seen[key], None)
            continue
        seen[key] = rel
        digest = row.get("sha256")
        if not isinstance(digest, str) or not re.fullmatch(r"[a-fA-F0-9]{64}", digest):
            errors.append(f"invalid SHA-256 for '{rel}'")
            continue
        hashes[rel] = digest.lower()
    core = "vise_core.dll" if platform == "windows" else "libvise_core.so"
    if core not in hashes:
        errors.append(f"missing valid core entry '{core}'")
    return hashes, errors


def _install_rel(target_dir: Path, rel: str) -> str:
    """Map logical manifest names to the current proxy, plugin or script location."""
    if rel == "xinput1_4.dll" and not (target_dir / rel).exists():
        if (target_dir / "xinput1_4.dll.off").is_file():
            return "xinput1_4.dll.off"
    folder, _, name = rel.partition("/")
    if folder.lower() in ("plugins", "scripts") and name and "/" not in name:
        disabled = f"{folder}/.disabled/{name}"
        if (target_dir / disabled).is_file() and not (target_dir / rel).exists():
            return disabled
    return rel


def _pre_vise_backup_path(target_dir: Path, source: Path, digest: str) -> Path:
    """<source>.pre-vise.bak[-N]: the first name that is free or already holds data."""
    base = source.with_name(f"{source.name}.pre-vise.bak")
    candidate = base
    counter = 2
    while True:
        ensure_safe_write_target(target_dir, candidate)
        if not candidate.exists() or (candidate.is_file() and sha256_file(candidate) == digest):
            return candidate
        candidate = base.with_name(f"{base.name}-{counter}")
        counter += 1


def _newest_pre_vise_backup(dest: Path) -> Optional[Path]:
    pattern = re.compile(re.escape(f"{dest.name}.pre-vise.bak") + r"(?:-(\d+))?")
    found: List[Tuple[int, Path]] = []
    if dest.parent.is_dir():
        for path in dest.parent.iterdir():
            match = pattern.fullmatch(path.name)
            if match and path.is_file() and not path.is_symlink():
                found.append((int(match.group(1) or 1), path))
    return max(found)[1] if found else None


def _recorded_install_hashes(target_dir: Path) -> Dict[str, str]:
    """Both installers' records, the newer one winning where they overlap, as Install-VISE.cmd reads them."""
    records: List[Tuple[int, Dict[str, str]]] = []
    for name, platforms in ((MANIFEST_FILE_NAME, ("windows", "linux")), (WINDOWS_INSTALL_RECORD, ("windows",))):
        path = ensure_safe_write_target(target_dir, target_dir / name)
        for platform in platforms:
            try:
                records.append((path.stat().st_mtime_ns, _manifest_hashes(path, platform)[0]))
                break
            except (OSError, ValueError, RecursionError):
                continue
    hashes: Dict[str, str] = {}
    for _, recorded in sorted(records, key=lambda r: r[0]):
        hashes.update(recorded)
    return hashes


def cmd_uninstall(args: argparse.Namespace) -> int:
    chosen = _optional_explicit_target(args)
    if not chosen:
        raise CliError("Missing runner directory. Pass --target, --game-dir, or --runner-dir.")
    args.target = chosen
    target_dir = Path(args.target).resolve()
    recorded = _recorded_install_hashes(target_dir)
    if not recorded and target_dir.is_dir():
        resolved, _, redirected, _ = resolve_runner_dir(str(target_dir))
        if redirected:
            target_dir = resolved
            recorded = _recorded_install_hashes(target_dir)
    if not recorded:
        raise CliError(f"'{target_dir}' has no install record, so nothing was removed.")

    preserved_xinput = _load_preserved_xinput_orig(target_dir)
    actions: List[Dict[str, str]] = []
    removals: List[Tuple[Path, str]] = []  # (file, name it was installed as)
    restores: List[Tuple[Path, Path]] = []
    for rel, installed_sha in sorted(recorded.items()):
        # The record is a file on disk: only act on names VISE itself installs.
        if not any(_is_installable_vise_file(rel, p) for p in ("windows", "linux")):
            actions.append({"action": "keep", "path": rel, "detail": "not a file VISE installs"})
            continue
        dest = ensure_safe_write_target(target_dir, target_dir / _install_rel(target_dir, rel))
        if not dest.is_file():
            if rel.lower() == "vicehook.dll" and not dest.exists():
                if backup := _newest_pre_vise_backup(dest):
                    restores.append((backup, dest))
                    actions.append({"action": "restore", "path": rel, "detail": f"from {backup.name}"})
            continue
        if sha256_file(dest) != installed_sha:
            actions.append({"action": "keep", "path": rel, "detail": "changed since install"})
            continue
        removals.append((dest, rel))
        actions.append({"action": "remove", "path": rel})
        backup = _newest_pre_vise_backup(dest)
        if backup is not None:
            actions.append({"action": "restore", "path": rel, "detail": f"from {backup.name}"})

    if any(rel.lower() == "vicehook.dll" for rel in recorded):
        plugin_bridge = ensure_safe_write_target(target_dir, target_dir / "plugins" / "ViceHook.dll")
        if not plugin_bridge.exists() and (backup := _newest_pre_vise_backup(plugin_bridge)):
            restores.append((backup, plugin_bridge))
            actions.append({"action": "restore", "path": "plugins/ViceHook.dll", "detail": f"from {backup.name}"})

    if not args.dry_run:
        if os.name == "nt":  # a running game keeps its DLLs open; find out before changing anything
            for dest, _ in removals:
                try:
                    with open(dest, "r+b"):
                        pass
                except OSError as exc:
                    raise CliError(
                        f"Cannot remove '{dest}': {exc.strerror}. Close the game and retry; nothing was changed."
                    ) from exc
        for dest, rel in removals:
            backup = _newest_pre_vise_backup(dest)
            if backup is not None and dest == target_dir / rel:
                os.replace(backup, dest)
            else:
                dest.unlink()
                if backup is not None:
                    os.replace(backup, ensure_safe_write_target(target_dir, target_dir / rel))
        for backup, dest in restores:
            # Restore atomically while preserving any newly installed standalone DLL.
            if os.name == "nt":
                backup.rename(dest)
            else:
                os.link(backup, dest)
                backup.unlink()
        for name in (MANIFEST_FILE_NAME, WINDOWS_INSTALL_RECORD):
            (target_dir / name).unlink(missing_ok=True)
        kept_proxy = any(
            action.get("path", "").lower() == "xinput1_4.dll" and action.get("action") == "keep"
            for action in actions
        )
        _restore_preserved_xinput_orig(target_dir, preserved_xinput, kept_proxy=kept_proxy)
        # Drop folders the removal emptied, never the target itself.
        emptied = {parent for dest, _ in removals for parent in dest.parents if target_dir in parent.parents}
        for folder in sorted(emptied, key=lambda p: len(p.parts), reverse=True):
            try:
                folder.rmdir()
            except OSError:
                pass  # still holds the user's files

    if args.json:
        print(json.dumps({"target": str(target_dir), "dry_run": args.dry_run, "actions": actions}, indent=2))
    else:
        for action in actions:
            detail = f" ({action['detail']})" if "detail" in action else ""
            print(f"{action['action']:8} {action['path']}{detail}")
        print("Dry run: nothing was changed." if args.dry_run else "Uninstall complete.")
    return 0


def _find_external_mods_vicehook(target_dir: Path) -> Optional[Path]:
    """Find a usable third-party ViceHook DLL without executing it."""
    mods_dir = target_dir / "mods"
    if not mods_dir.is_dir():
        return None
    try:
        for entry in mods_dir.iterdir():
            if entry.name.lower() != "vicehook.dll" or not entry.is_file():
                continue
            info = inspect_binary_file(entry)
            if info.valid and info.format == "PE64" and info.exports_vicehook_bridge and not info.exports_vise_vicehook_bind:
                return entry
    except OSError:
        pass
    return None


def _vicehook_importers(
    plugins_dir: Path, incoming: Optional[Dict[str, bytes]] = None
) -> List[str]:
    """List enabled ASIs with a direct or locally resolvable ViceHook import."""
    incoming_names = {name.lower(): name for name in (incoming or {})}
    incoming = {name.lower(): payload for name, payload in (incoming or {}).items()}
    local_files: Dict[Path, Dict[str, Path]] = {}
    for directory in (plugins_dir, plugins_dir.parent):
        local_files[directory] = {
            entry.name.lower(): entry for entry in directory.iterdir() if entry.is_file()
        } if directory.is_dir() else {}

    cache: Dict[Path, BinaryInfo] = {}

    def plugin_needs_bridge(name: str) -> bool:
        info = (
            inspect_pe64_bytes(incoming[name]) if name in incoming
            else inspect_binary_file(local_files[plugins_dir][name])
        )
        visited: set[Path] = set()
        pending = [info]
        while pending:
            info = pending.pop()
            if not info.valid or info.format != "PE64":
                continue
            for dll in info.imports:
                dll = dll.lower()
                if dll == "vicehook.dll":
                    return True
                if not dll.endswith(".dll"):
                    continue
                dependency = local_files[plugins_dir].get(dll) or local_files[plugins_dir.parent].get(dll)
                if dependency is None or dependency in visited:
                    continue
                visited.add(dependency)
                if dependency not in cache:
                    cache[dependency] = inspect_binary_file(dependency)
                pending.append(cache[dependency])
        return False

    plugins = {
        name: path.name for name, path in local_files[plugins_dir].items()
        if name.endswith(".asi") and not path.is_symlink()
    }
    plugins.update(incoming_names)
    return [plugins[name] for name in sorted(plugins) if plugin_needs_bridge(name)]


def _ensure_vicehook_ini_reload_key(raw: bytes) -> Optional[bytes]:
    """Return updated ViceHook.ini bytes with reload_key=145 under [keys], or None if already set."""
    text = raw.decode("utf-8", errors="replace")
    lines = text.splitlines()
    in_keys = False
    keys_header_idx = -1
    for idx, line in enumerate(lines):
        sec_match = re.match(r"^\s*\[([^\]]+)\]\s*(?:[#;].*)?$", line)
        if sec_match:
            if sec_match.group(1).strip().lower() == "keys":
                in_keys = True
                if keys_header_idx < 0:
                    keys_header_idx = idx
            else:
                in_keys = False
            continue
        if in_keys and re.match(r"^\s*reload_key\s*=", line, flags=re.IGNORECASE):
            return None
    if keys_header_idx >= 0:
        out_lines = list(lines[: keys_header_idx + 1]) + ["reload_key=145"] + list(lines[keys_header_idx + 1 :])
    else:
        out_lines = list(lines)
        if out_lines and out_lines[-1].strip():
            out_lines.append("")
        out_lines.extend(["[keys]", "reload_key=145"])
    return ("\r\n".join(out_lines) + "\r\n").encode("utf-8")


# Kerosene's `auto` extra hotkeys resolve to F5/F8/F9/F11 and friends. Those are
# VictoryBogdy and VODKA runner keys (on-foot, auto-center, Bogdy FPS overlay).
# menu_key stays `auto`. A value the user set to anything else (F7, J, none) stays.
KEROSENE_EXTRA_HOTKEYS: Tuple[str, ...] = (
    "clean_key",
    "ghost_key",
    "noclip_key",
    "first_person_key",
    "waypoint_key",
    "undo_teleport_key",
    "auto_drive_key",
    "vehicle_jump_key",
    "restore_character_key",
    "spooner_key",
)
_KEROSENE_EXTRA_HOTKEY_SET = frozenset(KEROSENE_EXTRA_HOTKEYS)
_KEROSENE_ASSIGN_RE = re.compile(r"^([ \t]*)([A-Za-z_][A-Za-z0-9_]*)([ \t]*=[ \t]*)(.*)$")
_KEROSENE_VALUE_RE = re.compile(r"^(\S*)(.*)$")
KEROSENE_SETTINGS_REL = "plugins/Kerosene/settings.ini"


def default_kerosene_settings_bytes() -> bytes:
    """Minimal settings.ini for a Kerosene.asi that has not written one yet."""
    lines = [
        "; Written by VISE. Extra hotkeys are none so they do not collide with runner keys.",
        "; menu_key=auto keeps Kerosene's own menu binding.",
        "menu_key=auto",
        "update_check=0",
    ]
    lines.extend(f"{key}=none" for key in KEROSENE_EXTRA_HOTKEYS)
    return ("\r\n".join(lines) + "\r\n").encode("utf-8")


def _split_line_ending(line: str) -> Tuple[str, str]:
    if line.endswith("\r\n"):
        return line[:-2], "\r\n"
    if line.endswith("\n"):
        return line[:-1], "\n"
    if line.endswith("\r"):
        return line[:-1], "\r"
    return line, ""


def _kerosene_hotkey_match(body: str) -> Optional[Tuple[re.Match[str], str, str]]:
    """Assignment of an extra hotkey, or None for comments, sections, and other keys."""
    stripped = body.lstrip()
    if not stripped or stripped[0] in ";#[":
        return None
    matched = _KEROSENE_ASSIGN_RE.match(body)
    if matched is None:
        return None
    key = matched.group(2).lower()
    if key not in _KEROSENE_EXTRA_HOTKEY_SET:
        return None
    value_match = _KEROSENE_VALUE_RE.match(matched.group(4))
    value = value_match.group(1) if value_match is not None else ""
    tail = value_match.group(2) if value_match is not None else ""
    return matched, value, tail


def _decode_kerosene_settings(raw: bytes) -> Tuple[bytes, str]:
    bom = b"\xef\xbb\xbf" if raw.startswith(b"\xef\xbb\xbf") else b""
    return bom, raw[len(bom):].decode("utf-8", errors="surrogateescape")


def kerosene_auto_extra_hotkeys(raw: bytes) -> List[str]:
    """Extra hotkey names whose value token is `auto`, in file order, once each."""
    _bom, text = _decode_kerosene_settings(raw)
    found: List[str] = []
    seen = set()
    for line in text.splitlines():
        parsed = _kerosene_hotkey_match(line)
        if parsed is None:
            continue
        matched, value, _tail = parsed
        key = matched.group(2).lower()
        if value.lower() == "auto" and key not in seen:
            seen.add(key)
            found.append(key)
    return found


def neutralize_kerosene_settings(raw: bytes) -> Optional[bytes]:
    """Set extra hotkeys that are `auto` to `none`. None when the file already complies.

    Comments, order, menu_key, spacing, newlines, a leading UTF-8 BOM, and any
    value other than `auto` are preserved. Missing keys are not added.
    """
    bom, text = _decode_kerosene_settings(raw)
    changed = False
    out_lines: List[str] = []
    for line in text.splitlines(keepends=True):
        body, ending = _split_line_ending(line)
        parsed = _kerosene_hotkey_match(body)
        if parsed is None:
            out_lines.append(line)
            continue
        matched, value, tail = parsed
        if value.lower() != "auto":
            out_lines.append(line)
            continue
        changed = True
        out_lines.append(f"{matched.group(1)}{matched.group(2)}{matched.group(3)}none{tail}{ending}")
    if not changed:
        return None
    return bom + "".join(out_lines).encode("utf-8", errors="surrogateescape")


def disable_kerosene_update_check(raw: bytes) -> Optional[bytes]:
    """Disable every active assignment, preserving comments, BOM, and line endings."""
    bom, text = _decode_kerosene_settings(raw)
    pattern = re.compile(r"(?:\A|(?<=[\r\n]))([ \t]*update_check[ \t]*=[ \t]*)([^;#\s]*)([^\r\n]*)", re.I | re.M)
    found = False
    changed = False

    def replace(match: re.Match[str]) -> str:
        nonlocal found, changed
        found = True
        changed = changed or match.group(2) != "0"
        return match.group(1) + "0" + match.group(3)

    updated = pattern.sub(replace, text)
    if not found:
        newline = "\r\n" if "\r\n" in text else "\r" if "\r" in text else "\n"
        updated = "update_check=0" + newline + updated
        changed = True
    return bom + updated.encode("utf-8", errors="surrogateescape") if changed else None


def _matching_child(parent: Path, name: str) -> Optional[Path]:
    """Child named `name`, case-insensitive. A missing parent yields None."""
    try:
        if not parent.exists() or not parent.is_dir() or parent.is_symlink():
            return None
    except OSError:
        return None
    direct = parent / name
    try:
        if direct.exists() or direct.is_symlink():
            return direct
    except OSError:
        return direct
    wanted = name.casefold()
    try:
        for entry in parent.iterdir():
            if entry.name.casefold() == wanted:
                return entry
    except OSError:
        return None
    return None


@dataclass
class KeroseneHotkeyPlan:
    action: str
    rel: str
    detail: str
    dest: Optional[Path] = None
    payload: Optional[bytes] = None


def _kerosene_settings_dest(target_dir: Path) -> Optional[Path]:
    """Existing settings.ini, or the path to create when Kerosene.asi is present."""
    plugins = _matching_child(target_dir, "plugins")
    if plugins is None:
        return None
    asi = _matching_child(plugins, "Kerosene.asi")
    asi_present = False
    if asi is not None:
        try:
            asi_present = asi.is_file() and not asi.is_symlink()
        except OSError:
            asi_present = False
    kdir = _matching_child(plugins, "Kerosene")
    settings: Optional[Path] = None
    if kdir is not None:
        try:
            kdir_is_dir = kdir.is_dir() or kdir.is_symlink()
        except OSError:
            kdir_is_dir = False
        if kdir_is_dir:
            settings = _matching_child(kdir, "settings.ini")
    if settings is not None:
        return settings
    if not asi_present:
        return None
    parent = kdir if kdir is not None else plugins / "Kerosene"
    return parent / "settings.ini"


def plan_kerosene_hotkey_defaults(target_dir: Path, *, keep: bool) -> Optional[KeroseneHotkeyPlan]:
    """Plan Kerosene hotkey defaults and update-check suppression on Windows."""
    dest = _kerosene_settings_dest(target_dir)
    if dest is None:
        return None
    dest = ensure_safe_write_target(target_dir, dest)
    try:
        rel = dest.relative_to(target_dir.resolve()).as_posix()
    except ValueError:
        rel = KEROSENE_SETTINGS_REL
    if dest.exists() and not dest.is_file():
        raise CliError(f"Expected a regular file at '{dest}'.")
    if dest.is_file():
        try:
            raw = dest.read_bytes()
        except OSError as exc:
            raise CliError(f"Cannot read '{dest}': {exc.strerror or exc}.") from exc
        hotkeys = None if keep else neutralize_kerosene_settings(raw)
        base = raw if hotkeys is None else hotkeys
        quiet = disable_kerosene_update_check(base)
        updated = quiet if quiet is not None else hotkeys
        if updated is None:
            return KeroseneHotkeyPlan(
                action="keep" if keep else "unchanged",
                rel=rel,
                detail="Kerosene hotkeys kept; update_check=0" if keep else "Kerosene extra hotkeys already none or customized; update_check=0",
                dest=dest,
            )
        names = ", ".join(kerosene_auto_extra_hotkeys(raw))
        return KeroseneHotkeyPlan(
            action="update",
            rel=rel,
            detail=f"update_check=0; auto extra hotkeys: {names} (menu_key and custom keys kept)",
            dest=dest,
            payload=updated,
        )
    return KeroseneHotkeyPlan(
        action="create",
        rel=rel,
        detail="update_check=0; hotkey defaults kept" if keep else "menu_key=auto, update_check=0 and extra hotkeys set to none",
        dest=dest,
        payload=b"update_check=0\r\n" if keep else default_kerosene_settings_bytes(),
    )


def kerosene_hotkey_doctor(target_dir: Path) -> Optional[Dict[str, str]]:
    """Warn payload when settings.ini still has auto extra hotkeys, else None."""
    try:
        dest = _kerosene_settings_dest(target_dir)
        if dest is None or not dest.exists():
            return None
        dest = ensure_safe_write_target(target_dir, dest)
    except CliError as exc:
        return {
            "path": str(target_dir / KEROSENE_SETTINGS_REL),
            "message": str(exc),
            "fix": "Replace the symlinked Kerosene path with a regular plugins/Kerosene/settings.ini.",
        }
    if not dest.is_file():
        return {
            "path": str(dest),
            "message": f"Kerosene settings path is not a regular file: '{dest}'.",
            "fix": "Replace it with a regular plugins/Kerosene/settings.ini, or remove it.",
        }
    try:
        raw = dest.read_bytes()
    except OSError as exc:
        return {
            "path": str(dest),
            "message": f"Could not read Kerosene settings.ini: {exc.strerror or exc}.",
            "fix": "Restore plugins/Kerosene/settings.ini so install can set extra auto hotkeys to none.",
        }
    auto_keys = kerosene_auto_extra_hotkeys(raw)
    if not auto_keys:
        return None
    names = ", ".join(auto_keys)
    return {
        "path": str(dest),
        "message": (
            f"Kerosene extra hotkeys are still auto ({names}). "
            "Those auto bindings resolve to runner keys such as F5, F8, F9, and F11, "
            "which VictoryBogdy and VODKA already use (F5 on-foot, F8 auto-center, F9 Bogdy FPS overlay) "
            "and can fire those actions or lock the cursor."
        ),
        "fix": (
            f"Run 'vise-manage install --target \"{target_dir}\"' to set those auto keys to none. "
            "menu_key and any custom binding (such as F7 or J) are kept. "
            "Pass --keep-kerosene-hotkeys to leave the auto hotkeys in place."
        ),
    }


_VICEHOOK_DLL_BYTES = re.compile(rb"(?i)(?<![A-Za-z0-9_])vicehook\.dll(?![A-Za-z0-9_])")
_VICEHOOK_SCAN_BYTES = 2 * 1024 * 1024


def _asi_bytes_import_vicehook(path: Path) -> bool:
    """True when an enabled ASI names ViceHook.dll in its PE imports or its first 2 MiB."""
    try:
        info = inspect_binary_file(path)
    except OSError:
        return False
    if info.imports_vicehook_dll:
        return True
    try:
        with path.open("rb") as handle:
            blob = handle.read(_VICEHOOK_SCAN_BYTES)
    except OSError:
        return False
    if not blob:
        return False
    return _VICEHOOK_DLL_BYTES.search(blob) is not None


def _overlay_vicehook_plugins(plugins_dir: Path) -> List[str]:
    """Enabled non-VISE ASIs that draw through the ViceHook bridge."""
    names: set[str] = set()
    try:
        imported = _vicehook_importers(plugins_dir)
    except OSError:
        imported = []
    for name in imported:
        low = name.lower()
        if low.startswith("vise-") or not low.endswith(".asi"):
            continue
        names.add(name)
    if not plugins_dir.is_dir():
        return sorted(names, key=str.lower)
    try:
        entries = list(plugins_dir.iterdir())
    except OSError:
        return sorted(names, key=str.lower)
    for entry in entries:
        low = entry.name.lower()
        if not low.endswith(".asi") or low.startswith("vise-"):
            continue
        if entry.name in names:
            continue
        try:
            if entry.is_symlink() or not entry.is_file():
                continue
        except OSError:
            continue
        if _asi_bytes_import_vicehook(entry):
            names.add(entry.name)
    return sorted(names, key=str.lower)


def _vicehook_conflict_message(importers: List[str]) -> str:
    return (
        f"Enabled plugins depend on ViceHook.dll ({', '.join(importers)}). "
        "Windows load order determines whether VISE's bridge or external mods/ViceHook.dll "
        "satisfies ViceHook imports."
    )


def cmd_install(args: argparse.Namespace) -> int:
    args.target = _optional_explicit_target(args)
    if args.target and _is_bogdy_launcher_exe(Path(args.target).name) and Path(args.target).is_file():
        target_dir = Path(args.target).resolve().parent
    else:
        target_dir = Path(args.target).resolve() if args.target else _detect_install_runner(args.platform, args.bundle)
    if target_dir.exists() and not target_dir.is_dir():
        raise CliError(f"Target path exists and is not a directory: '{target_dir}'")

    runner_exes: List[str] = []
    if target_dir.is_dir():
        target_dir, _, _, runner_exes = resolve_runner_dir(str(target_dir))
        native_mode = _is_native_runner_dir(target_dir)
        if not runner_exes and not native_mode and _folder_has_bogdy_launcher(target_dir):
            target_dir, _, _, runner_exes = resolve_runner_dir(str(_resolve_bogdy_launcher_redirect()))
        if not runner_exes and not native_mode and _is_game_data_folder(target_dir):
            raise CliError(
                f"Raw GTA VI game data folder selected: '{target_dir}'. "
                "Select the runner folder containing the executable that starts your runner."
            )
        if not runner_exes and not native_mode and any((target_dir / name).is_file() for name in VODKA_NON_RUNNER_EXES):
            raise CliError(
                f"Select the folder containing vodka.exe. No VODKA runner was found in '{target_dir}'."
            )
        if not runner_exes and not native_mode:
            exes = [entry for entry in _runner_dir_entries(target_dir) if entry.suffix.lower() == ".exe" and entry.is_file()]
            if exes and all(_is_non_runner_exe(entry.name) for entry in exes):
                raise CliError(f"No runner executable was found in '{target_dir}'. Select the runner folder.")

    raw_entries = load_bundle_entries(args.bundle, detect_platform(args.platform, target_dir))
    platform = detect_platform(args.platform, target_dir, raw_entries.keys())

    verified = _verify_bundle_checksums(raw_entries, platform)

    # Filter bundle strictly through VISE allowlist (never touch saves or unrelated files)
    selected: Dict[str, bytes] = {}
    skipped_unrecognized: List[str] = []
    canonical_root_names = (
        {
            "vise.ini": "vise.ini",
            "vise-bundle.json": "vise-bundle.json",
            "vise_core.dll": "vise_core.dll",
            "xinput1_4.dll": "xinput1_4.dll",
            "vicehook.dll": "ViceHook.dll",
        }
        if platform == "windows"
        else {
            "vise.ini": "vise.ini",
            "vise-bundle.json": "vise-bundle.json",
        }
    )
    for rel, payload in sorted(raw_entries.items()):
        # ViceHook.ini is managed below. Copying a bundled INI afterwards can
        # overwrite custom bindings and put the reload key back on Insert.
        if platform == "windows" and rel.lower() == "vicehook.ini":
            continue
        if args.no_trainer and rel.lower() == TRAINER_PLUGIN:
            continue
        if _is_installable_vise_file(rel, platform):
            dest_rel = canonical_root_names.get(rel.lower(), rel)
            selected[dest_rel] = payload
        else:
            skipped_unrecognized.append(rel)

    # The installer always regenerates this wrapper. A copy shipped in a bundle
    # would fight that script and could point at the wrong binary.
    if platform == "linux":
        for key in [k for k in list(selected) if Path(k).name.lower() == _RUN_WITH_VISE_REL]:
            selected.pop(key, None)

    core_name = "vise_core.dll" if platform == "windows" else "libvise_core.so"
    if core_name not in selected:
        raise CliError(
            f"Bundle does not contain required {platform} core runtime '{core_name}'. "
            f"Check --platform ({platform}) or --bundle."
        )

    # Validate binary headers on core, compatibility bridges, and plugins before writing anything
    for rel, payload in selected.items():
        low = rel.lower()
        if platform == "windows" and (low in ("vise_core.dll", "xinput1_4.dll", "vicehook.dll") or low.endswith(".asi")):
            binfo = inspect_pe64_bytes(payload)
            if not binfo.valid:
                raise CliError(f"Bundle binary '{rel}' failed PE64 validation: {binfo.error}")
        elif platform == "linux" and (rel == "libvise_core.so" or rel.endswith(".so")):
            binfo = inspect_elf64_bytes(payload)
            if not binfo.valid:
                raise CliError(f"Bundle binary '{rel}' failed ELF64 validation: {binfo.error}")

    # Apply defaults to the bundle config used for fresh or forced installs.
    ini_dest = ensure_safe_write_target(target_dir, target_dir / "vise.ini")
    bundle_ini_bytes: Optional[bytes] = None
    for ini_key in [k for k in list(selected) if k.lower() == "vise.ini"]:
        raw_ini = selected.pop(ini_key)
        if ini_key == "vise.ini" or bundle_ini_bytes is None:
            bundle_ini_bytes = raw_ini
    safe_ini_bytes = apply_install_ini_defaults(bundle_ini_bytes)

    actions: List[Dict[str, str]] = []
    ini_backup: Optional[Path] = None
    ini_backup_bytes: Optional[bytes] = None
    ini_backup_action: Dict[str, str] = {}
    if not target_dir.exists():
        actions.append({"action": "mkdir", "path": "."})

    # Respect existing vise.ini unless --force-config
    if ini_dest.is_file() and not args.force_config:
        actions.append(
            {
                "action": "keep",
                "path": "vise.ini",
                "detail": "existing vise.ini preserved (use --force-config to overwrite)",
            }
        )
    else:
        act = "update" if ini_dest.is_file() else "create"
        # ini_dest already passed ensure_safe_write_target: it is inside target_dir and not a symlink.
        current_ini = ini_dest.read_bytes() if ini_dest.is_file() else None
        if current_ini == safe_ini_bytes:
            act = "unchanged"
        elif current_ini is not None:
            ini_backup_bytes = current_ini
            ini_backup = _vise_ini_backup(target_dir)  # planned name; the real one is set on write
            ini_backup_action = {
                "action": "backup",
                "path": "vise.ini",
                "detail": f"existing vise.ini -> {ini_backup.name}",
            }
            actions.append(ini_backup_action)
        actions.append(
            {
                "action": act,
                "path": "vise.ini",
                "detail": "enable_overlay=true and max_scripts=64",
            }
        )
        if act != "unchanged":
            selected["vise.ini"] = safe_ini_bytes

    unchanged = set()
    manifest_path = ensure_safe_write_target(target_dir, target_dir / MANIFEST_FILE_NAME)
    previous_record = ensure_safe_write_target(target_dir, _latest_install_record(target_dir, platform))
    try:
        installed, _ = _manifest_hashes(previous_record, platform)
        if platform == "windows":
            installed = {name.lower(): digest for name, digest in installed.items()}
    except (OSError, ValueError, RecursionError):
        installed = {}

    plugin_bridge = target_dir / "plugins" / "ViceHook.dll"
    root_bridge = target_dir / "ViceHook.dll"
    local_bridge_present = root_bridge.is_file() or plugin_bridge.is_file()
    bundled_moves: List[Tuple[Path, Path]] = []
    disable_bundled = platform == "windows" and bool(getattr(args, "disable_bundled_vicehook", False))
    if disable_bundled:
        bundled_moves = _plan_disable_bundled_bogdy(target_dir)
        target_resolved = target_dir.resolve()
        for src, dest in bundled_moves:
            actions.append({
                "action": "move",
                "path": src.resolve().relative_to(target_resolved).as_posix(),
                "detail": f"moved to {dest.resolve().relative_to(target_resolved).as_posix()}",
            })
    elif platform == "windows":
        conflict = _bundled_bogdy_conflict(target_dir)
        if conflict is not None:
            actions.append({
                "action": "warn",
                "path": "mods/BogdyMenu.asi",
                "detail": BOGDY_CONFLICT_MESSAGE,
            })
    if platform == "windows" and _is_bogdy_version_dir(target_dir):
        reinjection_source = _bogdy_reinjection_source(target_dir)
        if reinjection_source is not None or bundled_moves:
            actions.append({
                "action": "warn",
                "path": str(reinjection_source) if reinjection_source is not None else "mods/",
                "detail": f"{BOGDY_REINJECTION_FIX} {BOGDY_REINJECTION_WARNING}",
            })
    moved_external_vicehook = any(src.name.lower() == "vicehook.dll" for src, _dest in bundled_moves)
    if (
        platform == "windows"
        and "ViceHook.dll" in selected
        and not moved_external_vicehook
        and _find_external_mods_vicehook(target_dir)
    ):
        effective_config = (
            load_vise_ini(ini_dest)
            if ini_dest.is_file() and not args.force_config
            else parse_vise_ini_text(safe_ini_bytes.decode("utf-8"))
        )
        plugins_dir = target_dir / effective_config.config["plugins_dir"]
        incoming = {}
        for rel, payload in selected.items():
            if not rel.lower().endswith(".asi"):
                continue
            dest = target_dir / _install_rel(target_dir, rel)
            if dest.parent.as_posix().lower() == plugins_dir.as_posix().lower():
                incoming[dest.name] = payload
        importers = _vicehook_importers(plugins_dir, incoming)
        if importers:
            actions.append({
                "action": "warn",
                "path": "ViceHook.dll",
                "detail": _vicehook_conflict_message(importers),
            })
        elif not local_bridge_present:
            selected.pop("ViceHook.dll")
            actions.append({
                "action": "skip",
                "path": "ViceHook.dll",
                "detail": "external mods/ViceHook.dll detected; omitted root bridge for clean coexistence",
            })

    extra_manifest_hashes: Dict[str, str] = {}
    extra_writes: List[Tuple[Path, bytes, bool]] = []
    if platform == "windows" and "ViceHook.dll" in selected:
        vh_ini_dest = ensure_safe_write_target(target_dir, target_dir / "ViceHook.ini")
        if not vh_ini_dest.is_file():
            selected["ViceHook.ini"] = DEFAULT_VICEHOOK_INI
        else:
            updated_vh_ini = _ensure_vicehook_ini_reload_key(vh_ini_dest.read_bytes())
            if updated_vh_ini is not None:
                extra_writes.append((vh_ini_dest, updated_vh_ini, False))
                actions.append(
                    {
                        "action": "update",
                        "path": "ViceHook.ini",
                        "detail": "added reload_key=145 (Scroll Lock)",
                    }
                )
            else:
                actions.append(
                    {
                        "action": "keep",
                        "path": "ViceHook.ini",
                        "detail": "existing ViceHook.ini preserved",
                    }
                )
            if "vicehook.ini" in installed:
                extra_manifest_hashes["ViceHook.ini"] = installed["vicehook.ini"]

    if platform == "windows":
        hotkey_plan = plan_kerosene_hotkey_defaults(
            target_dir,
            keep=bool(getattr(args, "keep_kerosene_hotkeys", False)),
        )
        if hotkey_plan is not None:
            actions.append(
                {
                    "action": hotkey_plan.action,
                    "path": hotkey_plan.rel,
                    "detail": hotkey_plan.detail,
                }
            )
            if hotkey_plan.payload is not None and hotkey_plan.dest is not None:
                extra_writes.append((hotkey_plan.dest, hotkey_plan.payload, False))

    destinations: Dict[str, str] = {}
    kept: Dict[str, str] = {}  # user-edited scripts: rel -> sha256 originally installed
    backups: List[Tuple[Path, Path, str]] = []

    retired_bridge: Optional[Path] = None
    if platform == "windows" and "ViceHook.dll" in selected and plugin_bridge.is_file():
        ensure_safe_write_target(target_dir, plugin_bridge)
        current = sha256_file(plugin_bridge)
        if current != sha256_bytes(selected["ViceHook.dll"]):
            retired_bridge = plugin_bridge
            backup = _pre_vise_backup_path(target_dir, retired_bridge, current)
            backups.append((retired_bridge, backup, current))
            actions.append({
                "action": "backup", "path": "plugins/ViceHook.dll",
                "detail": f"conflicting DLL saved as {backup.name}; uninstall restores it",
            })
            actions.append({
                "action": "remove", "path": "plugins/ViceHook.dll",
                "detail": "using the bundled ViceHook 0.30.0 / Kerosene-compatible bridge at the runner root",
            })

    for rel, payload in sorted(selected.items()):
        if rel == "vise.ini":
            continue
        dest_rel = destinations[rel] = _install_rel(target_dir, rel)
        dest = ensure_safe_write_target(target_dir, target_dir / dest_rel)
        note = ", stays disabled" if dest_rel != rel else ""
        if not dest.is_file():
            actions.append({"action": "create", "path": rel, "detail": f"{len(payload)} bytes"})
            continue
        current = sha256_file(dest)
        previous = installed.get(rel.lower() if platform == "windows" else rel)
        # A community pack can predate official support. Even identical
        # bytes do not establish ownership for a later uninstall.
        if rel.lower() in _FORMER_COMMUNITY_LOCALES and current != previous:
            selected.pop(rel)
            actions.append({"action": "keep", "path": rel, "detail": "preserved custom translation"})
            continue
        if current == sha256_bytes(payload):
            unchanged.add(rel)
            actions.append({"action": "unchanged", "path": rel, "detail": f"already up to date{note}"})
            continue
        is_script = rel.lower().startswith("scripts/")
        changed_since_install = previous is not None and current != previous
        if is_script and previous is not None and changed_since_install:
            kept[rel] = previous
            actions.append(
                {
                    "action": "keep",
                    "path": rel,
                    "detail": f"edited since install{note}; delete it and reinstall to get the new version",
                }
            )
            continue
        # Preserve local builds and same-named third-party plugins/bridges. The incoming
        # binaries still upgrade together so the core and plugins stay compatible.
        is_binary = rel.lower() in (core_name.lower(), "xinput1_4.dll", "vicehook.dll") or rel.lower().startswith("plugins/")
        if (is_binary and (previous is None or changed_since_install)) or (
            is_script and previous is None
        ):
            backup = _pre_vise_backup_path(target_dir, dest, current)
            backups.append((dest, backup, current))
            detail = f"existing {dest.name} -> {backup.name}"
            if rel == "ViceHook.dll" and not inspect_binary_file(dest).exports_vise_vicehook_bind:
                detail = (f"replacing standalone ViceHook.dll with the bundled ViceHook 0.30.0 / "
                          f"Kerosene-compatible bridge; uninstall restores {backup.name}")
            actions.append({"action": "backup", "path": rel, "detail": detail})
        actions.append({"action": "update", "path": rel, "detail": f"{len(payload)} bytes{note}"})

    # Preserve a custom xinput1_4.dll as xinput1_4_orig.dll before VISE replaces it.
    # A previous VISE proxy is identified by its bytes AND by the hash we recorded
    # or are about to install, so an unmarked fixture is never chained into itself.
    xinput_orig_payload: Optional[bytes] = None
    xinput_orig_dest: Optional[Path] = None
    xinput_orig_record: Optional[Dict[str, str]] = None
    if platform == "windows" and destinations.get("xinput1_4.dll") == "xinput1_4.dll":
        live_xinput = target_dir / "xinput1_4.dll"
        if live_xinput.is_file():
            live_sha = sha256_file(live_xinput)
            bundle_sha = sha256_bytes(selected["xinput1_4.dll"])
            recorded_sha = installed.get("xinput1_4.dll")
            if live_sha != bundle_sha and live_sha != recorded_sha:
                live_bytes = _read_xinput_image(live_xinput)
                if not is_vise_xinput_bytes(live_bytes):
                    orig_dest = ensure_safe_write_target(target_dir, target_dir / XINPUT_ORIG_REL)
                    replace_vise_orig = False
                    if orig_dest.exists():
                        if not orig_dest.is_file():
                            raise CliError(f"Expected a regular file at '{orig_dest}'.")
                        replace_vise_orig = is_vise_xinput_bytes(_read_xinput_image(orig_dest))
                        if not replace_vise_orig:
                            actions.append({
                                "action": "keep",
                                "path": XINPUT_ORIG_REL,
                                "detail": "existing non-VISE xinput1_4_orig.dll left unchanged",
                            })
                    if not orig_dest.exists() or replace_vise_orig:
                        xinput_orig_payload = live_bytes
                        xinput_orig_dest = orig_dest
                        xinput_orig_record = {
                            "path": XINPUT_ORIG_REL,
                            "sha256": sha256_bytes(live_bytes),
                            "action": "replaced_vise_orig" if replace_vise_orig else "preserved",
                        }
                        actions.append({
                            "action": "replace" if replace_vise_orig else "preserve",
                            "path": XINPUT_ORIG_REL,
                            "detail": (
                                "replaced a VISE xinput1_4_orig.dll with the custom proxy"
                                if replace_vise_orig
                                else "custom xinput1_4.dll preserved for chaining"
                            ),
                        })
    if platform == "windows" and xinput_orig_record is None:
        xinput_orig_record = _load_preserved_xinput_orig(target_dir)

    # Validate manifest and standard subdir paths before any filesystem mutation (also catches in --dry-run)
    standard_subdirs = [
        ensure_safe_write_target(target_dir, target_dir / sub)
        for sub in ("plugins", "profiles", "scripts")
    ]

    writes: List[Tuple[Path, Optional[bytes], bool]] = list(extra_writes)
    if xinput_orig_dest is not None and xinput_orig_payload is not None:
        # First, so a later rollback cannot leave VISE's proxy where the custom DLL was.
        writes.insert(0, (xinput_orig_dest, xinput_orig_payload, False))
    if retired_bridge is not None:
        writes.append((retired_bridge, None, False))
    manifest_files: List[Dict[str, str]] = []
    for rel, payload in sorted(selected.items()):
        digest = kept.get(rel) or sha256_bytes(payload)
        manifest_files.append({"path": rel, "sha256": digest})
        if rel in kept or rel in unchanged:
            continue
        dest = target_dir / destinations.get(rel, rel)
        writes.append((dest, payload, platform == "linux" and rel.endswith(".so")))

    for rel, digest in sorted(extra_manifest_hashes.items()):
        if rel not in selected:
            manifest_files.append({"path": rel, "sha256": digest})

    if args.no_trainer and TRAINER_PLUGIN in installed:
        manifest_files.append({"path": TRAINER_PLUGIN, "sha256": installed[TRAINER_PLUGIN]})
    if platform == "linux":
        wrapper_bytes = _run_with_vise_bytes(_pick_linux_launch_bin(runner_exes))
        wrapper_dest = ensure_safe_write_target(target_dir, target_dir / _RUN_WITH_VISE_REL)
        actions.append(
            {
                "action": "update" if wrapper_dest.is_file() else "create",
                "path": _RUN_WITH_VISE_REL,
                "detail": (
                    "LD_PRELOAD wrapper; do not import .so files as PengVIn launcher plugins "
                    '("Built for an old PengVIn")'
                ),
            }
        )
        manifest_files.append({"path": _RUN_WITH_VISE_REL, "sha256": sha256_bytes(wrapper_bytes)})
        writes.append((wrapper_dest, wrapper_bytes, True))
    manifest = {"schema": MANIFEST_SCHEMA, "platform": platform, "files": manifest_files}
    if xinput_orig_record is not None:
        manifest["preserved_xinput_orig"] = xinput_orig_record
    manifest_bytes = (json.dumps(manifest, indent=2) + "\n").encode("utf-8")
    if previous_record != manifest_path or not manifest_path.is_file() or manifest_path.read_bytes() != manifest_bytes:
        writes.append((manifest_path, manifest_bytes, False))

    directories = set(standard_subdirs)
    files = {dest for dest, _, _ in writes}
    for dest in files:
        if dest.exists() and not dest.is_file():
            raise CliError(f"Expected a regular file at '{dest}'.")
        parent = dest.parent
        while parent != target_dir:
            directories.add(parent)
            parent = parent.parent
    for directory in sorted(directories):
        if directory in files or (directory.exists() and not directory.is_dir()):
            raise CliError(f"Expected a directory at '{directory}'.")

    if not args.dry_run:
        if os.name == "nt":  # a running game keeps its DLLs open; find out before changing anything
            for dest, _, _ in writes:
                if dest.is_file():
                    try:
                        with open(dest, "r+b"):
                            pass
                    except OSError as exc:
                        raise CliError(
                            f"Cannot write '{dest}': {exc.strerror}. Close the game and retry; nothing was changed."
                        ) from exc
        for directory in sorted(directories):
            directory.mkdir(parents=True, exist_ok=True)
        for source, backup, expected in backups:
            ensure_safe_write_target(target_dir, backup)
            if not backup.exists():
                with source.open("rb") as src, backup.open("xb") as dst:
                    shutil.copyfileobj(src, dst)
            if sha256_file(backup) != expected or sha256_file(source) != expected:
                raise CliError(f"File changed while backing up '{source}'. Retry the install.")
        if xinput_orig_payload is not None:
            live_xinput = target_dir / "xinput1_4.dll"
            if sha256_file(live_xinput) != sha256_bytes(xinput_orig_payload):
                raise CliError(
                    f"File changed while preserving '{live_xinput}'. Retry the install."
                )
        if ini_backup_bytes is not None:
            ini_backup = _vise_ini_backup(target_dir, ini_backup_bytes)
            ini_backup_action["detail"] = f"existing vise.ini -> {ini_backup.name}"
        if bundled_moves:
            _move_bundled_bogdy(target_dir, bundled_moves)
        try:
            _apply_install(target_dir, writes)
        except Exception:
            if bundled_moves:
                _restore_bundled_bogdy(bundled_moves)
            raise

    pengvin_ctx = _detect_pengvin_context(target_dir, runner_exes, platform)
    bogdy_label = _bogdy_launcher_label(target_dir) if platform == "windows" else ""

    result = {
        "schema": "vise.install.v1",
        "target": str(target_dir),
        "platform": platform,
        "dry_run": bool(args.dry_run),
        "actions": actions,
        "verified_checksums": verified,
        "skipped_non_runtime_entries": skipped_unrecognized,
        "vise_ini_backup": str(ini_backup) if ini_backup is not None else None,
        "pengvin": pengvin_ctx,
    }
    if bogdy_label:
        result["runner_label"] = bogdy_label

    if args.json:
        print(json.dumps(result, indent=2))
    else:
        prefix = "[dry-run] " if args.dry_run else ""
        print(f"{prefix}VISE install ({platform}) -> {target_dir}")
        if bogdy_label:
            print(f"Detected {bogdy_label}")
        if verified is not None:
            print(f"Verified {verified} bundle SHA-256 checksums.")
        else:
            print("Bundle has no SHA256SUMS.txt. Checksums unavailable.")
        for act in actions:
            tag = act["action"].upper().ljust(9)
            detail = f" ({act['detail']})" if act.get("detail") else ""
            print(f"  [{tag}] {act['path']}{detail}")
        if args.dry_run:
            print("Dry run complete: no files were modified.")
        else:
            if ini_backup is not None:
                print(f"Previous vise.ini saved to {ini_backup}")
            print("Install complete. Run 'vise-manage doctor --target ...' to verify.")
            plugins_dir = target_dir / "plugins"
            scripts_dir = target_dir / "scripts"
            if platform == "windows":
                print(f"Drop .asi mods into {plugins_dir}{os.sep}")
                if (plugins_dir / "vise-menu.asi").is_file():
                    print("If Insert conflicts with your runner, close the game and run "
                          f'vise-manage menu-key Home --target "{target_dir}".')
                print("Keep VISE's xinput1_4.dll in place. Another loader's xinput1_4.dll would replace it.")
                if xinput_orig_payload is not None:
                    print(
                        "Preserved the custom xinput1_4.dll as xinput1_4_orig.dll. "
                        "VISE will chain it."
                    )
                if pengvin_ctx is not None:
                    print(f"PengVIn (Proton/Wine) launch hint: {pengvin_ctx['launch_hint']}")
            else:
                print(f"Drop native .so plugins into {plugins_dir}{os.sep}")
                launch_bin = _pick_linux_launch_bin(runner_exes)
                print(
                    f"Linux launch hint: \"{target_dir / _RUN_WITH_VISE_REL}\" "
                    f"or LD_PRELOAD=\"{target_dir / 'libvise_core.so'}\" ./{launch_bin} ..."
                )
                print(
                    "Do not import libvise_core.so or plugins/libvise-luau.so as PengVIn launcher "
                    'plugins ("Built for an old PengVIn").'
                )
                if pengvin_ctx is not None and pengvin_ctx.get("run_sh"):
                    print(
                        "PengVIn wrapper note: set LD_PRELOAD on the runner exec invocation "
                        "(or export VISE_LINUX_DISABLE=1 for helper subshells)."
                    )
            print(f"Drop .luau scripts into {scripts_dir}{os.sep}")
    return 0


# ---------------------------------------------------------------------------
# Runner Directory Resolution, Bundle Manifest, Mods Scanner & Doctor
# ---------------------------------------------------------------------------


def _runner_dir_entries(directory: Path) -> List[Path]:
    try:
        return sorted(directory.iterdir(), key=lambda path: path.name.lower())
    except OSError:
        return []


def _is_bogdy_launcher_exe(name: str) -> bool:
    """VIctory-Bogdy-Launcher.exe downloads the runtime. It is not victory-amd.exe."""
    return fnmatchcase(Path(name).name.lower(), "victory-bogdy-launcher*.exe")


def _is_non_runner_exe(name: str) -> bool:
    if _is_bogdy_launcher_exe(name):
        return True
    return any(fnmatchcase(Path(name).stem.lower(), pattern) for pattern in NOT_RUNNER_PATTERNS)


def _is_reparse_path(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
        isjunction = getattr(os.path, "isjunction", None)
        return bool(isjunction and isjunction(path))
    except OSError:
        return True


def _is_safe_version_token(name: str) -> bool:
    if not name or name in (".", "..") or name.startswith("."):
        return False
    if any(ch in name for ch in ("/", "\\", ":", "\x00")):
        return False
    return not any(ord(ch) < 32 or ord(ch) == 127 for ch in name)


def _env_bogdy_launcher_root() -> Optional[Path]:
    local = os.environ.get("LOCALAPPDATA", "").strip()
    if not local:
        return None
    root = Path(local) / "VIctoryBogdy" / "launcher"
    if root.is_dir() and not _is_reparse_path(root):
        return root
    return None


def _bogdy_launcher_root_from(root: Path) -> Optional[Path]:
    if not root.is_dir() or _is_reparse_path(root):
        return None
    if root.name.lower() == "victorybogdy":
        nested = root / "launcher"
        versions = nested / "versions"
        if versions.is_dir() and not _is_reparse_path(nested) and not _is_reparse_path(versions):
            return nested
    versions = root / "versions"
    if versions.is_dir() and not _is_reparse_path(versions):
        parent_name = root.parent.name.lower() if root.parent != root else ""
        if root.name.lower() == "launcher" or parent_name == "victorybogdy":
            return root
    return None


def _is_bogdy_version_dir(directory: Path) -> bool:
    versions = directory.parent
    launcher = versions.parent
    bogdy = launcher.parent
    return (
        versions.name.lower() == "versions"
        and launcher.name.lower() == "launcher"
        and bogdy.name.lower() == "victorybogdy"
    )


def _bogdy_launcher_label(directory: Path) -> str:
    if not _is_bogdy_version_dir(directory) or not _is_safe_version_token(directory.name):
        return ""
    return f"VIctory-Bogdy Launcher ({directory.name})"


def _read_bogdy_selected_name(launcher_root: Path) -> str:
    config_path = launcher_root / "config.json"
    if not config_path.is_file() or _is_reparse_path(config_path):
        return ""
    try:
        data = json.loads(config_path.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError, UnicodeError):
        return ""
    if not isinstance(data, dict):
        return ""
    selected = data.get("selected")
    if not isinstance(selected, str):
        return ""
    name = selected.strip()
    return name if _is_safe_version_token(name) else ""


def _bogdy_runner_exe(directory: Optional[Path]) -> Optional[str]:
    if directory is None or not directory.is_dir() or _is_reparse_path(directory):
        return None
    for name in _find_runner_executables(directory, primary_only=True):
        low = name.lower()
        if _is_bogdy_launcher_exe(name):
            continue
        if low == "victory-amd.exe" or fnmatchcase(low, "victory*.exe"):
            return name
    return None


def _contained_version_dir(versions: Path, name: str) -> Optional[Path]:
    if not _is_safe_version_token(name):
        return None
    candidate = versions / name
    if _is_reparse_path(candidate):
        return None
    try:
        resolved = candidate.resolve()
        versions_resolved = versions.resolve()
        resolved.relative_to(versions_resolved)
    except (OSError, ValueError):
        return None
    if resolved == versions_resolved or versions_resolved not in resolved.parents:
        return None
    return candidate


def _iter_bogdy_versions(launcher_root: Path) -> List[Tuple[Path, str, str, bool]]:
    """Return (directory, exe, version, preferred). The selected version is first."""
    versions = launcher_root / "versions"
    if not versions.is_dir() or _is_reparse_path(launcher_root) or _is_reparse_path(versions):
        return []
    found: List[Tuple[Path, str, str, bool]] = []
    seen: set[Path] = set()
    selected_name = _read_bogdy_selected_name(launcher_root)
    if selected_name:
        candidate = _contained_version_dir(versions, selected_name)
        exe = _bogdy_runner_exe(candidate) if candidate is not None else None
        if candidate is not None and exe:
            resolved = candidate.resolve()
            found.append((resolved, exe, selected_name, True))
            seen.add(resolved)
    try:
        children = sorted(versions.iterdir(), key=lambda path: path.name.lower())
    except OSError:
        children = []
    for child in children:
        if _is_reparse_path(child) or not child.is_dir():
            continue
        try:
            resolved = child.resolve()
            if versions.resolve() not in resolved.parents:
                continue
        except OSError:
            continue
        if resolved in seen:
            continue
        exe = _bogdy_runner_exe(child)
        if not exe:
            continue
        found.append((resolved, exe, child.name, False))
        seen.add(resolved)
    return found


def _apply_bogdy_discovery_preference(found: set[Path]) -> None:
    """Keep config.json's selected runtime when several version folders exist."""
    root = _env_bogdy_launcher_root()
    if root is None:
        return
    entries = _iter_bogdy_versions(root)
    if not entries:
        return
    preferred = [folder for folder, _exe, _version, pref in entries if pref]
    if preferred:
        bogdy_dirs = {folder for folder, _exe, _version, _pref in entries}
        found.difference_update(bogdy_dirs)
        found.add(preferred[0])
        return
    for folder, _exe, _version, _pref in entries:
        found.add(folder)


def _folder_has_bogdy_launcher(directory: Path) -> bool:
    try:
        for entry in directory.iterdir():
            if entry.is_file() and not entry.is_symlink() and _is_bogdy_launcher_exe(entry.name):
                return True
    except OSError:
        return False
    return False


def _resolve_bogdy_launcher_redirect() -> Path:
    root = _env_bogdy_launcher_root()
    entries = _iter_bogdy_versions(root) if root is not None else []
    if not entries:
        raise CliError(
            "Select the VIctory-Bogdy runtime folder containing victory-amd.exe. "
            "No runtime was found in %LOCALAPPDATA%\\VIctoryBogdy\\launcher\\versions."
        )
    preferred = [folder for folder, _exe, _version, pref in entries if pref]
    if preferred:
        return preferred[0]
    if len(entries) == 1:
        return entries[0][0]
    choices = "\n  ".join(str(folder) for folder, _exe, _version, _pref in entries)
    raise CliError(f"Multiple VIctory-Bogdy runtimes were found. Choose one with --target:\n  {choices}")


def _narrow_bogdy_locations(
    requested: Path, located: List[Tuple[Path, List[str]]]
) -> List[Tuple[Path, List[str]]]:
    if not located or _is_bogdy_version_dir(requested):
        return located
    if _bogdy_launcher_root_from(requested) is None:
        return located
    if not all(_is_bogdy_version_dir(folder) for folder, _exes in located):
        return located
    root = _env_bogdy_launcher_root() or _bogdy_launcher_root_from(requested)
    if root is None:
        return located
    preferred = [folder for folder, _exe, _version, pref in _iter_bogdy_versions(root) if pref]
    if not preferred:
        return located
    chosen = [item for item in located if item[0].resolve() == preferred[0]]
    return chosen or located


def _bundled_bogdy_conflict(target_dir: Path) -> Optional[Tuple[Path, Path, bool]]:
    """Return (asi, vicehook, symlink_blocked) when both bundled Bogdy names exist."""
    mods = target_dir / "mods"
    asi = mods / "BogdyMenu.asi"
    vh = mods / "ViceHook.dll"
    try:
        asi_exists = asi.is_symlink() or asi.is_file()
        vh_exists = vh.is_symlink() or vh.is_file()
    except OSError:
        return None
    if not (asi_exists and vh_exists):
        return None
    blocked = _is_reparse_path(mods) or _is_reparse_path(asi) or _is_reparse_path(vh)
    return asi, vh, blocked


def _bogdy_reinjection_source(target_dir: Path) -> Optional[Path]:
    marker = target_dir / "mods" / BOGDY_LAUNCHER_MARKER
    if marker.is_file():
        return marker
    local = os.environ.get("LOCALAPPDATA")
    if local:
        launcher_mod = Path(local) / "VIctoryBogdy" / "mods" / "menu-bogdy"
        if launcher_mod.is_dir():
            return launcher_mod
    return None


def _unique_disabled_dest(dest_root: Path, name: str) -> Path:
    candidate = dest_root / name
    if not candidate.exists() and not candidate.is_symlink():
        return candidate
    stamp = time.strftime("%Y%m%d-%H%M%S")
    candidate = dest_root / f"{name}.{stamp}"
    counter = 2
    while candidate.exists() or candidate.is_symlink():
        candidate = dest_root / f"{name}.{stamp}-{counter}"
        counter += 1
        if counter > 1000:
            raise CliError(f"Could not find a free backup name for '{name}' in '{dest_root}'.")
    return candidate


def _plan_disable_bundled_bogdy(target_dir: Path) -> List[Tuple[Path, Path]]:
    mods = target_dir / "mods"
    if not mods.exists() and not mods.is_symlink():
        return []
    if _is_reparse_path(mods) or not mods.is_dir():
        raise CliError(f"Refusing to move symlink '{mods}'.")
    ensure_safe_write_target(target_dir, mods)
    dest_root = target_dir / "mods_disabled_external"
    if _is_reparse_path(dest_root):
        raise CliError(f"Refusing to move symlink '{dest_root}'.")
    planned: List[Tuple[Path, Path]] = []
    for name in BUNDLED_BOGDY_NAMES:
        src = mods / name
        if not src.exists() and not src.is_symlink():
            continue
        if _is_reparse_path(src):
            raise CliError(f"Refusing to move symlink '{src}'.")
        if name == "BogdyMenu":
            if not (src.is_file() or src.is_dir()):
                continue
        elif not src.is_file():
            continue
        ensure_safe_write_target(target_dir, src)
        dest = _unique_disabled_dest(dest_root, name)
        ensure_safe_write_target(target_dir, dest)
        planned.append((ensure_safe_write_target(target_dir, src), dest))
    return planned


def _restore_bundled_bogdy(planned: Sequence[Tuple[Path, Path]]) -> None:
    for src, dest in reversed(planned):
        try:
            if (dest.exists() or dest.is_symlink()) and not (src.exists() or src.is_symlink()):
                os.rename(dest, src)
        except OSError:
            pass


def _move_bundled_bogdy(target_dir: Path, planned: Sequence[Tuple[Path, Path]]) -> None:
    done: List[Tuple[Path, Path]] = []
    try:
        for src, dest in planned:
            if _is_reparse_path(src) or (dest.parent.exists() and _is_reparse_path(dest.parent)):
                raise CliError(f"Refusing to move symlink '{src}'.")
            ensure_safe_write_target(target_dir, src)
            ensure_safe_write_target(target_dir, dest)
            if dest.exists() or dest.is_symlink():
                raise CliError(f"Refusing to overwrite '{dest}'.")
            dest.parent.mkdir(parents=True, exist_ok=True)
            os.rename(src, dest)
            done.append((src, dest))
    except Exception:
        _restore_bundled_bogdy(done)
        raise


def _has_raw_game_files(directory: Path) -> bool:
    return (directory / "game_scarlett_master.exe").is_file() or any(
        entry.is_file() for entry in directory.glob("*.[rR][pP][fF]")
    )


def _is_game_data_folder(directory: Path) -> bool:
    return ((directory / "bin").is_dir() or _has_raw_game_files(directory)
            or (directory.name.lower() == "bin" and _has_raw_game_files(directory.parent)))


def _is_native_runner_dir(directory: Path) -> bool:
    if not directory.is_dir() or _is_reparse_path(directory):
        return False
    if any((directory / name).is_file() for name in ("hustler_game.dll", "darner_native.dll", "render.pack")):
        return True
    if directory.name.lower() == "bin" and not _has_raw_game_files(directory.parent):
        if any((directory.parent / name).is_file() for name in ("PLAY.cmd", "START.cmd", "MAKE.cmd")):
            return True
    return False


def _has_runner_markers(directory: Path) -> bool:
    if any((directory / name).is_file() for name in RUNNER_MARKERS):
        return True
    if sum((directory / name).is_dir() for name in RUNNER_ASSET_DIRS) >= 2:
        return True
    return any(
        entry.is_file() and entry.suffix.lower() == ".dll"
        and entry.name.lower().startswith(("xinput", "d3d12", "xenon", "scarlett", "xmem", "hustler_game", "darner_native"))
        for entry in _runner_dir_entries(directory)
    )


def _configured_launcher_dir(config_path: Path, *keys: str) -> Optional[Path]:
    try:
        config = json.loads(config_path.read_text(encoding="utf-8-sig"))
        if isinstance(config, dict):
            for key in keys:
                custom = config.get(key)
                if isinstance(custom, str) and Path(custom.strip()).is_absolute():
                    return Path(custom.strip())
    except (OSError, ValueError):
        pass
    return None


def _americas_sources(launcher: Path) -> Iterable[Path]:
    yield launcher / "sources"
    custom = _configured_launcher_dir(launcher / "config.json", "CustomRunnersDir", "customRunnersDir")
    if custom is not None:
        yield custom / "sources"


def _is_americas_build(directory: Path) -> bool:
    if directory.name.lower() not in RUST_OUTPUT_FOLDERS:
        return False
    target = directory.parent
    if target.name.lower() == "x86_64-pc-windows-msvc":
        target = target.parent
    sources = target.parent.parent
    if target.name.lower() != "target" or sources.name.lower() != "sources":
        return False
    if sources.parent.name.lower() == "americaslauncher":
        return True
    return any(sources.resolve() == root.resolve() for path in _appdata_roots()
               for root in _americas_sources(path / "AmericasLauncher"))


def _is_linux_runner_bin(entry: Path) -> bool:
    if entry.suffix != "" or not entry.is_file():
        return False
    low = entry.name.lower()
    if _is_non_runner_exe(low):
        return False
    return low in LINUX_RUNNER_BINS or fnmatchcase(low, "pengvin*") or fnmatchcase(low, "vodka-linux*")


def _find_runner_executables(
    directory: Path, *, primary_only: bool = False, linux_only: bool = False
) -> List[str]:
    """Prefer known runner names. Infer a renamed Windows runner only in a runner layout."""
    if not directory.is_dir():
        return []
    entries = _runner_dir_entries(directory)
    if linux_only:
        return [entry.name for entry in entries if _is_linux_runner_bin(entry)]
    windows_exes = [entry.name for entry in entries if entry.suffix.lower() == ".exe"
                    and not _is_non_runner_exe(entry.name) and entry.is_file()]
    known = {name.lower(): name for name in reversed(windows_exes)
             if any(fnmatchcase(name.lower(), pattern) for pattern in WINDOWS_RUNNER_PATTERNS)}
    if known:
        return sorted(known.values(), key=str.lower)
    if len(windows_exes) == 1 and not _has_raw_game_files(directory):
        if _is_native_runner_dir(directory) or _is_americas_build(directory) or (
            directory.name.lower() == "bin" and not _has_raw_game_files(directory.parent)
            and (_has_runner_markers(directory) or _has_runner_markers(directory.parent))
        ):
            return windows_exes
    if not primary_only:
        return [entry.name for entry in entries if _is_linux_runner_bin(entry)]
    return []


def _vodka_config_paths() -> Iterable[Tuple[Path, Optional[Path]]]:
    appdata = os.environ.get("APPDATA")
    if appdata:
        yield Path(appdata) / "app.skuza.vodka" / "launcher-config.json", None
    for root in _linux_vodka_config_roots():
        yield root / "app.skuza.vodka" / "launcher-config.json", None
    for prefix in _wine_prefixes():
        for user in _runner_dir_entries(prefix / "drive_c" / "users"):
            yield user / "AppData" / "Roaming" / "app.skuza.vodka" / "launcher-config.json", prefix


def _configured_vodka_exes() -> Iterable[Path]:
    for config_path, prefix in _vodka_config_paths():
        try:
            config = json.loads(config_path.read_text(encoding="utf-8-sig"))
            paths = config.get("paths") if isinstance(config, dict) else None
            raw_exe = paths.get("larpExe") if isinstance(paths, dict) else None
            if not isinstance(raw_exe, str) or not raw_exe or "\0" in raw_exe:
                continue
            exe = Path(raw_exe)
            if prefix is not None:
                windows_path = PureWindowsPath(raw_exe)
                if windows_path.is_absolute():
                    drive = windows_path.drive.lower()
                    if drive == "c:":
                        exe = prefix / "drive_c" / Path(*windows_path.parts[1:])
                    elif drive == "z:" and os.name != "nt":
                        exe = Path("/") / Path(*windows_path.parts[1:])
            if exe.is_absolute() and (
                exe.suffix.lower() == ".exe" or exe.name.lower() == "vodka"
                or fnmatchcase(exe.name.lower(), "vodka-linux*")
            ):
                yield exe
        except (OSError, ValueError, RecursionError):
            continue


def _configured_vodka_exe() -> Optional[Path]:
    return next(iter(_configured_vodka_exes()), None)


def _configured_vodka_runners(*, linux_only: bool) -> Iterable[Path]:
    for exe in _configured_vodka_exes():
        try:
            windows_runner = fnmatchcase(exe.name.lower(), "vodka*.exe") and not _is_non_runner_exe(exe.name)
            if exe.is_file() and (_is_linux_runner_bin(exe) if linux_only else windows_runner):
                yield exe.parent.resolve()
        except (OSError, ValueError, RuntimeError):
            continue


def _appdata_roots() -> Iterable[Path]:
    for variable in ("LOCALAPPDATA", "APPDATA"):
        value = os.environ.get(variable)
        if value:
            yield Path(value)


def _runner_folders(root: Path) -> Iterable[Path]:
    """Try the package itself, then release package and Rust output directories."""
    if root.is_dir():
        yield root
        for subdir in ("bin", "native", "engine", "runtime", "nightly", "stable", *RUST_OUTPUT_FOLDERS):
            yield root / subdir
        # PengVIn nightlies and launcher version trees keep the ELF under
        # launcher/versions/<ver>/bin or versions/<ver>, not next to the root.
        for versions_root in (
            root / "launcher" / "versions",
            root / "versions",
            root / "launcher" / "nightly",
        ):
            if not versions_root.is_dir():
                continue
            yield versions_root
            for child in _runner_dir_entries(versions_root):
                if child.is_dir() and _is_safe_version_token(child.name):
                    yield child
                    yield child / "bin"
        for build_root in (
            root / "target",
            root / "target" / "x86_64-pc-windows-msvc",
            root / "target" / "x86_64-unknown-linux-gnu",
            root / "runtime" / "target",
        ):
            if build_root.is_dir():
                yield from (build_root / output for output in RUST_OUTPUT_FOLDERS)


def _is_runner_folder_name(name: str) -> bool:
    return any(fnmatchcase(name.lower(), pattern) for pattern in RUNNER_FOLDER_PATTERNS)


def _launcher_kind(root: Path) -> str:
    name = root.name.lower()
    if name in LAUNCHER_FOLDERS:
        return name
    if name in ("minixs launcher", "minixs-launcher", "minivi launcher", "minivi-launcher"):
        return "minixs-launcher"
    if (root / "Ignition.exe").is_file():
        return "ignition"
    if (root / "LarpLauncher.exe").is_file():
        return "larplauncher"
    return ""


def _runner_packages(root: Path) -> Iterable[Path]:
    bogdy_root = _bogdy_launcher_root_from(root)
    if bogdy_root is not None:
        for folder, _exe, _version, _pref in _iter_bogdy_versions(bogdy_root):
            yield folder
        return
    yield root
    launcher = _launcher_kind(root)
    if launcher == "americaslauncher":
        for sources in _americas_sources(root):
            yield from (path for path in _runner_dir_entries(sources) if path.is_dir())
    elif root.name.lower() in ("app.skuza.vodka", "vodka", "vodka launcher", "vodka-launcher"):
        for subdir in ("runners", "builds", "runtime"):
            container = root / subdir
            yield container
            yield from (child for child in _runner_dir_entries(container) if child.is_dir())
    elif launcher in ("xsemu", "vilauncher", "vicelauncher", "minixs-launcher"):
        subdir = {"xsemu": "runners", "vilauncher": "target", "vicelauncher": "ports", "minixs-launcher": "builds"}[launcher]
        containers = [root / subdir]
        if launcher == "vilauncher":
            custom = _configured_launcher_dir(root / "settings.json", "install_dir")
            if custom is not None:
                containers.append(custom / "target")
        if launcher == "vicelauncher":
            custom = _configured_launcher_dir(root / "settings.json", "WorkspaceRoot", "workspaceRoot")
            if custom is not None:
                containers.append(custom)
        for container in containers:
            for package in _runner_dir_entries(container):
                if package.is_dir():
                    if launcher == "vicelauncher":
                        yield package / "app"
                        yield package / "game"
                    else:
                        yield package
    for child in _runner_dir_entries(root):
        if child.is_dir() and (launcher in ("ignition", "larplauncher", "larp-launcher")
                               or _is_runner_folder_name(child.name)):
            yield child


def _runner_locations(root: Path, *, linux_only: bool = False) -> Iterable[Tuple[Path, List[str]]]:
    for package in _runner_packages(root):
        packages = [package]
        if package != root:
            packages.extend(child for child in _runner_dir_entries(package)
                            if child.is_dir() and _is_runner_folder_name(child.name))
        for nested in packages:
            for folder in _runner_folders(nested):
                exes = _find_runner_executables(folder, primary_only=not linux_only, linux_only=linux_only)
                if exes or (not linux_only and _is_native_runner_dir(folder)):
                    yield folder, exes


def _bundle_platform_hint(bundle: Optional[str]) -> Optional[str]:
    if not bundle:
        return None
    bundle_path = Path(bundle)
    low = bundle_path.name.lower()
    if low.endswith((".tar.gz", ".tgz")):
        return "linux"
    if low.endswith(".zip"):
        return "windows"
    if bundle_path.is_dir():
        has_linux = (bundle_path / "libvise_core.so").is_file()
        has_win = (bundle_path / "vise_core.dll").is_file() or (bundle_path / "xinput1_4.dll").is_file()
        if has_linux and not has_win:
            return "linux"
        if has_win and not has_linux:
            return "windows"
    return None


def _linux_vodka_config_roots() -> Iterable[Path]:
    if os.environ.get("XDG_CONFIG_HOME"):
        yield Path(os.environ["XDG_CONFIG_HOME"])
    if os.environ.get("HOME"):
        home = Path(os.environ["HOME"])
        yield home / ".config"
        yield home / ".var" / "app" / "app.skuza.vodka" / "config"


def _steam_roots(home: Path) -> Iterable[Path]:
    yield home / ".local" / "share" / "Steam"
    yield home / ".steam" / "steam"
    yield home / ".var" / "app" / "com.valvesoftware.Steam" / "data" / "Steam"


def _wine_prefixes() -> Iterable[Path]:
    wineprefix = os.environ.get("WINEPREFIX")
    if wineprefix:
        yield Path(wineprefix)
    compat = os.environ.get("STEAM_COMPAT_DATA_PATH")
    if compat:
        yield Path(compat) / "pfx"
    home_env = os.environ.get("HOME")
    if not home_env:
        return
    home = Path(home_env)
    yield home / ".wine"
    for steam in _steam_roots(home):
        for app in _runner_dir_entries(steam / "steamapps" / "compatdata"):
            if app.name.isdigit() and app.is_dir():
                yield app / "pfx"


def _linux_runner_search_roots() -> Iterable[Tuple[Path, bool]]:
    """Yield (directory, direct_scan) pairs for Linux / SteamOS / PengVIn runner discovery."""
    seen: set[Path] = set()

    def _emit(candidate: Path, direct: bool) -> Optional[Tuple[Path, bool]]:
        if not candidate.is_dir():
            return None
        try:
            resolved = candidate.resolve()
        except OSError:
            return None
        if resolved in seen:
            return None
        seen.add(resolved)
        return resolved, direct

    pengvin_env = os.environ.get("PENGVIN_DIR", "").strip()
    if pengvin_env:
        item = _emit(Path(pengvin_env), True)
        if item is not None:
            yield item

    custom_dirs = os.environ.get("VISE_LINUX_RUNNERS_DIR", "").strip()
    if custom_dirs:
        for part in custom_dirs.split(os.pathsep):
            part = part.strip()
            if not part:
                continue
            base = Path(part)
            item = _emit(base, True)
            if item is not None:
                yield item
            for child in _runner_dir_entries(base):
                if child.is_dir():
                    child_item = _emit(child, True)
                    if child_item is not None:
                        yield child_item

    containers: List[Path] = []
    xdg_data = os.environ.get("XDG_DATA_HOME", "").strip()
    if xdg_data:
        containers.append(Path(xdg_data))
    home_env = os.environ.get("HOME", "").strip()
    if home_env:
        home = Path(home_env)
        containers.extend(
            [
                home,
                home / "Games",
                home / "games",
                home / "Downloads",
                home / "opt",
                home / ".local" / "share",
                home / ".local" / "opt",
                home / ".var" / "app" / "app.skuza.vodka" / "data",
            ]
        )
        containers.extend(steam / "steamapps" / "common" for steam in _steam_roots(home))
        for candidate in (home / "pengvin", home / "PengVIn"):
            item = _emit(candidate, True)
            if item is not None:
                yield item
        var_apps = home / ".var" / "app"
        if var_apps.is_dir():
            for child in _runner_dir_entries(var_apps):
                if child.is_dir() and "pengvin" in child.name.lower():
                    item = _emit(child, True)
                    if item is not None:
                        yield item
    if xdg_data:
        for candidate in (Path(xdg_data) / "pengvin", Path(xdg_data) / "PengVIn"):
            item = _emit(candidate, True)
            if item is not None:
                yield item
    if os.name != "nt" and not os.environ.get("VISE_SKIP_SYSTEM_SCAN"):
        containers.append(Path("/opt"))

    # VODKA launcher data, native installs and Wine/Proton's Windows directories.
    for config_root in _linux_vodka_config_roots():
        containers.append(config_root)
    for prefix in _wine_prefixes():
        drive = prefix / "drive_c"
        containers.extend((drive, drive / "Games", drive / "Program Files", drive / "Program Files (x86)"))
        for user in _runner_dir_entries(drive / "users"):
            if user.is_dir():
                containers.extend((user / "Games", user / "Downloads", user / "AppData" / "Local",
                                   user / "AppData" / "Local" / "Programs", user / "AppData" / "Roaming"))
    for container in containers:
        if not container.is_dir():
            continue
        item = _emit(container, True)
        if item is not None:
            yield item
        for child in _runner_dir_entries(container):
            name = child.name.lower()
            if child.is_dir() and (
                name in LAUNCHER_FOLDERS or name.startswith("nativ64") or _is_runner_folder_name(name)
            ):
                item = _emit(child, False)
                if item is not None:
                    yield item


def _detect_pengvin_context(
    target_dir: Path, runner_exes: Sequence[str], platform: str
) -> Optional[Dict[str, Any]]:
    """Detect PengVIn runner installations (both Proton/Wine run.sh and native Linux ELF)."""
    ancestors: List[Path] = [target_dir]
    cur = target_dir
    for _ in range(3):
        parent = cur.parent
        if parent == cur:
            break
        ancestors.append(parent)
        cur = parent

    has_pengvin_bin = any(fnmatchcase(exe.lower(), "pengvin*") for exe in runner_exes)
    pengvin_root: Optional[Path] = None
    run_sh: Optional[Path] = None

    for anc in ancestors:
        if (anc / "pengvin.toml").is_file() or fnmatchcase(anc.name.lower(), "pengvin*"):
            pengvin_root = anc
        if run_sh is None and (anc / "run.sh").is_file():
            run_sh = anc / "run.sh"

    if pengvin_root is None and has_pengvin_bin:
        pengvin_root = target_dir

    run_sh_text = ""
    if run_sh is not None:
        try:
            run_sh_text = run_sh.read_text(encoding="utf-8", errors="replace")[:65536]
        except OSError:
            run_sh_text = ""
        if pengvin_root is None and "pengvin" in run_sh_text.lower():
            pengvin_root = run_sh.parent

    if pengvin_root is None:
        return None

    win_exes = [e for e in runner_exes if e.lower().endswith(".exe")]
    linux_bins = [e for e in runner_exes if not e.lower().endswith(".exe")]

    if win_exes and not linux_bins:
        runner_mode = "proton"
        primary_bin = win_exes[0]
    elif linux_bins and not win_exes:
        runner_mode = "native"
        primary_bin = linux_bins[0]
    else:
        runner_mode = "proton" if platform == "windows" else "native"
        primary_bin = runner_exes[0] if runner_exes else ("pengvin.exe" if runner_mode == "proton" else "pengvin")

    run_sh_has_xinput = "xinput1_4" in run_sh_text.lower() if run_sh_text else False
    if runner_mode == "proton":
        if run_sh is not None:
            launch_hint = (
                f"cd \"{run_sh.parent}\" && ./run.sh play "
                f"'WINEDLLOVERRIDES={PENGVIN_PROTON_WINEDLLOVERRIDES}'"
            )
        else:
            launch_hint = (
                f"WINEDLLOVERRIDES=\"xinput1_4=n,b\" wine \"{target_dir / primary_bin}\""
            )
    else:
        launch_hint = (
            f"LD_PRELOAD=\"{target_dir / 'libvise_core.so'}\" \"{target_dir / primary_bin}\""
            f"  (or \"{target_dir / _RUN_WITH_VISE_REL}\")"
        )

    return {
        "detected": True,
        "mode": runner_mode,
        "root": str(pengvin_root),
        "binary": primary_bin,
        "run_sh": str(run_sh) if run_sh is not None else None,
        "run_sh_has_xinput_override": run_sh_has_xinput,
        "launch_hint": launch_hint,
    }


def _detect_install_runner(platform: str, bundle: Optional[str] = None) -> Path:
    effective_platform = (
        platform
        if platform in ("windows", "linux")
        else (_bundle_platform_hint(bundle) or ("windows" if os.name == "nt" else "linux"))
    )
    found: set[Path] = set()
    if effective_platform != "linux":
        found.update(_configured_vodka_runners(linux_only=False))
        xsemu_runners = Path(os.environ.get("XSEMU_RUNNERS_DIR", ""))
        if xsemu_runners.is_absolute():
            for package in _runner_dir_entries(xsemu_runners):
                found.update(folder.resolve() for folder, _ in _runner_locations(package))
        for path in _appdata_roots():
            for container in (path, path / "Programs"):
                for root in _runner_dir_entries(container):
                    if root.is_dir() and (root.name.lower() in LAUNCHER_FOLDERS or _is_runner_folder_name(root.name)):
                        found.update(folder.resolve() for folder, _ in _runner_locations(root))
        _apply_bogdy_discovery_preference(found)
        if (
            os.name != "nt"
            or os.environ.get("PENGVIN_DIR")
            or os.environ.get("VISE_LINUX_RUNNERS_DIR")
            or os.environ.get("XDG_DATA_HOME")
            or os.environ.get("XDG_CONFIG_HOME")
            or os.environ.get("WINEPREFIX")
            or os.environ.get("STEAM_COMPAT_DATA_PATH")
        ):
            for root, _ in _linux_runner_search_roots():
                found.update(folder.resolve() for folder, _ in _runner_locations(root, linux_only=False))
        if not found:
            roots = {Path.cwd()}
            if bundle:
                bundle_path = Path(bundle)
                if bundle_path.exists():
                    roots.add(bundle_path.resolve().parent)
            for root in roots:
                found.update(folder.resolve() for folder, _ in _runner_locations(root))
    else:
        found.update(_configured_vodka_runners(linux_only=True))
        for root, _ in _linux_runner_search_roots():
            found.update(folder.resolve() for folder, _ in _runner_locations(root, linux_only=True))
        if platform == "auto" and _bundle_platform_hint(bundle) is None:
            found.update(_configured_vodka_runners(linux_only=False))
            for root, _ in _linux_runner_search_roots():
                found.update(folder.resolve() for folder, _ in _runner_locations(root))
        if not found:
            roots = {Path.cwd()}
            if bundle:
                bundle_path = Path(bundle)
                if bundle_path.exists():
                    roots.add(bundle_path.resolve().parent)
            for root in roots:
                found.update(folder.resolve() for folder, _ in _runner_locations(root, linux_only=True))
                if platform == "auto" and _bundle_platform_hint(bundle) is None:
                    found.update(folder.resolve() for folder, _ in _runner_locations(root))
    candidates = sorted(found)
    if len(candidates) == 1:
        return candidates[0]
    if candidates:
        locations = "\n  ".join(str(path) for path in candidates)
        raise CliError(f"Multiple runner folders found. Choose one with --target:\n  {locations}")
    raise CliError("No runner folder was auto-detected. Pass --target <runner_dir>.")


def resolve_runner_dir(raw_path: str) -> Tuple[Path, Path, bool, List[str]]:
    """Resolve runner directory with automatic subfolder redirect matching Install-VISE.cmd.

    Returns (resolved_dir, requested_dir, redirected, runner_executables).
    """
    requested_dir = Path(raw_path).resolve()
    if not requested_dir.is_dir():
        raise CliError(f"Target runner directory does not exist: '{requested_dir}'")

    for linux_only in (False, True):
        iterator = _runner_locations(requested_dir, linux_only=linux_only)
        launcher_like = bool(_launcher_kind(requested_dir) or _bogdy_launcher_root_from(requested_dir))
        if launcher_like:
            located = _narrow_bogdy_locations(requested_dir, list(iterator))
        else:
            first = next(iterator, None)
            located = [first] if first else []
        if not located:
            continue
        candidate, exes = located[0]
        resolved = candidate.resolve()
        if resolved != requested_dir and launcher_like:
            matches = {item[0].resolve() for item in located}
            if len(matches) > 1:
                choices = "\n  ".join(str(folder) for folder in sorted(matches))
                raise CliError(f"Multiple runner folders found. Choose one with --target:\n  {choices}")
        return resolved, requested_dir, resolved != requested_dir, exes

    fallback_exes = _find_runner_executables(requested_dir, primary_only=False)
    return requested_dir, requested_dir, False, fallback_exes


def _explicit_dir_values(args: argparse.Namespace, *, positional: bool) -> List[str]:
    values: List[str] = []
    if positional:
        pos = getattr(args, "runner_dir", None)
        if isinstance(pos, str) and pos.strip():
            values.append(pos.strip())
    for attr in ("target", "target_opt", "game_dir", "runner_dir_alias"):
        value = getattr(args, attr, None)
        if isinstance(value, str) and value.strip():
            values.append(value.strip())
    return values


def _dirs_match(left: str, right: str) -> bool:
    try:
        return Path(left).expanduser().resolve() == Path(right).expanduser().resolve()
    except OSError:
        return os.path.normcase(os.path.abspath(os.path.expanduser(left))) == os.path.normcase(
            os.path.abspath(os.path.expanduser(right))
        )


def _optional_explicit_target(args: argparse.Namespace) -> Optional[str]:
    """One of --target / --game-dir / --runner-dir, or None when all are omitted."""
    values = _explicit_dir_values(args, positional=False)
    if not values:
        return None
    chosen = values[0]
    for value in values[1:]:
        if not _dirs_match(chosen, value):
            raise CliError("Use only one of --target, --game-dir, and --runner-dir.")
    return chosen


def _safe_runner_basename(name: str) -> str:
    candidate = Path(name).name
    if _RUNNER_BASENAME_RE.fullmatch(candidate):
        return candidate
    return ""


def _pick_linux_launch_bin(runner_exes: Sequence[str]) -> str:
    linux_bins = [name for name in runner_exes if not name.lower().endswith(".exe")]
    pengvin_bins = [name for name in linux_bins if fnmatchcase(name.lower(), "pengvin*")]
    for group in (pengvin_bins, linux_bins):
        for name in group:
            safe = _safe_runner_basename(name)
            if safe:
                return safe
    return "pengvin"


def _run_with_vise_bytes(binary: str) -> bytes:
    safe = _safe_runner_basename(binary) or "pengvin"
    script = """#!/bin/sh
# vise-run-with-vise
# Do not import libvise_core.so or plugins/libvise-luau.so as PengVIn launcher
# plugins. PengVIn's plugin UI uses a different ABI and reports
# "Built for an old PengVIn".
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P)"
export VISE_ROOT_DIR="$ROOT"
export VISE_LINUX_TARGET_COMM="@@BIN@@"
case ":${LD_PRELOAD-}:" in
*"$ROOT/libvise_core.so:"*) ;;
*)
    if [ -n "${LD_PRELOAD-}" ]; then
        LD_PRELOAD="$ROOT/libvise_core.so:$LD_PRELOAD"
    else
        LD_PRELOAD="$ROOT/libvise_core.so"
    fi
    export LD_PRELOAD
    ;;
esac
exec "$ROOT/@@BIN@@" "$@"
"""
    return script.replace("@@BIN@@", safe).encode("utf-8")


def _extract_runner_dir_arg(args: argparse.Namespace) -> str:
    """Support positional <runner_dir> and --target / --game-dir / --runner-dir."""
    values = _explicit_dir_values(args, positional=True)
    if not values:
        raise CliError(
            "Missing runner directory. Pass <runner_dir>, --target, --game-dir, or --runner-dir."
        )
    chosen = values[0]
    for value in values[1:]:
        if not _dirs_match(chosen, value):
            raise CliError("Use only one of <runner_dir>, --target, --game-dir, and --runner-dir.")
    return chosen


def _validate_bundle_manifest_json(path: Path) -> Dict[str, Any]:
    """Read and validate vise-bundle.json (schema vise.bundle_manifest.v1)."""
    info: Dict[str, Any] = {
        "path": str(path),
        "present": path.is_file(),
        "valid": False,
        "schema": None,
        "version": None,
        "platform": None,
        "target_build": None,
        "abi": None,
        "entry_proxy": None,
        "core_library": None,
        "compat_libraries": [],
        "bundled_plugins": [],
        "preserved_user_files": [],
        "error": None,
    }
    if not info["present"]:
        return info

    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        info["error"] = f"Failed to parse vise-bundle.json: {exc}"
        return info

    if not isinstance(data, dict):
        info["error"] = "vise-bundle.json root must be a JSON object."
        return info

    info["schema"] = data.get("schema")
    info["version"] = data.get("version")
    info["platform"] = data.get("platform")
    info["target_build"] = data.get("target_build")
    info["abi"] = data.get("abi")
    info["entry_proxy"] = data.get("entry_proxy")
    info["core_library"] = data.get("core_library")
    if isinstance(data.get("compat_libraries"), list):
        info["compat_libraries"] = [str(c) for c in data["compat_libraries"]]
    if isinstance(data.get("bundled_plugins"), list):
        info["bundled_plugins"] = [str(p) for p in data["bundled_plugins"]]
    if isinstance(data.get("preserved_user_files"), list):
        info["preserved_user_files"] = [str(p) for p in data["preserved_user_files"]]

    errors: List[str] = []
    if info["schema"] != "vise.bundle_manifest.v1":
        errors.append(
            f"unexpected schema '{info['schema']}' (expected 'vise.bundle_manifest.v1')"
        )
    for req_key in ("version", "target_build", "abi"):
        val = info[req_key]
        if not isinstance(val, str) or not val.strip():
            errors.append(f"missing or empty '{req_key}'")

    if errors:
        info["error"] = "; ".join(errors)
        return info

    info["valid"] = True
    return info


def _is_ignored_stream_file(name: str) -> bool:
    """Matches plugins/vise-vfs/src/stream_index.hpp is_ignored_stream_file."""
    dot = name.rfind(".")
    if dot > 0 and dot + 1 < len(name):
        ext = name[dot + 1 :].lower()
        return ext in STREAM_IGNORED_EXTENSIONS
    return name.lower() == "readme"


def _scan_mods(target_dir: Path) -> Dict[str, Any]:
    """Scan mods/ Layer 1 loose overrides and mods/stream/ Layer 2 streaming assets."""
    mods_dir = target_dir / "mods"
    stream_dir = mods_dir / "stream"
    exists = mods_dir.is_dir() and not mods_dir.is_symlink()

    layer1: List[Dict[str, Any]] = []
    layer2: List[Dict[str, Any]] = []
    mounts_set: set[str] = set()
    layer1_bytes = 0
    layer2_bytes = 0
    layer1_long_paths = 0
    layer2_long_paths = 0
    layer2_rsc8_valid = 0
    layer2_non_rsc8 = 0
    skipped_stream_ignored = 0

    def _walk_layer1(current: Path, mount_raw: str, rel_subparts: List[str]) -> None:
        nonlocal layer1_bytes, layer1_long_paths
        try:
            entries = sorted(current.iterdir(), key=lambda p: p.name.lower())
        except OSError:
            return
        for entry in entries:
            is_sym = entry.is_symlink()
            if entry.is_dir() and not is_sym:
                _walk_layer1(entry, mount_raw, rel_subparts + [entry.name])
                continue
            if not is_sym and not entry.is_file():
                continue
            subparts = rel_subparts + [entry.name]
            mount_low = mount_raw.lower()
            vfs_path = f"{mount_low}:/" + "/".join(p.lower() for p in subparts)
            rel_posix = "/".join([mount_raw] + subparts)
            local_str = str(entry)
            path_bytes = len(local_str.encode("utf-8", errors="replace"))
            too_long = path_bytes > VFS_MAX_LOCAL_PATH_BYTES
            size_bytes = 0
            if not is_sym:
                try:
                    size_bytes = entry.stat().st_size
                except OSError:
                    size_bytes = 0
            layer1_bytes += size_bytes
            if too_long:
                layer1_long_paths += 1
            mounts_set.add(mount_low)
            layer1.append(
                {
                    "vfs_path": vfs_path,
                    "mount": mount_low,
                    "rel_path": rel_posix,
                    "local_path": local_str,
                    "size_bytes": size_bytes,
                    "path_bytes": path_bytes,
                    "path_ok": (not too_long) and (not is_sym),
                    "path_too_long": too_long,
                    "is_symlink": is_sym,
                }
            )

    def _walk_layer2(current: Path, rel_parts: List[str]) -> None:
        nonlocal layer2_bytes, layer2_long_paths, layer2_rsc8_valid, layer2_non_rsc8, skipped_stream_ignored
        try:
            entries = sorted(current.iterdir(), key=lambda p: p.name.lower())
        except OSError:
            return
        for entry in entries:
            is_sym = entry.is_symlink()
            if entry.is_dir() and not is_sym:
                _walk_layer2(entry, rel_parts + [entry.name])
                continue
            if not is_sym and not entry.is_file():
                continue
            if _is_ignored_stream_file(entry.name):
                skipped_stream_ignored += 1
                continue
            rel_posix = "/".join(rel_parts + [entry.name])
            dot = entry.name.rfind(".")
            if dot > 0 and dot + 1 < len(entry.name):
                stem = entry.name[:dot].lower()
                ext = entry.name[dot + 1 :].lower()
            else:
                stem = entry.name.lower()
                ext = ""
            local_str = str(entry)
            path_bytes = len(local_str.encode("utf-8", errors="replace"))
            too_long = path_bytes > VFS_MAX_LOCAL_PATH_BYTES
            size_bytes = 0
            is_rsc8 = False
            magic_hex: Optional[str] = None
            if not is_sym:
                try:
                    size_bytes = entry.stat().st_size
                    with entry.open("rb") as fh:
                        hdr = fh.read(4)
                    if len(hdr) == 4:
                        magic_u32 = struct.unpack_from("<I", hdr, 0)[0]
                        magic_hex = f"0x{magic_u32:08X}"
                        is_rsc8 = magic_u32 == RSC8_MAGIC
                except OSError:
                    size_bytes = 0
            layer2_bytes += size_bytes
            if too_long:
                layer2_long_paths += 1
            if is_rsc8:
                layer2_rsc8_valid += 1
            else:
                layer2_non_rsc8 += 1
            layer2.append(
                {
                    "rel_path": rel_posix,
                    "name": entry.name,
                    "stem": stem,
                    "ext": ext,
                    "local_path": local_str,
                    "size_bytes": size_bytes,
                    "path_bytes": path_bytes,
                    "path_ok": (not too_long) and (not is_sym),
                    "path_too_long": too_long,
                    "is_rsc8": is_rsc8,
                    "magic_hex": magic_hex,
                    "is_symlink": is_sym,
                }
            )

    if exists:
        try:
            top_entries = sorted(mods_dir.iterdir(), key=lambda p: p.name.lower())
        except OSError:
            top_entries = []
        for top in top_entries:
            if top.is_symlink() or not top.is_dir():
                continue
            if top.name.lower() == "stream":
                continue
            _walk_layer1(top, top.name, [])

        if stream_dir.is_dir() and not stream_dir.is_symlink():
            _walk_layer2(stream_dir, [])

    return {
        "mods_dir": str(mods_dir),
        "stream_dir": str(stream_dir),
        "exists": exists,
        "stream_exists": stream_dir.is_dir() and not stream_dir.is_symlink(),
        "layer1_count": len(layer1),
        "layer1_mounts": sorted(mounts_set),
        "layer1_bytes": layer1_bytes,
        "layer1_long_paths": layer1_long_paths,
        "layer2_count": len(layer2),
        "layer2_bytes": layer2_bytes,
        "layer2_rsc8_valid": layer2_rsc8_valid,
        "layer2_non_rsc8": layer2_non_rsc8,
        "layer2_long_paths": layer2_long_paths,
        "skipped_stream_ignored": skipped_stream_ignored,
        "total_files": len(layer1) + len(layer2),
        "total_bytes": layer1_bytes + layer2_bytes,
        "layer1": layer1,
        "layer2": layer2,
    }


def _validate_profile_json(path: Path) -> Tuple[bool, Dict[str, Any], Optional[str]]:
    if not path.is_file():
        return False, {}, f"Missing build profile '{path.name}'."
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        return False, {}, f"Failed to parse '{path.name}': {exc}"

    if not isinstance(data, dict):
        return False, {}, f"'{path.name}' root must be a JSON object."
    if data.get("schema") != "vise.profile.v1":
        return (
            False,
            data,
            f"'{path.name}' has unexpected schema '{data.get('schema')}' (expected 'vise.profile.v1').",
        )
    missing = [k for k in ("build", "executable", "pe_image_size", "coff_timestamp") if k not in data]
    if missing:
        return False, data, f"'{path.name}' missing required key(s): {', '.join(missing)}."
    hook = (data.get("hooks") or {}).get("script_tick")
    if not isinstance(hook, dict) or not hook.get("rva") or not hook.get("prologue"):
        return False, data, f"'{path.name}' missing valid hooks.script_tick descriptor."
    return True, data, None


def _validate_natives_json(path: Path) -> Tuple[bool, Dict[str, Any], Optional[str]]:
    if not path.is_file():
        return False, {}, f"Missing native catalog '{path.name}'."
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        return False, {}, f"Failed to parse '{path.name}': {exc}"

    if not isinstance(data, dict):
        return False, {}, f"'{path.name}' root must be a JSON object."
    if data.get("schema") != "vise.native_map.v1":
        return (
            False,
            {},
            f"'{path.name}' has unexpected schema '{data.get('schema')}' (expected 'vise.native_map.v1').",
        )
    natives = data.get("natives")
    if not isinstance(natives, list) or len(natives) == 0:
        return False, {}, f"'{path.name}' has empty or invalid 'natives' array."

    malformed = 0
    for entry in natives:
        if (
            not isinstance(entry, dict)
            or not isinstance(entry.get("hash"), str)
            or not isinstance(entry.get("name"), str)
            or not isinstance(entry.get("rva"), str)
        ):
            malformed += 1
    if malformed > 0:
        return False, {"count": len(natives)}, f"'{path.name}' has {malformed} malformed native entry/entries."

    summary = {
        "schema": data.get("schema"),
        "build": data.get("build"),
        "count": len(natives),
    }
    return True, summary, None


def _scan_plugins(plugins_dir: Path) -> List[Dict[str, Any]]:
    results: List[Dict[str, Any]] = []
    pairs = [(plugins_dir, "enabled"), (plugins_dir / ".disabled", "disabled")]
    for directory, state in pairs:
        if not directory.is_dir():
            continue
        for entry in sorted(directory.iterdir(), key=lambda p: p.name.lower()):
            if not entry.is_file():
                continue
            ext = entry.suffix.lower()
            if ext not in (".asi", ".so"):
                continue
            binfo = inspect_binary_file(entry)
            if binfo.exports_vise_plugin_init:
                compat_layer = "vise"
            elif binfo.exports_shvi_plugin_load:
                compat_layer = "scripthook-vi"
            elif binfo.imports_vicehook_dll:
                compat_layer = "vicehook"
            else:
                compat_layer = "plain"
            results.append(
                {
                    "name": entry.name,
                    "state": state,
                    "path": str(entry),
                    "size_bytes": entry.stat().st_size,
                    "format": binfo.format,
                    "arch": binfo.arch,
                    "valid_binary": binfo.valid,
                    "binary_error": binfo.error,
                    "exports_vise_plugin_init": binfo.exports_vise_plugin_init,
                    "exports_vise_plugin_shutdown": binfo.exports_vise_plugin_shutdown,
                    "exports_vise_luau_watch": binfo.exports_vise_luau_watch,
                    "exports_shvi_plugin_load": binfo.exports_shvi_plugin_load,
                    "imports_vicehook_dll": binfo.imports_vicehook_dll,
                    "compat_layer": compat_layer,
                }
            )
    return results


def _inspect_plugins_layout(plugins_dir: Path) -> Dict[str, Any]:
    """Inspect plugins/ and plugins/.disabled/ for basename collisions, broken symlinks, and zero-byte binaries."""
    info: Dict[str, Any] = {
        "broken_symlinks": [],
        "zero_byte_plugins": [],
        "basename_conflicts": [],
        "enabled_disabled_conflicts": [],
    }
    if not plugins_dir.is_dir():
        return info

    enabled_by_stem: Dict[str, List[Path]] = {}
    enabled_by_lower_name: Dict[str, Path] = {}
    pairs = [(plugins_dir, "enabled"), (plugins_dir / ".disabled", "disabled")]

    for directory, state in pairs:
        if not directory.is_dir():
            continue
        try:
            entries = sorted(directory.iterdir(), key=lambda p: p.name.lower())
        except OSError:
            continue
        for entry in entries:
            is_sym = entry.is_symlink()
            if is_sym and not entry.exists():
                try:
                    link_target = os.readlink(entry)
                except OSError:
                    link_target = "<unreadable>"
                info["broken_symlinks"].append(
                    {
                        "name": entry.name,
                        "path": str(entry),
                        "target": link_target,
                        "state": state,
                    }
                )
                continue
            if not entry.is_file():
                continue
            ext = entry.suffix.lower()
            if ext not in (".asi", ".so"):
                continue
            try:
                size_bytes = entry.stat().st_size
            except OSError:
                size_bytes = 0
            if size_bytes == 0:
                info["zero_byte_plugins"].append(
                    {
                        "name": entry.name,
                        "path": str(entry),
                        "state": state,
                    }
                )
            if state == "enabled":
                enabled_by_stem.setdefault(entry.stem.lower(), []).append(entry)
                enabled_by_lower_name[entry.name.lower()] = entry
            else:
                if entry.name.lower() in enabled_by_lower_name:
                    info["enabled_disabled_conflicts"].append(
                        {
                            "name": entry.name,
                            "enabled_path": str(enabled_by_lower_name[entry.name.lower()]),
                            "disabled_path": str(entry),
                        }
                    )

    for stem_lower, group in sorted(enabled_by_stem.items()):
        if len(group) < 2:
            continue
        ext_counts: Dict[str, int] = {}
        for item in group:
            e = item.suffix.lower()
            ext_counts[e] = ext_counts.get(e, 0) + 1
        same_extension = any(cnt >= 2 for cnt in ext_counts.values())
        info["basename_conflicts"].append(
            {
                "stem": stem_lower,
                "names": [item.name for item in group],
                "paths": [str(item) for item in group],
                "same_extension": same_extension,
                "severity": "error" if same_extension else "warn",
            }
        )

    return info


def _extract_luau_require_calls(raw_bytes: bytes) -> List[Tuple[int, str]]:
    """Extract string-literal require(...) targets from Luau source, ignoring comments."""
    if b"\x00" in raw_bytes:
        return []
    try:
        text = raw_bytes.decode("utf-8")
    except UnicodeDecodeError:
        return []
    if text.startswith("\ufeff"):
        text = text[1:]

    # Match calls only at code positions. A quoted example or method named
    # require is not a request to load a sandbox module.
    pattern = re.compile(
        r"""(?<![\w.:])require\s*(?:\(\s*["']([^"'\n]*)["']\s*\)|["']([^"'\n]*)["'])"""
    )
    positions: List[Tuple[int, int]] = []
    code = list(text)
    i = 0
    line = 1
    while i < len(text):
        start = i
        comment = text.startswith("--", i)
        bracket = _match_long_bracket_open(text, i + 2 if comment else i)
        if bracket is not None:
            equals, body = bracket
            close = "]" + "=" * equals + "]"
            end = text.find(close, body)
            if end < 0:
                break
            i = end + len(close)
        elif comment:
            i = text.find("\n", i + 2)
            if i < 0:
                break
        elif text[i] in ('"', "'", "`"):
            quote = text[i]
            i += 1
            while i < len(text):
                if text[i] == "\\":
                    i += 2
                elif text[i] == quote:
                    i += 1
                    break
                else:
                    i += 1
        else:
            if text.startswith("require", i):
                positions.append((i, line))
            i += 1
        if comment:
            code[start:i] = " " * (i - start)
        line += text.count("\n", start, i)
    stripped = "".join(code)
    calls: List[Tuple[int, str]] = []
    for pos, line in positions:
        match = pattern.match(stripped, pos)
        if match:
            calls.append((line, match[1] if match[1] is not None else match[2]))
    return calls


def _validate_luau_require_target(scripts_dir: Path, target: str) -> Optional[Dict[str, str]]:
    """Validate a Luau require() module name and check its resolution under scripts/lib/<target>.luau.

    Mirrors plugins/luau/src/luau_config.cpp resolve_module_path().
    Returns None when valid and resolvable, otherwise a dict with 'reason' and 'fix'.
    """
    if not target:
        return {
            "reason": "empty module name",
            "fix": "Pass a non-empty module name inside scripts/lib/ to require().",
        }
    if len(target.encode("utf-8", errors="replace")) > LUAU_MAX_MODULE_NAME_BYTES:
        return {
            "reason": f"module name exceeds {LUAU_MAX_MODULE_NAME_BYTES}-byte limit",
            "fix": f"Shorten the require() module name below {LUAU_MAX_MODULE_NAME_BYTES} UTF-8 bytes.",
        }
    if (
        "\x00" in target
        or "\\" in target
        or ":" in target
        or target.startswith("/")
        or target.endswith("/")
    ):
        return {
            "reason": "unsafe module path rejected by vise-luau require() sandbox",
            "fix": "Use a relative '/'-separated module name inside scripts/lib/ (no '..', '\\', ':', or leading/trailing '/').",
        }

    segments = target.split("/")
    if len(segments) > LUAU_MAX_MODULE_DEPTH:
        return {
            "reason": f"module nesting depth ({len(segments)}) exceeds limit of {LUAU_MAX_MODULE_DEPTH}",
            "fix": f"Flatten the module path under scripts/lib/ to at most {LUAU_MAX_MODULE_DEPTH} segments.",
        }
    for seg in segments:
        if not _is_valid_luau_module_segment(seg):
            return {
                "reason": f"invalid module path segment '{seg}'",
                "fix": "Use only ASCII letters, digits, '_', '-', '.' (no '..', leading/trailing '.', or Windows reserved names).",
            }

    lib_dir = scripts_dir / "lib"
    if lib_dir.is_symlink():
        return {
            "reason": "scripts/lib/ is a symlink (rejected by vise-luau require() sandbox)",
            "fix": "Replace scripts/lib/ with a regular directory.",
        }
    if not lib_dir.is_dir():
        return {
            "reason": f"missing module 'scripts/lib/{target}.luau' (scripts/lib/ directory does not exist)",
            "fix": f"Create 'scripts/lib/{target}.luau' or fix the require('{target}') target.",
        }

    current = lib_dir
    for seg in segments[:-1]:
        current = current / seg
        if current.is_symlink():
            return {
                "reason": f"module directory '{current.relative_to(scripts_dir).as_posix()}' is a symlink (rejected by sandbox)",
                "fix": "Replace symlinked subdirectories under scripts/lib/ with regular directories.",
            }
        if not current.is_dir():
            return {
                "reason": f"missing module 'scripts/lib/{target}.luau'",
                "fix": f"Create 'scripts/lib/{target}.luau' or fix the require('{target}') target.",
            }

    mod_path = current / f"{segments[-1]}.luau"
    if mod_path.is_symlink():
        return {
            "reason": f"module 'scripts/lib/{target}.luau' is a symlink (rejected by vise-luau require() sandbox)",
            "fix": f"Replace symlink 'scripts/lib/{target}.luau' with a regular .luau file.",
        }
    if not mod_path.is_file():
        return {
            "reason": f"missing module 'scripts/lib/{target}.luau'",
            "fix": f"Create 'scripts/lib/{target}.luau' or update require('{target}') to an existing module.",
        }
    return None


def _diagnose_luau_imports(
    scripts_dir: Path, source: bytes, max_bytes: int,
) -> List[Dict[str, Any]]:
    """Follow literal imports once per script, matching the VM's per-script cache."""
    errors: List[Dict[str, Any]] = []
    visited = set()

    def visit(raw: bytes, chain: List[str]) -> None:
        for line, target in _extract_luau_require_calls(raw):
            if target in visited:
                continue
            issue = _validate_luau_require_target(scripts_dir, target)
            if issue is None and target in chain:
                issue = {
                    "reason": "circular require: " + " -> ".join(chain + [target]),
                    "fix": "Move shared definitions to a module outside the cycle.",
                }
            if issue is None and len(chain) >= LUAU_MAX_REQUIRE_DEPTH:
                issue = {
                    "reason": f"require() nesting exceeds {LUAU_MAX_REQUIRE_DEPTH} modules",
                    "fix": "Shorten the chain of nested imports.",
                }
            if issue is None:
                visited_path = scripts_dir / "lib" / (target + ".luau")
                try:
                    with visited_path.open("rb") as stream:
                        data = stream.read(max_bytes + 1)
                    if len(data) <= max_bytes:
                        visit(data, chain + [target])
                except OSError as exc:
                    issue = {"reason": str(exc), "fix": "Check the module's read permissions."}
                visited.add(target)
            if issue is not None:
                errors.append({"line": line, "target": target, "chain": chain, **issue})

    visit(source, [])
    return errors


def _scan_scripts(scripts_dir: Path, max_source_bytes: int = LUAU_MAX_SCRIPT_BYTES) -> List[Dict[str, Any]]:
    results: List[Dict[str, Any]] = []
    pairs = [(scripts_dir, "enabled"), (scripts_dir / ".disabled", "disabled")]
    for directory, state in pairs:
        if not directory.is_dir():
            continue
        for entry in sorted(directory.iterdir(), key=lambda p: p.name.lower()):
            if entry.suffix.lower() != ".luau":
                continue
            is_sym = entry.is_symlink()
            broken_sym = is_sym and not entry.exists()
            if not is_sym and not entry.is_file():
                continue
            if broken_sym:
                size = 0
                broken_requires: List[Dict[str, Any]] = []
            else:
                try:
                    size = entry.stat().st_size
                except OSError:
                    size = 0
                broken_requires = []
                if state == "enabled" and not is_sym and size <= max_source_bytes:
                    try:
                        with entry.open("rb") as stream:
                            raw = stream.read(max_source_bytes + 1)
                    except OSError:
                        raw = b""
                    broken_requires = _diagnose_luau_imports(scripts_dir, raw, max_source_bytes)
            results.append(
                {
                    "name": entry.name,
                    "state": state,
                    "path": str(entry),
                    "size_bytes": size,
                    "over_size_limit": size > max_source_bytes,
                    "is_symlink": is_sym,
                    "broken_symlink": broken_sym,
                    "broken_requires": broken_requires,
                }
            )
    return results


def _is_valid_luau_module_segment(segment: str) -> bool:
    """Matches plugins/luau/src/luau_config.cpp is_valid_module_segment."""
    if not segment or len(segment) > LUAU_MAX_MODULE_SEGMENT_BYTES:
        return False
    if segment.startswith(".") or segment.endswith(".") or ".." in segment:
        return False
    for ch in segment:
        if not (ch.isascii() and (ch.isalnum() or ch in "_-.")):
            return False
    base = segment.split(".", 1)[0].lower()
    if base in WINDOWS_RESERVED_NAMES:
        return False
    return True


def _match_long_bracket_open(text: str, pos: int) -> Optional[Tuple[int, int]]:
    """If text[pos:] begins with `[=*[`, return (eq_count, end_index_after_open)."""
    n = len(text)
    if pos >= n or text[pos] != "[":
        return None
    idx = pos + 1
    while idx < n and text[idx] == "=":
        idx += 1
    if idx < n and text[idx] == "[":
        return (idx - pos - 1, idx + 1)
    return None


def _check_luau_module_syntax_and_safety(raw_bytes: bytes) -> Tuple[List[str], List[str]]:
    """Lightweight zero-dependency Luau syntax and sandbox safety check for scripts/lib/*.luau."""
    syntax_errors: List[str] = []
    safety_warnings: List[str] = []

    if b"\x00" in raw_bytes:
        syntax_errors.append("contains embedded NUL byte")
        return syntax_errors, safety_warnings

    try:
        text = raw_bytes.decode("utf-8")
    except UnicodeDecodeError as exc:
        syntax_errors.append(f"invalid UTF-8 encoding: {exc}")
        return syntax_errors, safety_warnings

    if text.startswith("\ufeff"):
        text = text[1:]

    if not text.strip():
        safety_warnings.append("module is empty")
        return syntax_errors, safety_warnings

    n = len(text)
    i = 0
    line = 1
    stack: List[Tuple[str, int]] = []
    matching_close = {"(": ")", "[": "]", "{": "}"}
    code_chars: List[str] = []
    no_comment_chars: List[str] = []

    while i < n:
        ch = text[i]
        if ch == "\n":
            line += 1
            code_chars.append("\n")
            no_comment_chars.append("\n")
            i += 1
            continue

        # Comments: -- or --[=*[ ... ]=*]
        if ch == "-" and i + 1 < n and text[i + 1] == "-":
            long_open = _match_long_bracket_open(text, i + 2)
            if long_open is not None:
                eq_count, body_start = long_open
                close_tok = "]" + ("=" * eq_count) + "]"
                close_pos = text.find(close_tok, body_start)
                if close_pos == -1:
                    syntax_errors.append(f"unterminated long comment starting at line {line}")
                    break
                segment = text[i : close_pos + len(close_tok)]
                line += segment.count("\n")
                code_chars.append(" ")
                no_comment_chars.append(" ")
                i = close_pos + len(close_tok)
                continue
            # Single-line comment
            nl = text.find("\n", i + 2)
            if nl == -1:
                break
            code_chars.append(" ")
            no_comment_chars.append(" ")
            i = nl
            continue

        # Long string literal: [=*[ ... ]=*]
        if ch == "[":
            long_open = _match_long_bracket_open(text, i)
            if long_open is not None:
                eq_count, body_start = long_open
                close_tok = "]" + ("=" * eq_count) + "]"
                close_pos = text.find(close_tok, body_start)
                if close_pos == -1:
                    syntax_errors.append(f"unterminated long string starting at line {line}")
                    break
                segment = text[i : close_pos + len(close_tok)]
                line += segment.count("\n")
                code_chars.append(" ")
                no_comment_chars.append(segment)
                i = close_pos + len(close_tok)
                continue

        # Quoted strings: "..." or '...'
        if ch in ('"', "'"):
            quote = ch
            start_line = line
            start_i = i
            i += 1
            closed = False
            while i < n:
                c = text[i]
                if c == "\\":
                    if i + 1 < n:
                        if text[i + 1] == "\n":
                            line += 1
                        i += 2
                        continue
                    i += 1
                    continue
                if c == "\n":
                    syntax_errors.append(f"unterminated string literal at line {start_line}")
                    break
                if c == quote:
                    closed = True
                    i += 1
                    break
                i += 1
            if not closed and not syntax_errors:
                syntax_errors.append(f"unterminated string literal at line {start_line}")
            code_chars.append(" ")
            no_comment_chars.append(text[start_i:i])
            continue

        # Luau interpolated strings: `...{expr}...`
        if ch == "`":
            start_line = line
            start_i = i
            i += 1
            interp_depth = 0
            closed = False
            while i < n:
                c = text[i]
                if c == "\n":
                    line += 1
                if c == "\\":
                    if i + 1 < n:
                        if text[i + 1] == "\n":
                            line += 1
                        i += 2
                        continue
                    i += 1
                    continue
                if interp_depth == 0:
                    if c == "`":
                        closed = True
                        i += 1
                        break
                    if c == "{":
                        interp_depth = 1
                else:
                    if c == "{":
                        interp_depth += 1
                    elif c == "}":
                        interp_depth -= 1
                i += 1
            if not closed:
                syntax_errors.append(f"unterminated interpolated string starting at line {start_line}")
            code_chars.append(" ")
            no_comment_chars.append(text[start_i:i])
            continue

        # Delimiter balance
        if ch in matching_close:
            stack.append((ch, line))
        elif ch in (")", "]", "}"):
            if not stack:
                syntax_errors.append(f"unmatched '{ch}' at line {line}")
            else:
                open_ch, open_line = stack.pop()
                if matching_close[open_ch] != ch:
                    syntax_errors.append(
                        f"mismatched delimiter '{open_ch}' (line {open_line}) closed by '{ch}' (line {line})"
                    )

        code_chars.append(ch)
        no_comment_chars.append(ch)
        i += 1

    if stack and not syntax_errors:
        open_ch, open_line = stack[-1]
        syntax_errors.append(f"unclosed '{open_ch}' opened at line {open_line}")

    code_only = "".join(code_chars)
    no_comments = "".join(no_comment_chars)

    if not re.search(r"\breturn\b", code_only):
        safety_warnings.append("module has no 'return' statement; require() expects a returned value")

    for req_match in re.finditer(r"""\brequire\s*\(\s*["']([^"']+)["']\s*\)""", no_comments):
        target = req_match.group(1)
        if (
            ".." in target
            or "\\" in target
            or ":" in target
            or target.startswith("/")
            or target.endswith("/")
        ):
            safety_warnings.append(
                f"unsafe require('{target}') target will be rejected by vise-luau module sandbox"
            )

    forbidden_hits = sorted(
        set(re.findall(r"\b(?:io\.[A-Za-z_][A-Za-z0-9_]*|os\.execute|loadstring|dofile|loadfile)\b", code_only))
    )
    if forbidden_hits:
        safety_warnings.append(
            f"uses sandbox-restricted Lua API(s): {', '.join(forbidden_hits)}"
        )

    return syntax_errors, safety_warnings


def _scan_lib_modules(
    scripts_dir: Path, max_source_bytes: int
) -> Tuple[Dict[str, Any], List[Dict[str, Any]]]:
    """Scan scripts/lib/**/*.luau shared modules for count, size, path safety, and syntax."""
    lib_dir = scripts_dir / "lib"
    is_lib_symlink = lib_dir.is_symlink()
    exists = lib_dir.exists() or is_lib_symlink
    lib_info: Dict[str, Any] = {
        "path": str(lib_dir),
        "exists": exists and lib_dir.is_dir() and not is_lib_symlink,
        "is_symlink": is_lib_symlink,
        "count": 0,
        "max_source_bytes": max_source_bytes,
    }
    if not lib_info["exists"]:
        return lib_info, []

    modules: List[Dict[str, Any]] = []

    def _walk(current: Path, rel_parts: List[str]) -> None:
        try:
            entries = sorted(current.iterdir(), key=lambda p: p.name.lower())
        except OSError:
            return
        for entry in entries:
            entry_is_symlink = entry.is_symlink()
            if entry.is_dir() and not entry_is_symlink:
                _walk(entry, rel_parts + [entry.name])
                continue
            if entry.suffix.lower() != ".luau":
                continue
            if not entry_is_symlink and not entry.is_file():
                continue

            rel_posix = "/".join(rel_parts + [entry.name])
            stem_parts = rel_parts + [entry.stem]
            module_name = "/".join(stem_parts)

            path_valid = True
            path_error: Optional[str] = None
            if len(module_name.encode("utf-8", errors="replace")) > LUAU_MAX_MODULE_NAME_BYTES:
                path_valid = False
                path_error = f"module name '{module_name}' exceeds {LUAU_MAX_MODULE_NAME_BYTES}-byte limit"
            elif len(stem_parts) > LUAU_MAX_MODULE_DEPTH:
                path_valid = False
                path_error = f"module nesting depth ({len(stem_parts)}) exceeds limit of {LUAU_MAX_MODULE_DEPTH}"
            else:
                for seg in stem_parts:
                    if not _is_valid_luau_module_segment(seg):
                        path_valid = False
                        path_error = f"invalid module path segment '{seg}'"
                        break

            size_bytes = 0
            syntax_errors: List[str] = []
            safety_warnings: List[str] = []
            if entry_is_symlink:
                safety_warnings.append("symlink rejected by vise-luau require() sandbox")
            else:
                try:
                    size_bytes = entry.stat().st_size
                    if size_bytes <= max_source_bytes:
                        with entry.open("rb") as stream:
                            raw = stream.read(max_source_bytes + 1)
                        size_bytes = len(raw)
                        if size_bytes <= max_source_bytes:
                            syntax_errors, safety_warnings = _check_luau_module_syntax_and_safety(raw)
                except OSError as exc:
                    syntax_errors.append(f"failed to read module: {exc}")

            modules.append(
                {
                    "name": entry.name,
                    "module_name": module_name,
                    "rel_path": rel_posix,
                    "path": str(entry),
                    "size_bytes": size_bytes,
                    "max_source_bytes": max_source_bytes,
                    "over_size_limit": size_bytes > max_source_bytes,
                    "is_symlink": entry_is_symlink,
                    "path_valid": path_valid,
                    "path_error": path_error,
                    "syntax_ok": not syntax_errors if size_bytes <= max_source_bytes else None,
                    "syntax_errors": syntax_errors,
                    "safety_warnings": safety_warnings,
                }
            )

    _walk(lib_dir, [])
    lib_info["count"] = len(modules)
    return lib_info, modules


def cmd_doctor(args: argparse.Namespace) -> int:
    raw_target = _extract_runner_dir_arg(args)
    target_dir, requested_dir, redirected, runner_exes = resolve_runner_dir(raw_target)

    platform = detect_platform(args.platform, target_dir)
    checks: List[Dict[str, Any]] = []

    def add_check(
        check_id: str,
        status: str,
        message: str,
        fix: Optional[str] = None,
        path: Optional[str] = None,
    ) -> None:
        item: Dict[str, Any] = {
            "id": check_id,
            "status": status,
            "severity": status,
            "message": message,
        }
        if path:
            item["path"] = path
        if fix:
            item["fix"] = fix
        checks.append(item)

    # 0. Runner folder & executable detection
    if redirected:
        add_check(
            "runner.redirect",
            "ok",
            f"Auto-redirected '{requested_dir}' -> '{target_dir}' (runner exe in subfolder)",
        )
    if runner_exes:
        add_check(
            "runner.executable",
            "ok",
            f"Runner executable detected: {', '.join(runner_exes)}",
        )
    else:
        add_check(
            "runner.executable",
            "ok",
            "No known runner executable found in target directory (isolated/staged folder)",
        )

    if platform == "windows" and any(fnmatchcase(name.lower(), "vodka*.exe") for name in runner_exes):
        configured_exe = _configured_vodka_exe()
        if configured_exe is not None:
            try:
                configured_dir = configured_exe.parent.resolve()
            except (OSError, ValueError, RuntimeError):
                configured_dir = configured_exe.parent
            if configured_dir != target_dir:
                add_check(
                    "runner.vodka_launcher_target",
                    "warn",
                    f"VODKA Launcher is configured to launch a different folder: '{configured_dir}'. "
                    f"VISE target: '{target_dir}'. VISE may not load or create vise.log when you click Play.",
                    r"Update the runner path in VODKA Launcher or close it and rename %APPDATA%\app.skuza.vodka to reset its settings.",
                    path=str(configured_exe),
                )
        for name in ("ViceHook.dll", "ViceMenu.asi"):
            legacy_file = target_dir / "bin" / name
            if legacy_file.is_file():
                add_check(
                    f"runner.vodka_bin_{legacy_file.stem.lower()}",
                    "warn",
                    f"Standalone bin/{name} can conflict with VISE.",
                    f"Move bin/{name} out of the runner's bin/ folder before launching with VISE.",
                    path=str(legacy_file),
                )

    pengvin_ctx = _detect_pengvin_context(target_dir, runner_exes, platform)
    if pengvin_ctx is not None:
        if pengvin_ctx["mode"] == "proton" and platform == "linux":
            add_check(
                "runner.pengvin",
                "warn",
                (
                    f"PengVIn Proton/Wine runner ({pengvin_ctx['binary']}) detected, "
                    "but Linux LD_PRELOAD mode was selected"
                ),
                (
                    "Install VISE-Runner-Bundle-*-windows-x64.zip with '--platform windows' "
                    f"and launch via: {pengvin_ctx['launch_hint']}"
                ),
            )
        elif pengvin_ctx["mode"] == "native" and platform == "windows":
            add_check(
                "runner.pengvin",
                "warn",
                (
                    f"PengVIn native Linux ELF runner ({pengvin_ctx['binary']}) detected, "
                    "but Windows DLL mode was selected"
                ),
                (
                    "Install VISE-Linux-Runner-Bundle-*-linux-x64.tar.gz with '--platform linux' "
                    f"and launch via: {pengvin_ctx['launch_hint']}"
                ),
            )
        elif pengvin_ctx["mode"] == "proton":
            detail = (
                "run.sh includes xinput1_4 override"
                if pengvin_ctx["run_sh_has_xinput_override"]
                else f"launch with: {pengvin_ctx['launch_hint']}"
            )
            add_check(
                "runner.pengvin",
                "ok",
                f"PengVIn (Proton/Wine) runner detected ({pengvin_ctx['binary']}; {detail})",
            )
        else:
            add_check(
                "runner.pengvin",
                "ok",
                f"PengVIn (native Linux) runner detected ({pengvin_ctx['binary']}; launch with: {pengvin_ctx['launch_hint']})",
            )

    if platform == "linux":
        dropped_plugins: List[Path] = []
        for folder_name in ("mods", "Mods"):
            folder = target_dir / folder_name
            if not folder.is_dir():
                continue
            for name in ("libvise_core.so", "libvise-luau.so"):
                hit = folder / name
                try:
                    if hit.is_file() and not hit.is_symlink():
                        dropped_plugins.append(hit)
                except OSError:
                    continue
        if dropped_plugins:
            add_check(
                "runner.linux_preload_abi",
                "warn",
                (
                    "VISE .so files are inside PengVIn's mods/ folder. The launcher plugin UI "
                    'uses a different ABI and reports "Built for an old PengVIn".'
                ),
                (
                    "Remove them from mods/ and launch with ./run-with-vise.sh. "
                    "Do not import libvise_core.so or plugins/libvise-luau.so as launcher plugins."
                ),
                path=str(dropped_plugins[0]),
            )
        else:
            add_check(
                "runner.linux_preload_abi",
                "ok",
                (
                    "Native Linux attach is LD_PRELOAD via run-with-vise.sh. Do not import "
                    'libvise_core.so or plugins/libvise-luau.so as PengVIn launcher plugins '
                    '("Built for an old PengVIn").'
                ),
            )

    # 1. Core runtime binaries & VISE proxy state
    runtime_binaries: Dict[str, Any] = {}
    proxy_state = "n/a"
    if platform == "windows":
        proxy_path = target_dir / "xinput1_4.dll"
        proxy_off_path = target_dir / "xinput1_4.dll.off"
        if proxy_path.is_file():
            proxy_state = "active"
            pinfo = inspect_binary_file(proxy_path)
            runtime_binaries["xinput1_4.dll"] = {
                "exists": True,
                "disabled": False,
                "state": "active",
                "format": pinfo.format,
                "valid": pinfo.valid,
                "error": pinfo.error,
            }
            if pinfo.valid and pinfo.format == "PE64":
                add_check("core.xinput_proxy", "ok", "xinput1_4.dll active (valid PE64 x86_64)")
            else:
                add_check(
                    "core.xinput_proxy",
                    "error",
                    f"xinput1_4.dll invalid: {pinfo.error or pinfo.format}",
                    "Reinstall VISE Windows runner bundle via 'vise-manage install'.",
                )
            if proxy_off_path.is_file():
                add_check(
                    "core.xinput_proxy_conflict",
                    "warn",
                    "Both xinput1_4.dll and xinput1_4.dll.off exist in the runner directory",
                    "Remove the stale copy so 'vise-manage toggle' can switch cleanly.",
                )
        elif proxy_off_path.is_file():
            proxy_state = "disabled"
            pinfo = inspect_binary_file(proxy_off_path)
            runtime_binaries["xinput1_4.dll"] = {
                "exists": False,
                "disabled": True,
                "state": "disabled",
                "off_path": str(proxy_off_path),
                "format": pinfo.format,
                "valid": pinfo.valid,
                "error": pinfo.error,
            }
            if pinfo.valid and pinfo.format == "PE64":
                add_check(
                    "core.xinput_proxy",
                    "warn",
                    "VISE proxy is disabled (xinput1_4.dll.off present; valid PE64 x86_64)",
                    f"Run 'vise-manage toggle \"{target_dir}\" --on' to re-enable VISE.",
                )
            else:
                add_check(
                    "core.xinput_proxy",
                    "error",
                    f"xinput1_4.dll.off invalid: {pinfo.error or pinfo.format}",
                    "Reinstall VISE Windows runner bundle via 'vise-manage install'.",
                )
        else:
            proxy_state = "missing"
            runtime_binaries["xinput1_4.dll"] = {
                "exists": False,
                "disabled": False,
                "state": "missing",
            }
            add_check(
                "core.xinput_proxy",
                "error",
                "Missing xinput1_4.dll proxy loader",
                "Install VISE Windows runner bundle via 'vise-manage install --target <runner_dir>'.",
            )

        orig_path = target_dir / XINPUT_ORIG_REL
        try:
            orig_is_link = orig_path.is_symlink()
        except OSError:
            orig_is_link = False
        if orig_is_link or orig_path.exists():
            orig_fix_delete = (
                f"Delete '{orig_path}'. VISE never chains its own xinput1_4.dll. "
                "Reinstall after placing the custom proxy at xinput1_4.dll so it can be preserved again."
            )
            try:
                if orig_is_link:
                    add_check(
                        "core.xinput_orig_chain",
                        "warn",
                        "xinput1_4_orig.dll is a symlink, so VISE will not chain it.",
                        "Replace the symlink with a regular copy of the custom xinput1_4.dll.",
                        path=str(orig_path),
                    )
                elif not orig_path.is_file():
                    add_check(
                        "core.xinput_orig_chain",
                        "warn",
                        "xinput1_4_orig.dll is not a regular file, so VISE will not chain it.",
                        "Replace it with a regular copy of the custom xinput1_4.dll.",
                        path=str(orig_path),
                    )
                elif orig_path.stat().st_size == 0:
                    add_check(
                        "core.xinput_orig_chain",
                        "warn",
                        "xinput1_4_orig.dll is empty, so VISE will not chain it.",
                        "Replace it with the custom xinput1_4.dll, or delete it.",
                        path=str(orig_path),
                    )
                elif is_vise_xinput_binary(orig_path):
                    add_check(
                        "core.xinput_orig_chain",
                        "warn",
                        "xinput1_4_orig.dll is a VISE binary. The proxy ignores it and uses "
                        "C:\\Windows\\System32\\xinput1_4.dll.",
                        orig_fix_delete,
                        path=str(orig_path),
                    )
                    runtime_binaries["xinput1_4_orig.dll"] = {
                        "exists": True,
                        "chained": False,
                        "vise": True,
                    }
                else:
                    add_check(
                        "core.xinput_orig_chain",
                        "ok",
                        "xinput1_4_orig.dll is chained (custom XInput proxy such as Kelvaroq or TrueKeys). "
                        "VISE keeps its virtual pad on top of it.",
                        path=str(orig_path),
                    )
                    runtime_binaries["xinput1_4_orig.dll"] = {
                        "exists": True,
                        "chained": True,
                        "vise": False,
                    }
            except (OSError, CliError) as exc:
                add_check(
                    "core.xinput_orig_chain",
                    "warn",
                    f"xinput1_4_orig.dll could not be inspected: {exc}.",
                    "Replace it with a regular copy of the custom xinput1_4.dll, or delete it.",
                    path=str(orig_path),
                )

        core_path = target_dir / "vise_core.dll"
        if core_path.is_file():
            cinfo = inspect_binary_file(core_path)
            runtime_binaries["vise_core.dll"] = {
                "exists": True,
                "format": cinfo.format,
                "valid": cinfo.valid,
                "exports_bootstrap": cinfo.exports_vise_core_bootstrap,
                "error": cinfo.error,
            }
            if cinfo.valid and cinfo.format == "PE64" and cinfo.exports_vise_core_bootstrap:
                add_check(
                    "core.runtime",
                    "ok",
                    "vise_core.dll present (valid PE64 x86_64, exports vise_core_bootstrap)",
                )
            elif cinfo.valid and cinfo.format == "PE64":
                add_check(
                    "core.runtime",
                    "warn",
                    "vise_core.dll is valid PE64 but missing vise_core_bootstrap export",
                    "Reinstall vise_core.dll from an official VISE build.",
                )
            else:
                add_check(
                    "core.runtime",
                    "error",
                    f"vise_core.dll invalid: {cinfo.error or cinfo.format}",
                    "Reinstall VISE Windows runner bundle via 'vise-manage install'.",
                )
        else:
            runtime_binaries["vise_core.dll"] = {"exists": False}
            add_check(
                "core.runtime",
                "error",
                "Missing vise_core.dll core runtime",
                "Install VISE Windows runner bundle via 'vise-manage install --target <runner_dir>'.",
            )
    else:
        core_path = target_dir / "libvise_core.so"
        if core_path.is_file():
            cinfo = inspect_binary_file(core_path)
            runtime_binaries["libvise_core.so"] = {
                "exists": True,
                "format": cinfo.format,
                "valid": cinfo.valid,
                "exports_bootstrap": cinfo.exports_vise_core_bootstrap,
                "error": cinfo.error,
            }
            if cinfo.valid and cinfo.format == "ELF64":
                add_check(
                    "core.runtime",
                    "ok",
                    "libvise_core.so present (valid ELF64 x86_64 shared object)",
                )
            else:
                add_check(
                    "core.runtime",
                    "error",
                    f"libvise_core.so invalid: {cinfo.error or cinfo.format}",
                    "Reinstall VISE Linux runner bundle via 'vise-manage install --platform linux'.",
                )
        else:
            runtime_binaries["libvise_core.so"] = {"exists": False}
            add_check(
                "core.runtime",
                "error",
                "Missing libvise_core.so Linux LD_PRELOAD runtime",
                "Install VISE Linux runner bundle via 'vise-manage install --platform linux --target <runner_dir>'.",
            )

    # 1b. Bundle metadata manifest (vise-bundle.json)
    bundle_info = _validate_bundle_manifest_json(target_dir / "vise-bundle.json")
    if bundle_info["present"]:
        if bundle_info["valid"]:
            add_check(
                "bundle.manifest",
                "ok",
                (
                    f"vise-bundle.json valid (version={bundle_info['version']}, "
                    f"target_build={bundle_info['target_build']}, abi={bundle_info['abi']})"
                ),
            )
        else:
            add_check(
                "bundle.manifest",
                "warn",
                f"vise-bundle.json invalid: {bundle_info['error']}",
                "Reinstall VISE from an official release bundle to refresh vise-bundle.json.",
            )

    # 2. vise.ini
    ini_path = target_dir / "vise.ini"
    cfg_result = load_vise_ini(ini_path)
    if not cfg_result.file_found:
        add_check(
            "config.vise_ini",
            "ok",
            "vise.ini not present (runtime will use built-in defaults; enable_overlay=true)",
            path=str(ini_path),
        )
    elif cfg_result.ok:
        add_check(
            "config.vise_ini",
            "ok",
            (
                f"vise.ini valid (tick_hz={cfg_result.config['tick_hz']}, "
                f"log_level={cfg_result.config['log_level']}, "
                f"enable_luau_watch={str(cfg_result.config['enable_luau_watch']).lower()}, "
                f"enable_plugin_watch={str(cfg_result.config['enable_plugin_watch']).lower()}, "
                f"enable_overlay={str(cfg_result.config['enable_overlay']).lower()}, "
                f"overlay_defer_until_ready={str(cfg_result.config['overlay_defer_until_ready']).lower()}, "
                f"overlay_init_delay_ms={cfg_result.config['overlay_init_delay_ms']})"
            ),
            path=str(ini_path),
        )
        if any(k in cfg_result.explicit_keys for k in LUAU_LIMIT_BOUNDS):
            add_check(
                "config.luau_limits",
                "ok",
                (
                    f"Luau limits valid (max_scripts={cfg_result.config['max_scripts']}, "
                    f"max_source_bytes={cfg_result.config['max_source_bytes']}, "
                    f"max_storage_bytes={cfg_result.config['max_storage_bytes']}, "
                    f"max_memory_bytes={cfg_result.config['max_memory_bytes']})"
                ),
                path=str(ini_path),
            )
        if cfg_result.config["enable_overlay"]:
            add_check(
                "config.overlay_opt_in",
                "ok",
                "Core overlay enabled (enable_overlay=true)",
                path=str(ini_path),
            )
        if not cfg_result.config["overlay_defer_until_ready"]:
            add_check(
                "config.overlay_defer_disabled",
                "warn",
                "overlay_defer_until_ready=false: the DX12 probe can run during boot shader "
                "compilation and deadlock VODKA inside the NVIDIA driver",
                "Set overlay_defer_until_ready = true unless you are debugging the old early probe.",
                path=str(ini_path),
            )
        if cfg_result.config["stop_game_watchdog"]:
            add_check(
                "config.game_watchdog_stopped",
                "warn",
                "stop_game_watchdog=true in vise.ini: the game no longer ends itself after 30 s "
                "without progress, so a real hang lasts until the game is closed",
                "Set stop_game_watchdog = false when you are not debugging a plugin.",
            )
    else:
        if cfg_result.error_details:
            for detail in cfg_result.error_details:
                add_check(
                    "config.vise_ini",
                    "error",
                    f"vise.ini error: {detail['message']}",
                    detail["fix"],
                    path=str(ini_path),
                )
        else:
            for err in cfg_result.errors:
                add_check(
                    "config.vise_ini",
                    "error",
                    f"vise.ini error: {err}",
                    "Fix the invalid line in vise.ini or run 'vise-manage install --force-config'.",
                    path=str(ini_path),
                )

    for dup in cfg_result.duplicate_keys:
        add_check(
            f"config.vise_ini.duplicate_key.{dup['key']}",
            "warn",
            (
                f"vise.ini duplicate key '{dup['key']}' on line {dup['line']} "
                f"(overrides line {dup['first_line']}: '{dup['first_value']}' -> '{dup['value']}')"
            ),
            f"Remove the duplicate '{dup['key']}' entry in vise.ini and keep a single definition.",
            path=str(ini_path),
        )

    for ignored in cfg_result.ignored_luau_keys:
        if ignored["core_key"]:
            fix = f"Move '{ignored['key']}' under [vise]; [luau] only takes {', '.join(LUAU_LIMIT_BOUNDS)}."
        elif ignored["suggestion"]:
            fix = f"Replace '{ignored['key']}' with '{ignored['suggestion']}' under [luau]."
        else:
            fix = f"Remove '{ignored['key']}'; [luau] only takes {', '.join(LUAU_LIMIT_BOUNDS)}."
        add_check(
            f"config.vise_ini.ignored_luau_key.{ignored['key']}",
            "warn",
            f"vise.ini key '{ignored['key']}' on line {ignored['line']} is under [luau], so VISE ignores it",
            fix,
            path=str(ini_path),
        )

    for clamped in cfg_result.clamped_limits:
        key = clamped["key"]
        is_text_label_limit = key in TEXT_LABEL_LIMIT_BOUNDS
        check = "text_label_limit_clamped" if is_text_label_limit else "luau_limit_clamped"
        component = "VISE core" if is_text_label_limit else "vise-luau"
        add_check(
            f"config.{check}.{key}",
            "warn",
            (
                f"vise.ini {clamped['key']}={clamped['configured']} is outside "
                f"[{clamped['min']}, {clamped['max']}] and will be clamped to "
                f"{clamped['clamped']} by {component}"
            ),
            f"Set {clamped['key']} in vise.ini to an integer in [{clamped['min']}, {clamped['max']}].",
            path=str(ini_path),
        )

    cfg = cfg_result.config
    profiles_dir = target_dir / cfg["profiles_dir"]
    plugins_dir = target_dir / cfg["plugins_dir"]
    scripts_dir = target_dir / cfg["scripts_dir"]

    # 3. Profiles integrity
    profile_path = profiles_dir / "1.0.2.1.json"
    natives_path = profiles_dir / "natives.1.0.2.1.json"
    prof_ok, prof_data, prof_err = _validate_profile_json(profile_path)
    nat_ok, nat_data, nat_err = _validate_natives_json(natives_path)

    if prof_ok:
        hook_rva = prof_data["hooks"]["script_tick"]["rva"]
        add_check(
            "profiles.build",
            "ok",
            f"profiles/1.0.2.1.json valid (exe={prof_data['executable']}, script_tick={hook_rva})",
        )
    else:
        add_check(
            "profiles.build",
            "error",
            prof_err or "Invalid profiles/1.0.2.1.json",
            "Reinstall profiles/1.0.2.1.json via 'vise-manage install'.",
        )

    if profile_path.is_file():
        try:
            parsed_profile = json.loads(profile_path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            parsed_profile = None
        if isinstance(parsed_profile, dict):
            hooks = parsed_profile.get("hooks")
            script_context = hooks.get("script_context") if isinstance(hooks, dict) else None
            has_script_context = isinstance(script_context, dict) and (
                bool(script_context.get("rva"))
                or (isinstance(script_context.get("locate"), list) and len(script_context["locate"]) > 0)
            )
            if has_script_context:
                add_check(
                    "profiles.script_context",
                    "ok",
                    "profiles/1.0.2.1.json includes hooks.script_context",
                )
            else:
                add_check(
                    "profiles.script_context",
                    "warn",
                    (
                        "profiles/1.0.2.1.json is missing hooks.script_context "
                        "(profile looks like a pre-v0.3.1 release)"
                    ),
                    "Re-run Install-VISE.cmd to install the v0.3.1 script-context crash guard.",
                )

    if nat_ok:
        nat_count = nat_data["count"]
        add_check(
            "profiles.natives",
            "ok",
            f"profiles/natives.1.0.2.1.json valid ({nat_count:,} native entries)",
        )
        if nat_count < 1000:
            add_check(
                "profiles.natives_count",
                "warn",
                f"profiles/natives.1.0.2.1.json contains only {nat_count} entries (expected ~6,829)",
                "Update profiles/natives.1.0.2.1.json from the latest VISE release.",
            )
    else:
        add_check(
            "profiles.natives",
            "error",
            nat_err or "Invalid profiles/natives.1.0.2.1.json",
            "Reinstall profiles/natives.1.0.2.1.json via 'vise-manage install'.",
        )

    # 4. Plugins inventory, conflict/layout & PE64/ELF64 + vise_plugin_init checks
    plugins = _scan_plugins(plugins_dir)
    plugins_layout = _inspect_plugins_layout(plugins_dir)
    expected_format = "PE64" if platform == "windows" else "ELF64"
    expected_ext = ".asi" if platform == "windows" else ".so"
    enabled_plugins = [p for p in plugins if p["state"] == "enabled"]
    disabled_plugins = [p for p in plugins if p["state"] == "disabled"]
    has_enabled_luau_plugin = False

    if not plugins_dir.is_dir():
        add_check(
            "plugins.dir",
            "warn",
            f"Plugins directory '{cfg['plugins_dir']}' does not exist",
            f"Create '{plugins_dir}' or run 'vise-manage install'.",
            path=str(plugins_dir),
        )
    else:
        for bsym in plugins_layout["broken_symlinks"]:
            if bsym["state"] == "enabled":
                add_check(
                    f"plugins.broken_symlink.{bsym['name']}",
                    "error",
                    f"Broken symlink in plugins/: '{bsym['name']}' -> '{bsym['target']}'",
                    f"Remove the broken symlink '{bsym['path']}' or point it to a valid {expected_ext} plugin binary.",
                    path=bsym["path"],
                )
            else:
                add_check(
                    f"plugins.broken_symlink.disabled.{bsym['name']}",
                    "warn",
                    f"Broken symlink in plugins/.disabled/: '{bsym['name']}' -> '{bsym['target']}'",
                    f"Remove the stale broken symlink '{bsym['path']}'.",
                    path=bsym["path"],
                )

        for conflict in plugins_layout["basename_conflicts"]:
            add_check(
                f"plugins.conflict.basename.{conflict['stem']}",
                conflict["severity"],
                (
                    f"Colliding plugin basenames in plugins/ for '{conflict['stem']}': "
                    + ", ".join(conflict["names"])
                ),
                (
                    f"Remove or disable duplicate plugin binaries so only one '{conflict['stem']}' "
                    "plugin remains active in plugins/."
                ),
                path=str(plugins_dir),
            )

        for ed_conflict in plugins_layout["enabled_disabled_conflicts"]:
            add_check(
                f"plugins.conflict.enabled_disabled.{ed_conflict['name'].lower()}",
                "warn",
                f"Plugin '{ed_conflict['name']}' exists in both plugins/ and plugins/.disabled/",
                f"Remove the stale copy '{ed_conflict['disabled_path']}' so 'vise-manage plugins enable/disable' works cleanly.",
                path=ed_conflict["disabled_path"],
            )

        for p in enabled_plugins:
            if p["exports_vise_luau_watch"]:
                has_enabled_luau_plugin = True
            if p["size_bytes"] == 0:
                add_check(
                    f"plugins.zero_byte.{p['name']}",
                    "error",
                    f"Plugin '{p['name']}' is a 0-byte empty binary",
                    f"Remove the empty file or reinstall '{p['name']}' from a valid VISE/mod build.",
                    path=p["path"],
                )
            elif not p["name"].lower().endswith(expected_ext):
                add_check(
                    f"plugin.{p['name']}",
                    "warn",
                    f"Plugin '{p['name']}' does not match {platform} extension '{expected_ext}'",
                    f"Disable or replace with a {platform} ({expected_ext}) build.",
                    path=p["path"],
                )
            elif not p["valid_binary"] or p["format"] != expected_format:
                add_check(
                    f"plugin.{p['name']}",
                    "error",
                    f"Plugin '{p['name']}' is not a valid {expected_format} binary ({p['binary_error'] or p['format']})",
                    f"Rebuild or disable with 'vise-manage plugins disable {p['name']} --target {target_dir}'.",
                    path=p["path"],
                )
            elif p["exports_vise_plugin_init"]:
                add_check(
                    f"plugin.{p['name']}",
                    "ok",
                    f"Plugin '{p['name']}' valid ({p['format']} {p['arch']}, exports vise_plugin_init)",
                    path=p["path"],
                )
            elif p["exports_shvi_plugin_load"]:
                add_check(
                    f"plugin.{p['name']}",
                    "ok",
                    f"Plugin '{p['name']}' valid ({p['format']} {p['arch']}, ScriptHook-VI compat: exports shvi_plugin_load)",
                    path=p["path"],
                )
            elif p["imports_vicehook_dll"]:
                add_check(
                    f"plugin.{p['name']}",
                    "ok",
                    f"Plugin '{p['name']}' valid ({p['format']} {p['arch']}, ViceHook compat: imports ViceHook.dll)",
                    path=p["path"],
                )
            else:
                add_check(
                    f"plugin.{p['name']}",
                    "warn",
                    f"Plugin '{p['name']}' is valid {expected_format} without 'vise_plugin_init', so VISE keeps it loaded as a plain module but does not call it",
                    f"Nothing to do for a plain ASI. A VISE plugin needs VISE_PLUGIN_ENTRY / vise_plugin_init; disable it with 'vise-manage plugins disable {p['name']} --target {target_dir}'.",
                    path=p["path"],
                )

        for p in disabled_plugins:
            if p["size_bytes"] == 0:
                add_check(
                    f"plugins.zero_byte.disabled.{p['name']}",
                    "warn",
                    f"Disabled plugin '{p['name']}' in plugins/.disabled/ is a 0-byte empty file",
                    f"Remove the empty file '{p['path']}' so it is not accidentally re-enabled.",
                    path=p["path"],
                )

        if not enabled_plugins:
            add_check(
                "plugins.inventory",
                "ok",
                f"No active plugins installed ({len(disabled_plugins)} disabled)",
                path=str(plugins_dir),
            )

    # 4b. Windows ViceHook compatibility bridge (ViceHook.dll) presence & integrity
    if platform == "windows":
        vh_candidates = (
            target_dir / "ViceHook.dll",
            target_dir / "vicehook.dll",
            target_dir / "compat" / "ViceHook.dll",
            target_dir / "compat" / "vicehook.dll",
            plugins_dir / "ViceHook.dll",
            plugins_dir / "vicehook.dll",
        )
        vh_path = next((cand for cand in vh_candidates if cand.is_file()), None)
        vh_importing_plugins = _vicehook_importers(plugins_dir)
        ext_vh_path = _find_external_mods_vicehook(target_dir)
        if vh_path is not None:
            vh_info = inspect_binary_file(vh_path)
            runtime_binaries["ViceHook.dll"] = {
                "exists": True,
                "path": str(vh_path),
                "format": vh_info.format,
                "valid": vh_info.valid,
                "exports_vicehook_api": vh_info.exports_vicehook_bridge,
                "exports_vise_compat_bind": vh_info.exports_vise_vicehook_bind,
                "error": vh_info.error,
            }
            if not vh_info.valid or vh_info.format != "PE64":
                add_check(
                    "compat.vicehook",
                    "error",
                    f"ViceHook.dll invalid: {vh_info.error or vh_info.format}",
                    "Reinstall VISE Windows runner bundle via 'vise-manage install' or Install-VISE.cmd.",
                    path=str(vh_path),
                )
            elif vh_info.exports_vicehook_bridge and vh_info.exports_vise_vicehook_bind and (
                ext_vh_path is not None and vh_importing_plugins
            ):
                add_check(
                    "compat.vicehook",
                    "warn",
                    _vicehook_conflict_message(vh_importing_plugins),
                    "Disable the conflicting plugins to let the external mods use their ViceHook.dll.",
                    path=str(vh_path),
                )
            elif vh_info.exports_vicehook_bridge and vh_info.exports_vise_vicehook_bind:
                add_check(
                    "compat.vicehook",
                    "ok",
                    "ViceHook.dll present (valid PE64 x86_64, VISE compatibility bridge)",
                    path=str(vh_path),
                )
            elif vh_info.exports_vicehook_bridge:
                add_check(
                    "compat.vicehook",
                    "warn",
                    "ViceHook.dll is valid PE64 but missing vise_compat_vicehook_init export (may be a third-party ViceHook.dll)",
                    "Reinstall VISE's ViceHook.dll via 'vise-manage install' so ViceHook .asi plugins bind to VISE Core.",
                    path=str(vh_path),
                )
            else:
                add_check(
                    "compat.vicehook",
                    "warn",
                    "ViceHook.dll is valid PE64 but missing expected ViceHook exports (scriptRegister, nativeCall, vise_compat_vicehook_init)",
                    "Reinstall ViceHook.dll from an official VISE build.",
                    path=str(vh_path),
                )
        else:
            if ext_vh_path is not None:
                runtime_binaries["ViceHook.dll"] = {
                    "exists": False,
                    "external_mods_path": str(ext_vh_path),
                }
                if vh_importing_plugins:
                    names = ", ".join(vh_importing_plugins)
                    add_check(
                        "compat.vicehook",
                        "warn",
                        (
                            f"{len(vh_importing_plugins)} enabled plugin(s) depend on ViceHook.dll ({names}) "
                            "while an external mods/ViceHook.dll is present without VISE's root ViceHook.dll"
                        ),
                        (
                            "Run 'vise-manage install --target <runner_dir>' to install VISE's ViceHook.dll bridge "
                            "or disable conflicting plugins if the runner loads mods/ViceHook.dll first."
                        ),
                        path=str(ext_vh_path),
                    )
                else:
                    add_check(
                        "compat.vicehook",
                        "ok",
                        "External mods/ViceHook.dll detected; root VISE ViceHook bridge omitted for clean coexistence",
                        path=str(ext_vh_path),
                    )
            else:
                runtime_binaries["ViceHook.dll"] = {"exists": False}
                if vh_importing_plugins:
                    names = ", ".join(vh_importing_plugins)
                    add_check(
                        "compat.vicehook",
                        "warn",
                        f"ViceHook.dll is missing, but {len(vh_importing_plugins)} ViceHook plugin(s) in plugins/ import it ({names})",
                        "Install VISE's ViceHook.dll next to vise_core.dll via 'vise-manage install' or Install-VISE.cmd.",
                        path=str(target_dir / "ViceHook.dll"),
                    )
        bogdy_conflict = _bundled_bogdy_conflict(target_dir)
        if bogdy_conflict is not None:
            bogdy_asi, _bogdy_vh, bogdy_symlink = bogdy_conflict
            bogdy_message = BOGDY_CONFLICT_MESSAGE
            if bogdy_symlink:
                bogdy_message += " Refusing to follow symlinks; remove the links manually."
            add_check(
                "mods.bogdymenu_vicehook",
                "warn",
                bogdy_message,
                (
                    "vise-manage install --disable-bundled-vicehook --target <runner_dir>"
                ),
                path=str(bogdy_asi),
            )
        if cfg_result.ok and not cfg["enable_overlay"]:
            vh_overlay_plugins = _overlay_vicehook_plugins(plugins_dir)
            if vh_overlay_plugins:
                add_check(
                    "config.overlay_vicehook",
                    "warn",
                    (
                        "enable_overlay=false in vise.ini hides ViceHook overlay draws for "
                        + ", ".join(vh_overlay_plugins)
                    ),
                    "Set enable_overlay = true in vise.ini so ViceHook plugins (such as Kerosene) can render.",
                    path=str(ini_path),
                )
        if _is_bogdy_version_dir(target_dir):
            reinjection_source = _bogdy_reinjection_source(target_dir)
            if reinjection_source is not None:
                add_check(
                    "mods.bogdy_launcher_reinjection",
                    "warn",
                    BOGDY_REINJECTION_WARNING,
                    BOGDY_REINJECTION_FIX,
                    path=str(reinjection_source),
                )
        kerosene_hotkeys = kerosene_hotkey_doctor(target_dir)
        if kerosene_hotkeys is not None:
            add_check(
                "plugins.kerosene_hotkeys",
                "warn",
                kerosene_hotkeys["message"],
                kerosene_hotkeys["fix"],
                path=kerosene_hotkeys["path"],
            )

    # 5. Luau scripts inventory & health checks (using effective limits from vise.ini)
    effective_max_scripts = int(cfg["max_scripts"])
    effective_max_source_bytes = int(cfg["max_source_bytes"])
    effective_directory_limit = max(LUAU_MAX_DIRECTORY_ENTRIES, effective_max_scripts * 4)

    if scripts_dir.is_symlink():
        add_check(
            "scripts.dir_symlink",
            "error",
            f"Scripts directory '{cfg['scripts_dir']}' is a symlink; DirectoryWatch rejects symlinked script directories",
            f"Replace '{scripts_dir}' with a regular directory containing .luau scripts.",
            path=str(scripts_dir),
        )

    scripts = _scan_scripts(scripts_dir, max_source_bytes=effective_max_source_bytes)
    enabled_scripts = [s for s in scripts if s["state"] == "enabled"]
    regular_enabled_scripts = [s for s in enabled_scripts if not s.get("is_symlink")]
    disabled_scripts = [s for s in scripts if s["state"] == "disabled"]

    if enabled_scripts:
        add_check(
            "scripts.inventory",
            "ok",
            f"Found {len(enabled_scripts)} active Luau script(s), {len(disabled_scripts)} disabled",
            path=str(scripts_dir),
        )
        if not has_enabled_luau_plugin:
            expected_luau = "vise-luau.asi" if platform == "windows" else "libvise-luau.so"
            add_check(
                "scripts.luau_plugin",
                "warn",
                f"Active Luau scripts found, but no enabled Luau plugin ({expected_luau}) exporting vise_luau_watch_directory",
                f"Install or enable {expected_luau} so scripts/*.luau will execute.",
                path=str(plugins_dir),
            )
        if not cfg["enable_luau_watch"]:
            add_check(
                "scripts.luau_watch_disabled",
                "warn",
                "Active Luau scripts found, but enable_luau_watch=false in vise.ini",
                "Set enable_luau_watch = true in vise.ini to run scripts automatically.",
                path=str(ini_path),
            )
        if len(regular_enabled_scripts) > effective_max_scripts:
            add_check(
                "scripts.count_limit",
                "warn",
                f"{len(regular_enabled_scripts)} active Luau scripts exceed the watcher limit of {effective_max_scripts}",
                "Disable unused scripts with 'vise-manage scripts disable <name> --target <runner_dir>' or raise max_scripts in vise.ini.",
                path=str(scripts_dir),
            )
        for s in enabled_scripts:
            if s.get("broken_symlink"):
                add_check(
                    f"script.{s['name']}.symlink",
                    "error",
                    f"Script '{s['name']}' is a broken symlink (rejected by DirectoryWatch)",
                    f"Remove the broken symlink '{s['path']}' or replace it with a regular .luau file.",
                    path=s["path"],
                )
                continue
            if s.get("is_symlink"):
                add_check(
                    f"script.{s['name']}.symlink",
                    "warn",
                    f"Script '{s['name']}' is a symlink; DirectoryWatch skips symlinked .luau scripts",
                    f"Replace the symlink '{s['path']}' with a regular .luau file inside scripts/.",
                    path=s["path"],
                )
            if s["over_size_limit"]:
                add_check(
                    f"script.{s['name']}",
                    "warn",
                    (
                        f"Script '{s['name']}' ({s['size_bytes']} bytes) exceeds configured "
                        f"max_source_bytes ({effective_max_source_bytes} bytes)"
                    ),
                    (
                        f"Trim script size below {effective_max_source_bytes:,} bytes, split shared code into "
                        "scripts/lib/, or raise max_source_bytes in vise.ini."
                    ),
                    path=s["path"],
                )
            broken_reqs = s.get("broken_requires") or []
            if broken_reqs:
                summary_parts = [
                    (f"lib/{r['chain'][-1]}.luau " if r['chain'] else "")
                    + f"line {r['line']}: require('{r['target']}') ({r['reason']})"
                    for r in broken_reqs[:5]
                ]
                extra = f" (+{len(broken_reqs) - 5} more)" if len(broken_reqs) > 5 else ""
                add_check(
                    f"script.{s['name']}.require",
                    "error",
                    (
                        f"Script '{s['name']}' has {len(broken_reqs)} broken require() target(s): "
                        + "; ".join(summary_parts)
                        + extra
                    ),
                    broken_reqs[0]["fix"],
                    path=s["path"],
                )
    else:
        add_check(
            "scripts.inventory",
            "ok",
            f"No active Luau scripts ({len(disabled_scripts)} disabled)",
            path=str(scripts_dir),
        )

    legacy_demos: List[str] = []
    if (scripts_dir / "reminder.luau").is_file():
        legacy_demos.append(f"{cfg['scripts_dir']}/reminder.luau")
    if (plugins_dir / "hello.asi").is_file():
        legacy_demos.append(f"{cfg['plugins_dir']}/hello.asi")
    if legacy_demos:
        add_check(
            "runtime.legacy_demos",
            "warn",
            (
                "Legacy starter demo(s) present: "
                + ", ".join(legacy_demos)
                + ". These can cause periodic log flushing/stutter or unnecessary noise."
            ),
            (
                "Disable them with 'vise-manage scripts disable reminder' / "
                "'vise-manage plugins disable hello', or 'vise-manage toggle', "
                "or move them out of the runner directory."
            ),
        )
    else:
        add_check(
            "runtime.legacy_demos",
            "ok",
            "No legacy starter demos (scripts/reminder.luau, plugins/hello.asi)",
        )

    if scripts_dir.is_dir():
        try:
            direct_script_entries = sum(1 for _ in scripts_dir.iterdir())
        except OSError:
            direct_script_entries = 0
        if direct_script_entries > effective_directory_limit:
            add_check(
                "scripts.directory_limit",
                "warn",
                (
                    f"scripts/ contains {direct_script_entries} direct entries, exceeding "
                    f"DirectoryWatch's directory_limit of {effective_directory_limit}"
                ),
                "Remove or move excess files/subdirectories out of scripts/ so DirectoryWatch can monitor all scripts.",
            )

    # 5a. Shared Luau library modules (scripts/lib/*.luau)
    lib_dir_info, lib_modules = _scan_lib_modules(scripts_dir, effective_max_source_bytes)
    if lib_dir_info["is_symlink"]:
        add_check(
            "scripts.lib_symlink",
            "warn",
            "scripts/lib/ is a symlink; vise-luau rejects symlinked require() module directories",
            "Replace scripts/lib/ with a regular directory containing .luau modules.",
        )
    elif lib_dir_info["exists"]:
        add_check(
            "scripts.lib_modules",
            "ok",
            (
                f"Found {len(lib_modules)} shared Luau module(s) in scripts/lib/ "
                f"(max_source_bytes={effective_max_source_bytes})"
            ),
        )
        for mod in lib_modules:
            mod_id = mod["module_name"]
            if mod["is_symlink"]:
                add_check(
                    f"lib_module.{mod_id}.symlink",
                    "warn",
                    f"Shared module 'scripts/lib/{mod['rel_path']}' is a symlink (rejected by vise-luau)",
                    "Replace the symlink with a regular .luau file inside scripts/lib/.",
                )
            if not mod["path_valid"]:
                add_check(
                    f"lib_module.{mod_id}.path",
                    "warn",
                    f"Shared module 'scripts/lib/{mod['rel_path']}' has invalid require() path: {mod['path_error']}",
                    "Rename the module using ASCII letters, digits, '_', '-', '.' (max depth 4).",
                )
            if mod["over_size_limit"]:
                add_check(
                    f"lib_module.{mod_id}.size",
                    "warn",
                    (
                        f"Shared module 'scripts/lib/{mod['rel_path']}' ({mod['size_bytes']} bytes) "
                        f"exceeds configured max_source_bytes ({effective_max_source_bytes} bytes)"
                    ),
                    (
                        f"Trim module below {effective_max_source_bytes:,} bytes or raise "
                        "max_source_bytes in vise.ini (up to 1048576)."
                    ),
                )
            if mod["syntax_errors"]:
                add_check(
                    f"lib_module.{mod_id}.syntax",
                    "error",
                    (
                        f"Shared module 'scripts/lib/{mod['rel_path']}' syntax/encoding error: "
                        + "; ".join(mod["syntax_errors"])
                    ),
                    f"Fix syntax or UTF-8 encoding errors in 'scripts/lib/{mod['rel_path']}'.",
                )
            for sw in mod["safety_warnings"]:
                if mod["is_symlink"] and "symlink" in sw:
                    continue
                add_check(
                    f"lib_module.{mod_id}.safety",
                    "warn",
                    f"Shared module 'scripts/lib/{mod['rel_path']}' safety warning: {sw}",
                    f"Review 'scripts/lib/{mod['rel_path']}' for sandbox compatibility.",
                )

    # 5b. Install manifest SHA-256 verification (when present)
    manifest_path = _latest_install_record(target_dir, platform)
    manifest_info: Dict[str, Any] = {
        "source": manifest_path.name if manifest_path.is_file() else None,
        "present": manifest_path.is_file(),
        "checked": 0,
        "modified": [],
        "missing": [],
    }
    if manifest_path.is_file():
        try:
            ensure_safe_write_target(target_dir, manifest_path)
            hashes, problems = _manifest_hashes(manifest_path, platform)
        except (OSError, ValueError, RecursionError, CliError) as exc:
            hashes, problems = {}, [str(exc)]
        if problems:
            manifest_info["error"] = "; ".join(problems[:5])
            add_check(
                "manifest.integrity",
                "warn",
                f"{manifest_path.name} is unreadable or malformed: {manifest_info['error']}",
                "Re-run 'vise-manage install' to regenerate the install manifest.",
            )
        if hashes:
            missing_files: List[str] = []
            modified_files: List[str] = []
            for norm_rel, expected_sha in hashes.items():
                try:
                    actual_rel = _install_rel(target_dir, norm_rel)
                    file_path = ensure_safe_write_target(target_dir, target_dir / actual_rel)
                    if not file_path.is_file():
                        missing_files.append(norm_rel)
                    elif sha256_file(file_path) != expected_sha:
                        modified_files.append(norm_rel)
                except (CliError, OSError):
                    modified_files.append(norm_rel)
            manifest_info["checked"] = len(hashes)
            manifest_info["missing"] = missing_files
            manifest_info["modified"] = modified_files
            if missing_files:
                add_check(
                    "manifest.missing",
                    "warn",
                    f"Install manifest reports {len(missing_files)} missing file(s): {', '.join(missing_files)}",
                    "Re-run 'vise-manage install' to restore missing files.",
                )
            if modified_files:
                add_check(
                    "manifest.modified",
                    "warn",
                    f"Install manifest reports {len(modified_files)} modified file(s): {', '.join(modified_files)}",
                    "Verify intentional edits. To restore a file, delete it and re-run 'vise-manage install'.",
                )
            if not problems and not missing_files and not modified_files:
                add_check(
                    "manifest.integrity",
                    "ok",
                    f"Install manifest verified ({len(hashes)} file(s) match SHA-256)",
                )

    # 5c. mods/ Layer 1 loose overrides & mods/stream/ Layer 2 streaming assets
    mods_info = _scan_mods(target_dir)
    if mods_info["exists"]:
        add_check(
            "mods.inventory",
            "ok",
            (
                f"mods/ inventory: {mods_info['layer1_count']} Layer 1 override(s), "
                f"{mods_info['layer2_count']} Layer 2 stream asset(s) "
                f"({mods_info['layer2_rsc8_valid']} RSC8 valid)"
            ),
        )
        if mods_info["layer2_non_rsc8"] > 0:
            bad_names = [a["rel_path"] for a in mods_info["layer2"] if not a["is_rsc8"]][:5]
            extra = (
                f" (+{mods_info['layer2_non_rsc8'] - len(bad_names)} more)"
                if mods_info["layer2_non_rsc8"] > len(bad_names)
                else ""
            )
            add_check(
                "mods.stream_rsc8",
                "warn",
                (
                    f"{mods_info['layer2_non_rsc8']} Layer 2 asset(s) in mods/stream/ lack "
                    f"RSC8 magic (0x38435352): {', '.join(bad_names)}{extra}"
                ),
                "Verify non-RSC8 files in mods/stream/ are valid RAGE9 streaming resources or move loose data into mods/<mount>/.",
            )
        total_long = mods_info["layer1_long_paths"] + mods_info["layer2_long_paths"]
        if total_long > 0:
            add_check(
                "mods.path_length",
                "warn",
                (
                    f"{total_long} mod file(s) exceed RAGE's {VFS_MAX_LOCAL_PATH_BYTES}-byte local path limit "
                    f"(Layer 1={mods_info['layer1_long_paths']}, Layer 2={mods_info['layer2_long_paths']})"
                ),
                "Move the runner folder closer to drive root or shorten mod filenames below 250 UTF-8 bytes.",
            )

    # 5d. Plugin user configs (plugins/vise-mnk.ini & plugins/vise-menu-settings.json, when present)
    plugin_configs = _inspect_plugin_user_configs(plugins_dir)
    mnk_cfg_info = plugin_configs["vise_mnk_ini"]
    if mnk_cfg_info["exists"]:
        if mnk_cfg_info["errors"]:
            for err in mnk_cfg_info["errors"]:
                add_check(
                    "config.vise_mnk_ini",
                    "error",
                    f"plugins/vise-mnk.ini error: {err}",
                    "Fix plugins/vise-mnk.ini or reset it with 'vise-manage mnk --target <runner_dir> --enable'.",
                )
        else:
            vals = mnk_cfg_info["values"]
            add_check(
                "config.vise_mnk_ini",
                "ok",
                (
                    f"plugins/vise-mnk.ini valid (enabled={str(vals['enabled']).lower()}, "
                    f"sens={vals['sensitivity']:.2f}, aim={vals['aim_sens_mult']:.2f}, "
                    f"deadzone={vals['deadzone_comp']:.2f})"
                ),
            )
        for clamped in mnk_cfg_info["clamped"]:
            add_check(
                f"config.vise_mnk_ini.clamped.{clamped['key']}",
                "warn",
                (
                    f"plugins/vise-mnk.ini {clamped['key']}={clamped['configured']} is outside "
                    f"[{clamped['min']:.2f}, {clamped['max']:.2f}] and will be clamped to "
                    f"{clamped['clamped']:.2f}"
                ),
                f"Set {clamped['key']} in plugins/vise-mnk.ini within [{clamped['min']:.2f}, {clamped['max']:.2f}] or via 'vise-manage mnk'.",
            )
        for warn_msg in mnk_cfg_info["warnings"]:
            add_check(
                "config.vise_mnk_ini.warn",
                "warn",
                f"plugins/vise-mnk.ini: {warn_msg}",
                "Remove unknown or malformed lines from plugins/vise-mnk.ini or rewrite it via 'vise-manage mnk'.",
            )

    menu_cfg_info = plugin_configs["vise_menu_settings_json"]
    if menu_cfg_info["exists"]:
        if menu_cfg_info["ok"]:
            add_check(
                "config.vise_menu_settings",
                "ok",
                "plugins/vise-menu-settings.json valid (JSON object)",
            )
        else:
            add_check(
                "config.vise_menu_settings",
                "warn",
                f"plugins/vise-menu-settings.json invalid: {menu_cfg_info['error']}",
                "Back up and remove plugins/vise-menu-settings.json so vise-menu.asi regenerates clean defaults.",
            )

    locales_info = plugin_configs["locales"]
    if locales_info["exists"]:
        if locales_info["invalid"]:
            for bad in locales_info["invalid"]:
                add_check(
                    f"config.vise_menu_locales.{bad['name']}",
                    "warn",
                    f"plugins/locales/{bad['name']} invalid: {bad['error']}",
                    f"Fix the JSON syntax in plugins/locales/{bad['name']} or remove the file.",
                    path=bad["path"],
                )
        elif locales_info["files"]:
            add_check(
                "config.vise_menu_locales",
                "ok",
                f"plugins/locales/ valid ({len(locales_info['files'])} community locale override(s))",
                path=locales_info["path"],
            )

    # 6. vise.log analysis
    log_path = target_dir / "vise.log"
    log_info = parse_vise_log(log_path)
    log_faults = scan_vise_log_runtime_faults(log_path)
    log_info["runtime_faults"] = log_faults
    if not log_info["exists"]:
        add_check(
            "log.presence",
            "ok",
            "No vise.log yet (launch the runner once to capture live runtime diagnostics)",
        )
        add_check(
            "log.runtime_health",
            "ok",
            "No vise.log yet (game not launched yet)",
        )
    else:
        if log_info["matched_image"]:
            mi = log_info["matched_image"]
            add_check(
                "log.matched_image",
                "ok",
                f"Matched {mi['executable']} ({mi['build']}) at base {mi['base']}",
            )
        else:
            add_check(
                "log.matched_image",
                "warn",
                "vise.log has no matched target image (runner may have stayed in WAITING_FOR_IMAGE)",
                "Verify profiles/1.0.2.1.json matches your title build and the runner mapped game_scarlett_master.exe.",
            )

        if log_info["verified_natives"] is not None:
            skipped = log_info["skipped_natives"] or 0
            add_check(
                "log.natives",
                "ok",
                f"Live natives verified: {log_info['verified_natives']} verified, {skipped} skipped",
            )

        hook_st = log_info["script_thread_hook"]
        if hook_st["status"] == "installed":
            add_check(
                "log.script_hook",
                "ok",
                f"Script-thread inline hook installed at {hook_st['address']} (rva={hook_st['rva']}, len={hook_st['patch_len']})",
            )
        elif hook_st["status"] == "skipped":
            add_check(
                "log.script_hook",
                "warn",
                f"Script-thread inline hook skipped ({hook_st['detail']})",
                "Check runner W^X/SELinux settings or conflicting hooks at 0x03DE2550.",
            )

        if log_info["plugin_load_counts"] and log_info["plugin_load_counts"]["failed"] > 0:
            failed_n = log_info["plugin_load_counts"]["failed"]
            add_check(
                "log.plugin_failures",
                "error",
                f"vise.log reports {failed_n} plugin load failure(s)",
                "Check the [ERROR] lines in vise.log and disable or rebuild failing plugins.",
            )

        if log_info.get("vicehook_overlay_hidden"):
            add_check(
                "log.overlay_vicehook",
                "warn",
                "vise.log: ViceHook overlay draw skipped because enable_overlay=false",
                "Set enable_overlay = true in vise.ini so ViceHook plugins (such as Kerosene) can render.",
            )

        for w in log_info["warnings"]:
            add_check("log.warn", "warn", f"vise.log:{w['line']}: {w['message']}", w["fix"])
        for e in log_info["errors"]:
            add_check("log.error", "error", f"vise.log:{e['line']}: {e['message']}", e["fix"])

        fault_count = int(log_faults.get("fault_count") or 0)
        if fault_count == 0:
            add_check(
                "log.runtime_health",
                "ok",
                "vise.log tail shows no runtime faults",
            )
        else:
            snippet = log_faults.get("last_snippet") or ""
            add_check(
                "log.runtime_health",
                "warn",
                f"vise.log tail has {fault_count} runtime fault line(s); last: {snippet}",
                "Review recent [ERROR], SEH, fault, exception, or unhandled lines in vise.log.",
            )

    error_count = sum(1 for c in checks if c["status"] == "error")
    warn_count = sum(1 for c in checks if c["status"] == "warn")
    ok_count = sum(1 for c in checks if c["status"] == "ok")
    overall = "unhealthy" if error_count > 0 else ("warnings" if warn_count > 0 else "healthy")

    report = {
        "schema": "vise.doctor.v1",
        "target": str(target_dir),
        "requested_target": str(requested_dir),
        "redirected": redirected,
        "platform": platform,
        "status": overall,
        "summary": {"ok": ok_count, "warnings": warn_count, "errors": error_count},
        "runner": {
            "executables": runner_exes,
            "present": bool(runner_exes),
            "redirected": redirected,
            "pengvin": pengvin_ctx,
        },
        "proxy_state": proxy_state,
        "bundle": bundle_info,
        "runtime_binaries": runtime_binaries,
        "config": {
            "path": str(ini_path),
            "exists": cfg_result.file_found,
            "ok": cfg_result.ok,
            "values": cfg_result.config,
            "errors": cfg_result.errors,
            "duplicate_keys": cfg_result.duplicate_keys,
            "clamped_limits": cfg_result.clamped_limits,
            "ignored_luau_keys": cfg_result.ignored_luau_keys,
        },
        "profiles": {
            "dir": str(profiles_dir),
            "build_profile_ok": prof_ok,
            "build_profile": prof_data if prof_ok else None,
            "natives_catalog_ok": nat_ok,
            "natives_catalog": nat_data if nat_ok else None,
        },
        "plugins": plugins,
        "plugins_layout": plugins_layout,
        "scripts": scripts,
        "lib_dir": lib_dir_info,
        "lib_modules": lib_modules,
        "mods": mods_info,
        "plugin_configs": plugin_configs,
        "manifest": manifest_info,
        "log": log_info,
        "checks": checks,
    }

    if args.json:
        print(json.dumps(report, indent=2))
    else:
        print(f"VISE Doctor ({platform}) - {target_dir}")
        print(f"Status: {overall.upper()} ({ok_count} ok, {warn_count} warning(s), {error_count} error(s))")
        print()
        for chk in checks:
            tag = {"ok": "OK  ", "warn": "WARN", "error": "ERR "}[chk["status"]]
            print(f"  [{tag}] {chk['message']}")
            if chk.get("fix"):
                print(f"         Fix: {chk['fix']}")

        if log_info["exists"]:
            print()
            print("Runtime Log Summary (vise.log):")
            if log_info["matched_image"]:
                mi = log_info["matched_image"]
                print(f"  Image Base     : {mi['base']} ({mi['executable']} {mi['build']})")
            if log_info["verified_natives"] is not None:
                print(
                    f"  Verified Native: {log_info['verified_natives']} "
                    f"(skipped={log_info['skipped_natives']}, registered={log_info['total_registered_natives']})"
                )
            if log_info["loaded_plugins"]:
                print(f"  Loaded Plugins : {', '.join(log_info['loaded_plugins'])}")
            hook_st = log_info["script_thread_hook"]
            print(
                f"  Script Hook    : {hook_st['status']}"
                + (f" @ {hook_st['address']}" if hook_st.get("address") else "")
            )
            if log_info["luau_watch"]["status"] != "not_observed":
                lw = log_info["luau_watch"]
                print(f"  Luau Watch     : {lw['status']}" + (f" ({lw['path']})" if lw.get("path") else ""))

    return 1 if error_count > 0 else 0


# ---------------------------------------------------------------------------
# Plugins & Scripts Enable / Disable / List
# ---------------------------------------------------------------------------


def _resolve_managed_dirs(target_dir: Path, key: str, default_subdir: str) -> Tuple[Path, Path]:
    if not target_dir.is_dir():
        raise CliError(f"Target runner directory does not exist: '{target_dir}'")
    cfg = load_vise_ini(target_dir / "vise.ini").config
    rel = cfg.get(key, default_subdir)
    if not is_safe_relative_subdir(rel):
        rel = default_subdir
    active_dir = ensure_within_dir(target_dir, target_dir / rel)
    disabled_dir = active_dir / ".disabled"
    return active_dir, disabled_dir


def _find_item_in_dir(
    directory: Path, validated_name: str, extensions: Sequence[str], kind: str
) -> Path:
    if directory.is_symlink():
        raise CliError(f"Refusing to operate on symlinked {kind} directory: '{directory}'")
    if not directory.is_dir():
        raise CliError(f"Directory does not exist: '{directory}'")

    allowed_exts = tuple(ext.lower() for ext in extensions)

    def _has_allowed_ext(name: str) -> bool:
        low = name.lower()
        return any(low.endswith(ext) for ext in allowed_exts)

    direct = directory / validated_name
    if direct.is_symlink():
        raise CliError(f"Refusing to move symlinked {kind}: '{direct}'")
    if direct.is_file():
        if not _has_allowed_ext(direct.name):
            ext_list = ", ".join(allowed_exts)
            raise CliError(
                f"Refusing to move non-{kind} file '{direct.name}' (expected extension: {ext_list})."
            )
        return ensure_safe_write_target(directory, direct)

    # Case-insensitive exact match or extension-completed match
    candidates: List[Path] = []
    lower_target = validated_name.lower()
    possible_names = {lower_target} if _has_allowed_ext(lower_target) else set()
    if not _has_allowed_ext(lower_target):
        for ext in allowed_exts:
            possible_names.add(lower_target + ext)

    for entry in sorted(directory.iterdir(), key=lambda p: p.name.lower()):
        if entry.name.lower() in possible_names:
            if entry.is_symlink():
                raise CliError(f"Refusing to move symlinked {kind}: '{entry}'")
            if entry.is_file():
                candidates.append(entry)

    if len(candidates) == 1:
        return ensure_safe_write_target(directory, candidates[0])
    if len(candidates) > 1:
        names = ", ".join(c.name for c in candidates)
        raise CliError(
            f"Ambiguous {kind} name '{validated_name}': matches {names}. Specify the full filename."
        )
    raise CliError(f"{kind.capitalize()} '{validated_name}' not found in '{directory}'.")


def _toggle_item(
    src_dir: Path,
    dst_dir: Path,
    raw_name: str,
    extensions: Sequence[str],
    kind: str,
    action_label: str,
    force: bool = False,
) -> Dict[str, str]:
    safe_name = validate_single_filename(raw_name, kind)
    if src_dir.is_symlink():
        raise CliError(f"Refusing to operate on symlinked {kind} directory: '{src_dir}'")
    if dst_dir.is_symlink():
        raise CliError(f"Refusing to operate on symlinked {kind} directory: '{dst_dir}'")
    try:
        src_file = _find_item_in_dir(src_dir, safe_name, extensions, kind)
    except CliError as src_err:
        err_msg = str(src_err)
        if (
            not err_msg.startswith(("Ambiguous ", "Refusing "))
            and dst_dir.is_dir()
            and not dst_dir.is_symlink()
        ):
            try:
                existing_dst = _find_item_in_dir(dst_dir, safe_name, extensions, kind)
            except CliError:
                existing_dst = None
            if existing_dst is not None:
                raise CliError(
                    f"{kind.capitalize()} '{existing_dst.name}' is already {action_label} ('{existing_dst}')."
                ) from None
        raise src_err
    dst_dir.mkdir(parents=True, exist_ok=True)
    dst_file = ensure_safe_write_target(dst_dir, dst_dir / src_file.name)

    if dst_file.exists() and not force:
        raise CliError(
            f"Destination '{dst_file}' already exists. Re-run with --force to replace it."
        )

    shutil.move(str(src_file), str(dst_file))
    return {
        "name": src_file.name,
        "action": action_label,
        "from": str(src_file),
        "to": str(dst_file),
    }


def cmd_plugins(args: argparse.Namespace) -> int:
    target_dir = Path(args.target).resolve()
    plugins_dir, disabled_dir = _resolve_managed_dirs(target_dir, "plugins_dir", "plugins")

    if args.action == "list":
        items = _scan_plugins(plugins_dir)
        payload = {
            "schema": "vise.plugins.v1",
            "target": str(target_dir),
            "plugins_dir": str(plugins_dir),
            "plugins": items,
        }
        if args.json:
            print(json.dumps(payload, indent=2))
        else:
            print(f"VISE Plugins - {plugins_dir}")
            if not items:
                print("  (no plugins found)")
            for p in items:
                state = "ENABLED " if p["state"] == "enabled" else "DISABLED"
                if p["exports_vise_plugin_init"]:
                    abi = "ABI-OK"
                elif p.get("exports_shvi_plugin_load"):
                    abi = "SHVI-COMPAT"
                elif p.get("imports_vicehook_dll"):
                    abi = "VICEHOOK-COMPAT"
                else:
                    abi = "NO-INIT"
                print(
                    f"  [{state}] {p['name']} ({p['format']} {p['arch']}, {abi}, {p['size_bytes']} bytes)"
                )
        return 0

    if not args.name:
        raise CliError(f"'plugins {args.action}' requires a plugin <name>.")

    if args.action == "disable":
        res = _toggle_item(
            plugins_dir,
            disabled_dir,
            args.name,
            (".asi", ".so"),
            "plugin",
            "disabled",
            force=args.force,
        )
    elif args.action == "enable":
        res = _toggle_item(
            disabled_dir,
            plugins_dir,
            args.name,
            (".asi", ".so"),
            "plugin",
            "enabled",
            force=args.force,
        )
    else:
        raise CliError(f"Unknown plugins action '{args.action}'.")

    if args.json:
        print(json.dumps(res, indent=2))
    else:
        print(f"Plugin '{res['name']}' {res['action']}: {res['to']}")
    return 0


def cmd_scripts(args: argparse.Namespace) -> int:
    target_dir = Path(args.target).resolve()
    scripts_dir, disabled_dir = _resolve_managed_dirs(target_dir, "scripts_dir", "scripts")

    if args.action == "list":
        items = _scan_scripts(scripts_dir)
        payload = {
            "schema": "vise.scripts.v1",
            "target": str(target_dir),
            "scripts_dir": str(scripts_dir),
            "scripts": items,
        }
        if args.json:
            print(json.dumps(payload, indent=2))
        else:
            print(f"VISE Luau Scripts - {scripts_dir}")
            if not items:
                print("  (no .luau scripts found)")
            for s in items:
                state = "ENABLED " if s["state"] == "enabled" else "DISABLED"
                warn = " [over the size limit]" if s["over_size_limit"] else ""
                print(f"  [{state}] {s['name']} ({s['size_bytes']} bytes){warn}")
        return 0

    if not args.name:
        raise CliError(f"'scripts {args.action}' requires a script <name>.")

    if args.action == "disable":
        res = _toggle_item(
            scripts_dir,
            disabled_dir,
            args.name,
            (".luau",),
            "script",
            "disabled",
            force=args.force,
        )
    elif args.action == "enable":
        res = _toggle_item(
            disabled_dir,
            scripts_dir,
            args.name,
            (".luau",),
            "script",
            "enabled",
            force=args.force,
        )
    else:
        raise CliError(f"Unknown scripts action '{args.action}'.")

    if args.json:
        print(json.dumps(res, indent=2))
    else:
        print(f"Script '{res['name']}' {res['action']}: {res['to']}")
    return 0


# ---------------------------------------------------------------------------
# Offline Terminal Lookup (1.0.2.1 Binary-Verified Datasets)
# ---------------------------------------------------------------------------

LOOKUP_KINDS = ("all", "native", "vehicle", "weapon", "explosion", "radio", "mod", "protagonist", "landmark")

_LOOKUP_KIND_ORDER: Dict[str, int] = {
    "native": 0,
    "vehicle": 1,
    "weapon": 2,
    "explosion": 3,
    "radio": 4,
    "mod": 5,
    "protagonist": 6,
    "landmark": 7,
}

_KNOWN_NATIVE_ABI_NOTES: Dict[str, str] = {
    "0X895CEAF912BFC7FF": "DEAD write-only queue in 1.0.2.1; use PERSCHAR swap",
    "0X91D0AAF83DCF226A": "Returns RADIANS (not degrees) in 1.0.2.1",
    "0XA7D6A859FDAD2D4A": "Returns RADIANS (not degrees) in 1.0.2.1",
    "0XA0A1CFBB9A79C349": "Always pass scriptResourceId=0 (-1 crashes on bit 30)",
}


def discover_repo_root(repo_arg: Optional[str] = None) -> Path:
    """Resolve the VISE repository root containing profiles/ and docs/re-deep/."""
    if repo_arg:
        repo_path = Path(repo_arg).resolve()
        if not repo_path.is_dir():
            raise CliError(f"Repository path does not exist or is not a directory: '{repo_path}'")
        return repo_path

    candidates = [
        Path(__file__).resolve().parent.parent,
        Path.cwd().resolve(),
    ]
    for cand in candidates:
        if (cand / "profiles" / "natives.1.0.2.1.json").is_file() or (
            cand / "docs" / "re-deep"
        ).is_dir():
            return cand
    return candidates[0]


def _abi_patches_path(root: Path) -> Path:
    source = root / "docs" / "ragetools-pr-patches.json"
    return source if source.is_file() else root / "tools" / source.name


def _normalize_hex_str(raw: str) -> str:
    s = raw.strip().lower()
    if s.startswith("0x"):
        s = s[2:]
    return s.lstrip("0") or "0"


def _parse_hex_query(query: str) -> Optional[str]:
    s = query.strip().lower()
    if s.startswith("0x"):
        body = s[2:]
        if body and all(ch in "0123456789abcdef" for ch in body):
            return body.lstrip("0") or "0"
        return None
    if len(s) in (8, 16) and all(ch in "0123456789abcdef" for ch in s):
        return s.lstrip("0") or "0"
    return None


def _compact_note(text: str, limit: int = 120) -> str:
    clean = " ".join(text.split())
    if len(clean) <= limit:
        return clean
    return clean[: limit - 3].rstrip() + "..."


def _score_lookup_candidate(
    query_low: str,
    query_hex: Optional[str],
    *,
    name: str,
    hashes: Sequence[str],
    exact_ids: Sequence[str] = (),
    primary_fields: Sequence[str] = (),
    secondary_fields: Sequence[str] = (),
) -> Optional[int]:
    """Return a match tier (0=best .. 4=broadest) or None if no match."""
    name_low = name.lower()
    short_name_low = name_low.split("::", 1)[1] if "::" in name_low else name_low

    # Tier 0: Exact match on hash, canonical/short name, or explicit numeric ID
    if query_hex is not None:
        for h in hashes:
            if h and _normalize_hex_str(h) == query_hex:
                return 0
    if query_low == name_low or query_low == short_name_low:
        return 0
    for eid in exact_ids:
        if eid and query_low == eid.lower():
            return 0
    if name_low.startswith("exp_tag_") and query_low == name_low[8:]:
        return 0
    if name_low.startswith("radio_genre_") and query_low == name_low[12:]:
        return 0
    if name_low.startswith("weapon_") and query_low == name_low[7:]:
        return 0

    # Tier 1: Prefix match on name, short name, or stripped enum prefix
    if (
        name_low.startswith(query_low)
        or short_name_low.startswith(query_low)
        or (name_low.startswith("exp_tag_") and name_low[8:].startswith(query_low))
        or (name_low.startswith("radio_genre_") and name_low[12:].startswith(query_low))
        or (name_low.startswith("weapon_") and name_low[7:].startswith(query_low))
    ):
        return 1
    for pf in primary_fields:
        if pf and pf.lower() == query_low:
            return 1

    # Tier 2: Underscore/space token match in name or primary fields
    tokens = [t for t in re.split(r"[^a-z0-9]+", name_low) if t]
    if query_low in tokens:
        return 2
    for pf in primary_fields:
        if not pf:
            continue
        p_low = pf.lower()
        if p_low.startswith(query_low) or query_low in [
            t for t in re.split(r"[^a-z0-9]+", p_low) if t
        ]:
            return 2

    # Tier 3: Substring match in name, hashes, or primary fields
    if query_low in name_low:
        return 3
    if query_hex is not None:
        for h in hashes:
            if h and query_hex in _normalize_hex_str(h):
                return 3
    for pf in primary_fields:
        if pf and query_low in pf.lower():
            return 3

    # Tier 4: Substring match in secondary metadata/notes
    for sf in secondary_fields:
        if sf and query_low in sf.lower():
            return 4

    return None


def _load_json_optional(
    path: Path,
    rel_label: str,
    loaded: List[str],
    missing: List[str],
) -> Optional[Dict[str, Any]]:
    if not path.is_file():
        missing.append(rel_label)
        return None
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise CliError(f"Failed to parse dataset '{path}': {exc}") from exc
    if not isinstance(data, dict):
        raise CliError(f"Dataset '{path}' root must be a JSON object.")
    loaded.append(rel_label)
    return data


def perform_lookup(
    query: str,
    *,
    kind: str = "all",
    limit: int = 25,
    repo_root: Optional[Path] = None,
) -> Dict[str, Any]:
    """Search VISE's offline binary-verified 1.0.2.1 datasets."""
    clean_query = query.strip()
    if not clean_query:
        raise CliError("Lookup query must not be empty.")
    if kind not in LOOKUP_KINDS:
        raise CliError(f"Invalid --kind '{kind}'. Expected one of: {', '.join(LOOKUP_KINDS)}.")
    if limit < 1:
        raise CliError("--limit must be a positive integer (>= 1).")

    root = repo_root if repo_root is not None else discover_repo_root()
    q_low = clean_query.lower()
    q_hex = _parse_hex_query(clean_query)

    datasets_loaded: List[str] = []
    datasets_missing: List[str] = []
    scored: List[Tuple[Tuple[int, int, int, str], Dict[str, Any]]] = []
    native_names: List[str] = []

    def add_match(tier: int, entry: Dict[str, Any]) -> None:
        sort_key = (
            tier,
            _LOOKUP_KIND_ORDER.get(str(entry["kind"]), 99),
            len(str(entry["name"])),
            str(entry["name"]).lower(),
        )
        scored.append((sort_key, entry))

    # 1. Natives: profiles/natives.1.0.2.1.json + docs/re-deep/discovered-unnamed-natives.json
    #    (+ optional ABI audit enrichment from docs/ragetools-pr-patches.json)
    if kind in ("all", "native"):
        natives_data = _load_json_optional(
            root / "profiles" / "natives.1.0.2.1.json",
            "profiles/natives.1.0.2.1.json",
            datasets_loaded,
            datasets_missing,
        )
        disc_data = _load_json_optional(
            root / "docs" / "re-deep" / "discovered-unnamed-natives.json",
            "docs/re-deep/discovered-unnamed-natives.json",
            datasets_loaded,
            datasets_missing,
        )
        patches_path = _abi_patches_path(root)
        patches_by_hash: Dict[str, Dict[str, Any]] = {}
        if patches_path.is_file():
            try:
                pdata = json.loads(patches_path.read_text(encoding="utf-8"))
                for patch in pdata.get("patches", []):
                    ph = str(patch.get("hash", "")).strip().upper()
                    if ph:
                        patches_by_hash[ph] = patch
                datasets_loaded.append(patches_path.relative_to(root).as_posix())
            except (OSError, json.JSONDecodeError):
                pass

        disc_by_hash: Dict[str, Dict[str, Any]] = {}
        if disc_data:
            for item in disc_data.get("discoveries", []):
                dh = str(item.get("hash", "")).strip().upper()
                if dh:
                    disc_by_hash[dh] = item

        seen_native_hashes: Dict[str, bool] = {}

        def evaluate_native(
            h_raw: str,
            name: str,
            rva: str,
            source: str,
            disc_item: Optional[Dict[str, Any]],
        ) -> None:
            h_upper = h_raw.upper()
            patch = patches_by_hash.get(h_upper)
            ns = name.split("::", 1)[0] if "::" in name else (
                str(disc_item.get("namespace", "")) if disc_item else ""
            )

            primary: List[str] = [ns, rva]
            secondary: List[str] = []
            notes_parts: List[str] = []

            if rva:
                notes_parts.append(f"RVA {rva}")

            if disc_item:
                prop = str(disc_item.get("proposed_name", "")).strip()
                orig = str(disc_item.get("original_handlers_name", "")).strip()
                prior = str(disc_item.get("prior_vi_name", "")).strip()
                abi_sig = str(disc_item.get("abi_sig", "")).strip()
                conf = str(disc_item.get("confidence", "")).strip()
                if prop and prop != name:
                    primary.append(prop)
                    notes_parts.append(f"proposed={prop}")
                if orig:
                    primary.append(orig)
                if prior and prior != name:
                    secondary.append(prior)
                if abi_sig:
                    notes_parts.append(f"sig={abi_sig}")
                    secondary.append(abi_sig)
                if conf:
                    notes_parts.append(f"discovered:{conf}")
                for ev in disc_item.get("evidence_strings") or []:
                    secondary.append(str(ev))

            if patch:
                vsig = str(patch.get("verified_x64_sig", "")).strip()
                sev = str(patch.get("severity", "")).strip()
                cats = [str(c) for c in (patch.get("categories") or [])]
                if vsig:
                    notes_parts.append(f"x64={vsig}")
                    secondary.append(vsig)
                if sev == "critical_crash_hazard":
                    notes_parts.append("CRASH-HAZARD")
                elif "noop_or_const_stub" in cats:
                    notes_parts.append("NOOP/STUB")
                elif "u64_width_mismatch" in cats:
                    notes_parts.append("u64-arg")
                pnote = str(patch.get("note", "")).strip()
                if pnote:
                    secondary.append(pnote)

            known_note = _KNOWN_NATIVE_ABI_NOTES.get(h_upper)
            if known_note:
                notes_parts.append(known_note)
                secondary.append(known_note)

            tier = _score_lookup_candidate(
                q_low,
                q_hex,
                name=name,
                hashes=[h_raw],
                primary_fields=primary,
                secondary_fields=secondary,
            )
            if tier is None:
                return

            entry: Dict[str, Any] = {
                "kind": "native",
                "name": name,
                "hash": h_raw,
                "id_or_class": ns or "-",
                "rva": rva,
                "abi_notes": "; ".join(notes_parts) if notes_parts else "-",
                "source": source,
            }
            if disc_item:
                entry["discovered_unnamed"] = True
                entry["confidence"] = disc_item.get("confidence")
                if disc_item.get("abi_sig"):
                    entry["abi_sig"] = disc_item["abi_sig"]
                if disc_item.get("proposed_name"):
                    entry["proposed_name"] = disc_item["proposed_name"]
                if disc_item.get("original_handlers_name"):
                    entry["original_handlers_name"] = disc_item["original_handlers_name"]
            if patch:
                if patch.get("verified_x64_sig"):
                    entry["verified_x64_sig"] = patch["verified_x64_sig"]
                if patch.get("severity"):
                    entry["abi_severity"] = patch["severity"]
                if patch.get("categories"):
                    entry["abi_categories"] = list(patch["categories"])
            add_match(tier, entry)

        if natives_data:
            for n in natives_data.get("natives", []):
                h_raw = str(n.get("hash", "")).strip()
                name = str(n.get("name", "")).strip()
                rva = str(n.get("rva", "")).strip()
                if not h_raw or not name:
                    continue
                h_upper = h_raw.upper()
                seen_native_hashes[h_upper] = True
                native_names.append(name)
                disc_item = disc_by_hash.get(h_upper)
                src = (
                    "profiles/natives.1.0.2.1.json+discovered-unnamed-natives.json"
                    if disc_item
                    else "profiles/natives.1.0.2.1.json"
                )
                evaluate_native(h_raw, name, rva, src, disc_item)

        if disc_data:
            for item in disc_data.get("discoveries", []):
                h_raw = str(item.get("hash", "")).strip()
                if not h_raw or h_raw.upper() in seen_native_hashes:
                    continue
                name = str(
                    item.get("proposed_name")
                    or item.get("original_handlers_name")
                    or h_raw
                ).strip()
                rva = str(item.get("rva", "")).strip()
                evaluate_native(
                    h_raw,
                    name,
                    rva,
                    "docs/re-deep/discovered-unnamed-natives.json",
                    item,
                )

    # 2. Vehicles & Landmarks: docs/re-deep/scarlett-1.0.2.1-assets.json
    if kind in ("all", "vehicle", "landmark"):
        assets_data = _load_json_optional(
            root / "docs" / "re-deep" / "scarlett-1.0.2.1-assets.json",
            "docs/re-deep/scarlett-1.0.2.1-assets.json",
            datasets_loaded,
            datasets_missing,
        )
        if assets_data:
            veh_sec = (assets_data.get("vehicles") or {}) if kind in ("all", "vehicle") else {}
            for v in veh_sec.get("catalog", []):
                model = str(v.get("model", "")).strip()
                mm3 = str(v.get("mm3_lo64", "")).strip()
                joaat = str(v.get("joaat32", "")).strip()
                disp = str(v.get("display_name", "")).strip()
                cat = str(v.get("category", "")).strip()
                gxt = str(v.get("gxt_label", "")).strip()
                verified = bool(v.get("binary_verified", False))
                tier = _score_lookup_candidate(
                    q_low,
                    q_hex,
                    name=model,
                    hashes=[mm3, joaat],
                    primary_fields=[disp, cat, gxt],
                )
                if tier is not None:
                    v_tag = "binary-verified" if verified else "catalog"
                    notes = f"{disp} ({v_tag}); MM3_lo64 u64 model hash"
                    if joaat:
                        notes += f"; joaat32={joaat}"
                    add_match(
                        tier,
                        {
                            "kind": "vehicle",
                            "name": model,
                            "hash": mm3,
                            "id_or_class": cat or "-",
                            "display_name": disp,
                            "category": cat,
                            "mm3_lo64": mm3,
                            "joaat32": joaat,
                            "binary_verified": verified,
                            "abi_notes": notes,
                            "source": "docs/re-deep/scarlett-1.0.2.1-assets.json",
                        },
                    )

            for v in veh_sec.get("binary_only_extra_vehicle_hashes", []):
                model = str(v.get("model", "")).strip()
                mm3 = str(v.get("mm3_lo64", "")).strip()
                vnotes = str(v.get("notes", "")).strip()
                tier = _score_lookup_candidate(
                    q_low,
                    q_hex,
                    name=model,
                    hashes=[mm3],
                    secondary_fields=[vnotes],
                )
                if tier is not None:
                    add_match(
                        tier,
                        {
                            "kind": "vehicle",
                            "name": model,
                            "hash": mm3,
                            "id_or_class": "binary_only_extra",
                            "mm3_lo64": mm3,
                            "binary_verified": True,
                            "abi_notes": f"MM3_lo64 u64; {_compact_note(vnotes, 90)}"
                            if vnotes
                            else "MM3_lo64 u64 (binary-only extra)",
                            "source": "docs/re-deep/scarlett-1.0.2.1-assets.json",
                        },
                    )

            # Landmarks included in `all` and `landmark` queries
            if kind in ("all", "landmark"):
                coords_sec = assets_data.get("leonida_map_coordinates") or {}
                for lm in coords_sec.get("binary_verified_coordinates", []):
                    lm_id = str(lm.get("id", "")).strip()
                    region = str(lm.get("region", "")).strip()
                    x = lm.get("x")
                    y = lm.get("y")
                    z = lm.get("z")
                    safe_z = lm.get("safe_teleport_z", z)
                    proof = str(lm.get("proof", "")).strip()
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=lm_id,
                        hashes=[],
                        primary_fields=[region, str(lm.get("kind", ""))],
                        secondary_fields=[proof],
                    )
                    if tier is not None:
                        coord_str = f"({x:.1f}, {y:.1f}, {z:.1f})" if isinstance(x, (int, float)) else "-"
                        add_match(
                            tier,
                            {
                                "kind": "landmark",
                                "name": lm_id,
                                "hash": str(lm.get("rdata_rva", "-")),
                                "id_or_class": region or "leonida",
                                "coords": {"x": x, "y": y, "z": z, "safe_teleport_z": safe_z},
                                "abi_notes": f"pos={coord_str} safe_z={safe_z}",
                                "source": "docs/re-deep/scarlett-1.0.2.1-assets.json",
                            },
                        )

                for anc in coords_sec.get("live_gameplay_reference_anchors", []):
                    aname = str(anc.get("name", "")).strip()
                    x = anc.get("x")
                    y = anc.get("y")
                    z = anc.get("z")
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=aname,
                        hashes=[],
                        primary_fields=["leonida", "anchor"],
                        secondary_fields=[str(anc.get("source", ""))],
                    )
                    if tier is not None:
                        coord_str = f"({x:.2f}, {y:.2f}, {z:.2f})" if isinstance(x, (int, float)) else "-"
                        add_match(
                            tier,
                            {
                                "kind": "landmark",
                                "name": aname,
                                "hash": "-",
                                "id_or_class": "live_anchor",
                                "coords": {"x": x, "y": y, "z": z},
                                "abi_notes": f"live-verified pos={coord_str}",
                                "source": "docs/re-deep/scarlett-1.0.2.1-assets.json",
                            },
                        )

    # 3. Explosions, Radio Genres & Weapons: docs/re-deep/explosions-radio-weapons-1.0.2.1.json
    if kind in ("all", "explosion", "radio", "weapon"):
        erw_data = _load_json_optional(
            root / "docs" / "re-deep" / "explosions-radio-weapons-1.0.2.1.json",
            "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
            datasets_loaded,
            datasets_missing,
        )
        if erw_data:
            if kind in ("all", "explosion"):
                exp_sec = erw_data.get("explosions") or {}
                for tag in exp_sec.get("tags", []):
                    tid = tag.get("id")
                    tname = str(tag.get("name") or f"EXP_TAG_#{tid}").strip()
                    jl = str(tag.get("joaat32_lower", "")).strip()
                    jcs = str(tag.get("joaat32_case_sensitive", "")).strip()
                    status = str(tag.get("status", "")).strip()
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=tname,
                        hashes=[jl, jcs],
                        exact_ids=[str(tid)],
                        primary_fields=["eExplosionTag", status],
                    )
                    if tier is not None:
                        add_match(
                            tier,
                            {
                                "kind": "explosion",
                                "name": tname,
                                "hash": jl or jcs or "-",
                                "id_or_class": f"id={tid}",
                                "id": tid,
                                "joaat32_lower": jl,
                                "joaat32_case_sensitive": jcs,
                                "status": status,
                                "abi_notes": (
                                    f"eExplosionTag={tid} ({status}); "
                                    "FIRE::ADD_EXPLOSION takes 7-cell packed Vec3"
                                ),
                                "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                            },
                        )

            if kind in ("all", "radio"):
                radio_sec = erw_data.get("radio") or {}
                genre_enum = radio_sec.get("radio_genre_enum") or {}
                for g in genre_enum.get("entries", []):
                    idx = g.get("index")
                    gname = str(g.get("name") or f"RadioGenre_{idx}").strip()
                    jl = str(g.get("joaat32_lower", "")).strip()
                    jcs = str(g.get("joaat32_case_sensitive", "")).strip()
                    status = str(g.get("status", "")).strip()
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=gname,
                        hashes=[jl, jcs],
                        exact_ids=[str(idx)],
                        primary_fields=["RadioGenre", status],
                    )
                    if tier is not None:
                        add_match(
                            tier,
                            {
                                "kind": "radio",
                                "name": gname,
                                "hash": jl or jcs or "-",
                                "id_or_class": f"genre[{idx}]",
                                "index": idx,
                                "joaat32_lower": jl,
                                "joaat32_case_sensitive": jcs,
                                "status": status,
                                "abi_notes": f"RadioGenre[{idx}] ({status}); JOAAT32 u32",
                                "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                            },
                        )

                for st in radio_sec.get("binary_verified_station_identifiers", []):
                    sname = str(st.get("name", "")).strip()
                    jl = str(st.get("joaat32_lower", "")).strip()
                    proof = str(st.get("proof", "")).strip()
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=sname,
                        hashes=[jl] if ".." not in jl else [],
                        primary_fields=["radio_station"],
                        secondary_fields=[proof],
                    )
                    if tier is not None:
                        add_match(
                            tier,
                            {
                                "kind": "radio",
                                "name": sname,
                                "hash": jl or "-",
                                "id_or_class": "station_id",
                                "abi_notes": f"JOAAT32 u32; {_compact_note(proof, 90)}",
                                "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                            },
                        )

            if kind in ("all", "weapon"):
                weap_sec = erw_data.get("weapons_and_ammo") or {}
                for w in weap_sec.get("binary_verified_weapon_hashes", []):
                    wname = str(w.get("name", "")).strip()
                    jl = str(w.get("joaat32_lower", "")).strip()
                    fn_rva = str(w.get("example_fn_rva", "")).strip()
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=wname,
                        hashes=[jl],
                        primary_fields=["weapon_hash", fn_rva],
                        secondary_fields=[str(w.get("example_disasm", ""))],
                    )
                    if tier is not None:
                        add_match(
                            tier,
                            {
                                "kind": "weapon",
                                "name": wname,
                                "hash": jl,
                                "id_or_class": "weapon_hash",
                                "joaat32_lower": jl,
                                "abi_notes": f"JOAAT32 u32 weapon hash (verified @ {fn_rva})",
                                "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                            },
                        )

                for wg in weap_sec.get("binary_verified_weapon_groups", []):
                    gname = str(wg.get("name", "")).strip()
                    jl = str(wg.get("joaat32_lower", "")).strip()
                    sw_idx = wg.get("switch_index_0x0049F170")
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=gname,
                        hashes=[jl],
                        primary_fields=["weapon_group"],
                    )
                    if tier is not None:
                        add_match(
                            tier,
                            {
                                "kind": "weapon",
                                "name": gname,
                                "hash": jl,
                                "id_or_class": "weapon_group",
                                "joaat32_lower": jl,
                                "abi_notes": f"JOAAT32 u32 weapon group (switch_idx={sw_idx})",
                                "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                            },
                        )

                for enum_name, enum_obj in (weap_sec.get("enums") or {}).items():
                    if not isinstance(enum_obj, dict):
                        continue
                    for item in enum_obj.get("entries", []):
                        ename = str(item.get("name", "")).strip()
                        val = item.get("value")
                        ehash = str(
                            item.get("joaat32_lower")
                            or item.get("joaat32_case_sensitive")
                            or ""
                        ).strip()
                        tier = _score_lookup_candidate(
                            q_low,
                            q_hex,
                            name=ename,
                            hashes=[ehash],
                            exact_ids=[str(val)] if val is not None else (),
                            primary_fields=[enum_name],
                        )
                        if tier is not None:
                            add_match(
                                tier,
                                {
                                    "kind": "weapon",
                                    "name": ename,
                                    "hash": ehash or "-",
                                    "id_or_class": f"{enum_name}={val}",
                                    "value": val,
                                    "abi_notes": f"{enum_name} value={val}",
                                    "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                                },
                            )

    # 4. Vehicle Mod Slots/Parts & Protagonist PersChar Hashes:
    #    docs/re-deep/player-swap-and-mods-1.0.2.1.json
    if kind in ("all", "mod", "protagonist"):
        pm_data = _load_json_optional(
            root / "docs" / "re-deep" / "player-swap-and-mods-1.0.2.1.json",
            "docs/re-deep/player-swap-and-mods-1.0.2.1.json",
            datasets_loaded,
            datasets_missing,
        )
        if pm_data:
            vm_sec = (pm_data.get("vehicle_mod_system") or {}) if kind in ("all", "mod") else {}
            for slot in vm_sec.get("binary_verified_mod_slots_and_categories", []):
                sname = str(slot.get("name", "")).strip()
                shash = str(slot.get("hash", "")).strip()
                tier = _score_lookup_candidate(
                    q_low,
                    q_hex,
                    name=sname,
                    hashes=[shash],
                    primary_fields=["mod_slot", "vehicle_mod"],
                )
                if tier is not None:
                    add_match(
                        tier,
                        {
                            "kind": "mod",
                            "name": sname,
                            "hash": shash,
                            "id_or_class": "mod_slot",
                            "abi_notes": "Vehicle mod slot/category (JOAAT32 u32; hash-addressed Mod Shop)",
                            "source": "docs/re-deep/player-swap-and-mods-1.0.2.1.json",
                        },
                    )

            for part in vm_sec.get("binary_verified_mod_parts", []):
                pname = str(part.get("name", "")).strip()
                phash = str(part.get("hash", "")).strip()
                pslot = str(part.get("slot", "")).strip()
                proofs = [str(p) for p in (part.get("proof") or [])]
                tier = _score_lookup_candidate(
                    q_low,
                    q_hex,
                    name=pname,
                    hashes=[phash],
                    primary_fields=["mod_part", pslot],
                    secondary_fields=proofs,
                )
                if tier is not None:
                    add_match(
                        tier,
                        {
                            "kind": "mod",
                            "name": pname,
                            "hash": phash,
                            "id_or_class": f"slot:{pslot}" if pslot else "mod_part",
                            "slot": pslot,
                            "abi_notes": f"Vehicle mod shop item (slot={pslot or 'unknown'}, JOAAT32 u32)",
                            "source": "docs/re-deep/player-swap-and-mods-1.0.2.1.json",
                        },
                    )

            ps_sec = pm_data.get("player_swap_and_perschar") or {}
            for prot in ps_sec.get("protagonists", []):
                pname = str(prot.get("name", "")).strip()
                short = str(prot.get("short_name", "")).strip()
                pchash = str(prot.get("perschar_hash", "")).strip()
                short_j = str(prot.get("short_name_joaat32", "")).strip()
                slot_id = str(prot.get("story_slot_id", "")).strip()
                mm3 = str(prot.get("mm3_lo64", "")).strip()
                tier = _score_lookup_candidate(
                    q_low,
                    q_hex,
                    name=pname,
                    hashes=[pchash, short_j, slot_id, mm3],
                    primary_fields=[short, "protagonist", "perschar"],
                )
                if tier is not None:
                    add_match(
                        tier,
                        {
                            "kind": "protagonist",
                            "name": pname,
                            "hash": pchash,
                            "id_or_class": f"perschar ({slot_id})",
                            "short_name": short,
                            "perschar_hash": pchash,
                            "short_name_joaat32": short_j,
                            "story_slot_id": slot_id,
                            "mm3_lo64": mm3,
                            "abi_notes": (
                                f"MM3_lo64={mm3}; swap via _CHANGE_PLAYER_PERSCHAR_ASYNC(hash, 0)"
                            ),
                            "source": "docs/re-deep/player-swap-and-mods-1.0.2.1.json",
                        },
                    )

    if not datasets_loaded:
        raise CliError(
            f"No VISE 1.0.2.1 lookup datasets found under '{root}'. "
            "Run from the VISE repository root or pass --repo <path>."
        )

    scored.sort(key=lambda pair: pair[0])
    total_matches = len(scored)
    results = [item for _, item in scored[:limit]]
    suggestions = _suggest_native_names(clean_query, native_names) if total_matches == 0 else []

    return {
        "schema": "vise.lookup.v1",
        "build": "1.0.2.1",
        "repo_root": str(root),
        "query": clean_query,
        "kind": kind,
        "limit": limit,
        "total_matches": total_matches,
        "returned": len(results),
        "datasets_loaded": datasets_loaded,
        "datasets_missing": datasets_missing,
        "results": results,
        "suggestions": suggestions,
    }


def _suggest_native_names(query: str, native_names: Sequence[str], limit: int = 5) -> List[str]:
    """Closest catalog names for a query that matched nothing, with or without NAMESPACE::."""
    by_lower: Dict[str, str] = {}
    for full in native_names:
        by_lower.setdefault(full.lower(), full)
        by_lower.setdefault(full.split("::", 1)[-1].lower(), full)
    suggestions: List[str] = []
    for close in difflib.get_close_matches(query.lower(), list(by_lower), n=limit * 2, cutoff=0.75):
        full = by_lower[close]
        if full not in suggestions:
            suggestions.append(full)
    return suggestions[:limit]


def _format_lookup_table(payload: Dict[str, Any]) -> str:
    results = payload["results"]
    header = (
        f"VISE Lookup ({payload['build']}) - query='{payload['query']}' "
        f"kind={payload['kind']} ({payload['returned']} of {payload['total_matches']} match(es))"
    )
    if not results:
        if payload.get("suggestions"):
            return header + "\n  No matches found. Did you mean: " + ", ".join(payload["suggestions"]) + "?"
        return header + "\n  No matches found."

    rows: List[Tuple[str, str, str, str, str]] = []
    for item in results:
        rows.append(
            (
                str(item.get("kind", "-")),
                str(item.get("name", "-")),
                str(item.get("hash", "-")),
                str(item.get("id_or_class", "-")),
                _compact_note(str(item.get("abi_notes", "-")), 96),
            )
        )

    cols = ("KIND", "NAME", "HASH", "ID / CLASS", "ABI / NOTES")
    widths = [
        max(len(cols[i]), max(len(r[i]) for r in rows))
        for i in range(4)
    ]
    # Cap overly wide NAME / ID columns so table remains readable in terminals
    widths[1] = min(widths[1], 46)
    widths[3] = min(widths[3], 24)

    def fmt_row(vals: Tuple[str, str, str, str, str]) -> str:
        parts = []
        for idx in range(4):
            cell = vals[idx]
            if len(cell) > widths[idx]:
                cell = cell[: widths[idx] - 3] + "..."
            parts.append(cell.ljust(widths[idx]))
        parts.append(vals[4])
        return "  ".join(parts)

    lines = [
        header,
        "",
        fmt_row(cols),
        "  ".join("-" * w for w in widths) + "  " + ("-" * 11),
    ]
    for r in rows:
        lines.append(fmt_row(r))

    if payload["total_matches"] > payload["returned"]:
        lines.append(
            f"\nShowing top {payload['returned']} of {payload['total_matches']} matches "
            "(pass --limit N to show more)."
        )
    return "\n".join(lines)


def cmd_lookup(args: argparse.Namespace) -> int:
    repo_root = discover_repo_root(args.repo)
    payload = perform_lookup(
        args.query,
        kind=args.kind,
        limit=args.limit,
        repo_root=repo_root,
    )
    if args.json:
        print(json.dumps(payload, indent=2))
    else:
        print(_format_lookup_table(payload))
    return 0


# ---------------------------------------------------------------------------
# validate Subcommand (delegates to scripts/validate-luau-scripts.py)
# ---------------------------------------------------------------------------


def cmd_validate(args: argparse.Namespace) -> int:
    scripts_root = Path(__file__).resolve().parent
    validator = scripts_root / "validate-luau-scripts.py"
    if not validator.is_file():
        msg = (
            f"Luau validator script not found: '{validator}'. "
            "Ensure scripts/validate-luau-scripts.py is present."
        )
        if args.json:
            print(json.dumps({"error": msg}, indent=2))
            return 2
        raise CliError(msg)

    cmd = [sys.executable, "-B", str(validator)]
    if args.paths:
        cmd.extend(args.paths)
    if args.repo:
        repo_root = discover_repo_root(args.repo)
        cmd.extend(["--natives", str(repo_root / "profiles" / "natives.1.0.2.1.json")])
        cmd.extend(["--patches", str(_abi_patches_path(repo_root))])
    if args.strict:
        cmd.append("--strict")
    if args.check:
        cmd.append("--check")
    if args.max_source_bytes is not None:
        cmd.extend(["--max-source-bytes", str(args.max_source_bytes)])
    if args.json:
        cmd.append("--json")

    proc = subprocess.run(cmd, check=False)
    return int(proc.returncode)


# ---------------------------------------------------------------------------
# test Subcommand (runs a Luau mod's tests offline with vise-mod-test)
# ---------------------------------------------------------------------------

MOD_TEST_EXE = "vise-mod-test.exe" if os.name == "nt" else "vise-mod-test"


def find_mod_test_runner(repo_root: Path, explicit: Optional[str] = None) -> Path:
    """Locate vise-mod-test: --runner, $VISE_MOD_TEST, a bundle's bin/, or the newest build."""
    chosen = explicit or os.environ.get("VISE_MOD_TEST")
    if chosen:
        path = Path(chosen).expanduser().resolve()
        if not path.is_file():
            raise CliError(f"vise-mod-test not found at '{path}'.")
        return path
    bundled = repo_root / "bin" / MOD_TEST_EXE
    if bundled.is_file():
        return bundled
    # A build folder at the top (build/, build-linux/) or one level down (build/luau-x64/),
    # with or without a configuration folder (Release/, Debug/).
    built = [
        p
        for pattern in (
            f"*/hosts/mod-test/{MOD_TEST_EXE}",
            f"*/hosts/mod-test/*/{MOD_TEST_EXE}",
            f"*/*/hosts/mod-test/{MOD_TEST_EXE}",
            f"*/*/hosts/mod-test/*/{MOD_TEST_EXE}",
        )
        for p in repo_root.glob(pattern)
        if p.is_file()
    ]
    if built:
        return max(built, key=lambda p: p.stat().st_mtime)
    on_path = shutil.which(MOD_TEST_EXE)
    if on_path:
        path = Path(on_path).resolve()
        if path.is_file():
            return path
    raise CliError(
        "vise-mod-test was not found. Build VISE with -DVISE_BUILD_LUAU_PLUGIN=ON "
        "(it is built next to the Luau plugin), or pass --runner <path>."
    )


def _snapshot_luau_tree(mod_dir: Path, tests_dir: Optional[Path] = None) -> Dict[str, Tuple[int, int]]:
    """Return {posix_path: (mtime_ns, size)} for all .luau files in mod_dir/tests_dir."""
    roots = [mod_dir]
    if tests_dir is not None and tests_dir.is_dir():
        try:
            tests_dir.relative_to(mod_dir)
        except ValueError:
            roots.append(tests_dir)
    snapshot: Dict[str, Tuple[int, int]] = {}
    for root in roots:
        for dirpath, dirnames, filenames in os.walk(root):
            dirnames[:] = sorted(d for d in dirnames if not d.startswith("."))
            for fname in sorted(filenames):
                if not fname.endswith(".luau"):
                    continue
                fpath = Path(dirpath) / fname
                try:
                    st = fpath.stat()
                except OSError:
                    continue
                snapshot[fpath.as_posix()] = (st.st_mtime_ns, st.st_size)
    return snapshot


def _run_mod_test_watch(
    cmd: List[str],
    mod_dir: Path,
    tests_dir: Optional[Path],
    poll_interval: float = 0.25,
    max_runs: Optional[int] = None,
) -> int:
    last_rc = 0
    runs = 0
    prev = _snapshot_luau_tree(mod_dir, tests_dir)
    try:
        while True:
            proc = subprocess.run(cmd, check=False)
            last_rc = int(proc.returncode)
            runs += 1
            if max_runs is not None and runs >= max_runs:
                return last_rc
            print("[watch] Waiting for .luau changes (Ctrl+C to stop)...", flush=True)
            while True:
                time.sleep(poll_interval)
                curr = _snapshot_luau_tree(mod_dir, tests_dir)
                if curr != prev:
                    prev = curr
                    print("\n[watch] Change detected; re-running tests...", flush=True)
                    break
    except KeyboardInterrupt:
        return last_rc


def cmd_test(args: argparse.Namespace) -> int:
    repo_root = discover_repo_root(args.repo)
    runner = find_mod_test_runner(repo_root, args.runner)
    mod_dir = Path(args.path).resolve()
    if not mod_dir.is_dir():
        raise CliError(f"Mod folder does not exist: '{mod_dir}'")

    cmd = [str(runner), str(mod_dir)]
    lib_dir = repo_root / "scripts" / "lib"
    if (lib_dir / "vise_test.luau").is_file():
        cmd.extend(["--lib", str(lib_dir)])
    natives = repo_root / "profiles" / "natives.1.0.2.1.json"
    if natives.is_file():
        cmd.extend(["--natives", str(natives)])
    tests_dir: Optional[Path] = None
    if args.tests:
        tests_dir = Path(args.tests).resolve()
        cmd.extend(["--tests", str(tests_dir)])
    if args.filter:
        cmd.extend(["--filter", args.filter])
    if args.seconds is not None:
        cmd.extend(["--seconds", str(args.seconds)])
    if args.verbose:
        cmd.append("--verbose")
    if args.keep:
        cmd.append("--keep")
    if getattr(args, "bail", False):
        cmd.append("--bail")
    if getattr(args, "list_tests", False):
        cmd.append("--list")
    if getattr(args, "json_out", None):
        json_arg = "-" if args.json_out == "-" else str(Path(args.json_out).resolve())
        cmd.extend(["--json", json_arg])
    if getattr(args, "junit_out", None):
        cmd.extend(["--junit", str(Path(args.junit_out).resolve())])

    if getattr(args, "watch", False):
        return _run_mod_test_watch(cmd, mod_dir, tests_dir)

    proc = subprocess.run(cmd, check=False)
    return int(proc.returncode)


# ---------------------------------------------------------------------------
# diff Subcommand (delegates to scripts/profile-diff.py)
# ---------------------------------------------------------------------------


def cmd_diff(args: argparse.Namespace) -> int:
    scripts_root = Path(__file__).resolve().parent
    diff_tool = scripts_root / "profile-diff.py"
    if not diff_tool.is_file():
        raise CliError(
            f"Profile diff script not found: '{diff_tool}'. "
            "Ensure scripts/profile-diff.py is present."
        )

    old_path = Path(args.old_profile)
    new_path = Path(args.new_profile)
    if not old_path.is_file():
        raise CliError(f"Old profile file not found: '{old_path}'")
    if not new_path.is_file():
        raise CliError(f"New profile file not found: '{new_path}'")

    cmd = [
        sys.executable,
        "-B",
        str(diff_tool),
        str(old_path),
        str(new_path),
        "--format",
        "json" if args.json else "markdown",
    ]
    if args.fail_on_breaking:
        cmd.append("--fail-on-breaking")
    if args.markdown_out:
        cmd.extend(["--markdown-out", args.markdown_out])
    if args.json_out:
        cmd.extend(["--json-out", args.json_out])

    if args.json:
        proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
        if proc.returncode == 1 and not proc.stdout.strip():
            err_msg = proc.stderr.strip() or "profile-diff failed"
            print(json.dumps({"error": err_msg}, indent=2))
            return 1
        if proc.stdout:
            sys.stdout.write(proc.stdout)
        if proc.stderr:
            sys.stderr.write(proc.stderr)
        return int(proc.returncode)

    proc = subprocess.run(cmd, check=False)
    return int(proc.returncode)


# ---------------------------------------------------------------------------
# new-mod Subcommand (delegates to create-vise-mod.ps1 / create-vise-mod.sh)
# ---------------------------------------------------------------------------


def _install_vscode_kit(out_dir: Path, vise_root: Optional[str]) -> List[str]:
    """Copy the VISE VS Code Modder Kit from sdk/vscode/ into <out_dir>/.vscode/."""
    candidates: List[Path] = []
    if vise_root:
        candidates.append(Path(vise_root) / "sdk" / "vscode")
    candidates.append(Path(__file__).resolve().parent.parent / "sdk" / "vscode")

    kit_src: Optional[Path] = None
    for cand in candidates:
        if cand.is_dir():
            kit_src = cand
            break
    if kit_src is None:
        raise CliError("VS Code Modder Kit directory 'sdk/vscode' not found.")

    resolved_root = kit_src.parent.parent.resolve()
    is_standalone_mod = out_dir.resolve() != resolved_root
    vise_root_posix = resolved_root.as_posix().rstrip("/")

    vscode_dir = out_dir / ".vscode"
    vscode_dir.mkdir(parents=True, exist_ok=True)

    copied: List[str] = []
    for filename in (
        "vise.ini.schema.json",
        "vise-luau.code-snippets",
        "vise-cpp.code-snippets",
    ):
        src_file = kit_src / filename
        if src_file.is_file():
            dst_file = vscode_dir / filename
            shutil.copy2(src_file, dst_file)
            copied.append(str(dst_file))

    tasks_src = kit_src / "tasks.json"
    if tasks_src.is_file():
        tasks_dst = vscode_dir / "tasks.json"
        if is_standalone_mod:
            tasks_doc = json.loads(tasks_src.read_text(encoding="utf-8"))
            for task in tasks_doc.get("tasks", []):
                if not isinstance(task, dict):
                    continue
                for key in ("command",):
                    val = task.get(key)
                    if isinstance(val, str) and val.startswith("${workspaceFolder}/build/"):
                        task[key] = f"{vise_root_posix}/{val[len('${workspaceFolder}/'):]}"
                for plat in ("windows", "linux", "osx"):
                    plat_cfg = task.get(plat)
                    if isinstance(plat_cfg, dict):
                        cmd_val = plat_cfg.get("command")
                        if isinstance(cmd_val, str) and cmd_val.startswith("${workspaceFolder}/build/"):
                            plat_cfg["command"] = f"{vise_root_posix}/{cmd_val[len('${workspaceFolder}/'):]}"
                args_list = task.get("args")
                if isinstance(args_list, list):
                    rewritten: List[Any] = []
                    for arg in args_list:
                        if arg == "${workspaceFolder}/scripts/vise-manage.py":
                            rewritten.append(f"{vise_root_posix}/scripts/vise-manage.py")
                        elif arg == "${workspaceFolder}/scripts":
                            rewritten.append("${workspaceFolder}")
                        else:
                            rewritten.append(arg)
                    task["args"] = rewritten
            tasks_dst.write_text(json.dumps(tasks_doc, indent=2) + "\n", encoding="utf-8")
        else:
            shutil.copy2(tasks_src, tasks_dst)
        copied.append(str(tasks_dst))

    recommended_settings = kit_src / "settings.recommended.json"
    target_settings = vscode_dir / "settings.json"
    if recommended_settings.is_file() and not target_settings.exists():
        if is_standalone_mod:
            settings_doc = json.loads(recommended_settings.read_text(encoding="utf-8"))
            defs = settings_doc.get("luau-lsp.types.definitionFiles")
            if isinstance(defs, list):
                settings_doc["luau-lsp.types.definitionFiles"] = [
                    f"{vise_root_posix}/sdk/luau/vise.d.luau" if item == "sdk/luau/vise.d.luau" else item
                    for item in defs
                ]
            target_settings.write_text(json.dumps(settings_doc, indent=2) + "\n", encoding="utf-8")
        else:
            shutil.copy2(recommended_settings, target_settings)
        copied.append(str(target_settings))

    return copied


def cmd_new_mod(args: argparse.Namespace) -> int:
    scripts_root = Path(__file__).resolve().parent
    ps1 = scripts_root / "create-vise-mod.ps1"
    sh = scripts_root / "create-vise-mod.sh"

    if os.name == "nt":
        if not ps1.is_file():
            raise CliError(f"Mod scaffolder not found: '{ps1}'")
        shell = shutil.which("pwsh") or shutil.which("powershell")
        if not shell:
            raise CliError("Neither 'pwsh' nor 'powershell' was found on PATH.")
        cmd = [
            shell,
            "-NoProfile",
            "-ExecutionPolicy",
            "Bypass",
            "-File",
            str(ps1),
            "-Name",
            args.name,
            "-Language",
            args.template,
            "-OutDir",
            args.out,
        ]
        if args.author:
            cmd.extend(["-Author", args.author])
        if args.vise_root:
            cmd.extend(["-ViseRoot", args.vise_root])
        if args.force:
            cmd.append("-Force")
    else:
        if not sh.is_file():
            raise CliError(f"Mod scaffolder not found: '{sh}'")
        bash = shutil.which("bash")
        if not bash:
            raise CliError("'bash' was not found on PATH.")
        cmd = [
            bash,
            str(sh),
            "--name",
            args.name,
            "--lang",
            args.template,
            "--out",
            args.out,
        ]
        if args.author:
            cmd.extend(["--author", args.author])
        if args.vise_root:
            cmd.extend(["--vise-root", args.vise_root])
        if args.force:
            cmd.append("--force")

    proc = subprocess.run(cmd, check=False)
    rc = int(proc.returncode)
    if rc == 0 and getattr(args, "with_vscode", False):
        copied = _install_vscode_kit(Path(args.out), args.vise_root)
        print(f"Installed VS Code Modder Kit ({len(copied)} file(s)) into '{Path(args.out) / '.vscode'}'.")
    return rc


# ---------------------------------------------------------------------------
# new Subcommand (1-Command VISE Mod Scaffolder: package | luau | cpp)
# ---------------------------------------------------------------------------


def validate_scaffold_id(raw_name: str) -> str:
    """Validate a VISE mod/package ID against mod_package.hpp & slug rules."""
    if not isinstance(raw_name, str) or not raw_name:
        raise CliError("Invalid mod name: name must not be empty.")
    if raw_name != raw_name.strip():
        raise CliError(f"Invalid mod name '{raw_name}': leading or trailing whitespace is not allowed.")
    if "\x00" in raw_name or any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in raw_name):
        raise CliError(f"Invalid mod name '{raw_name}': control characters are not allowed.")
    if "/" in raw_name or "\\" in raw_name or ":" in raw_name or ".." in raw_name:
        raise CliError(
            f"Invalid mod name '{raw_name}': path separators, drive letters, and traversal segments are not allowed."
        )
    if len(raw_name.encode("utf-8")) > MOD_PACKAGE_MAX_ID_BYTES:
        raise CliError(
            f"Invalid mod name '{raw_name}': exceeds maximum length of {MOD_PACKAGE_MAX_ID_BYTES} bytes."
        )
    if not MOD_PACKAGE_ID_RE.fullmatch(raw_name):
        raise CliError(
            f"Invalid mod name '{raw_name}': must be a lowercase slug matching "
            "'[a-z0-9][a-z0-9_-]*' (start with a-z or 0-9, only lowercase letters, digits, '_' and '-')."
        )
    if raw_name in MOD_PACKAGE_RESERVED_IDS:
        raise CliError(f"Invalid mod name '{raw_name}': reserved VISE loader directory name.")
    if raw_name in WINDOWS_RESERVED_NAMES:
        raise CliError(f"Invalid mod name '{raw_name}': Windows reserved device name.")
    return raw_name


def _sanitize_scaffold_text(raw: Optional[str], fallback: str, field_label: str) -> str:
    if raw is None:
        return fallback
    cleaned = raw.strip()
    if not cleaned:
        return fallback
    if "\x00" in cleaned or any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in cleaned):
        raise CliError(f"Invalid {field_label}: control characters are not allowed.")
    return cleaned


def _default_title_from_id(mod_id: str) -> str:
    parts = [part for part in re.split(r"[_-]+", mod_id) if part]
    return " ".join(part.capitalize() for part in parts) or mod_id


def _escape_luau_string(text: str) -> str:
    return text.replace("\\", "\\\\").replace('"', '\\"')


def _escape_cpp_string(text: str) -> str:
    return text.replace("\\", "\\\\").replace('"', '\\"')


def _scaffold_luau_entry(mod_id: str, title: str, author: str, *, is_package: bool) -> str:
    safe_title = _escape_luau_string(title)
    safe_author = _escape_luau_string(author)
    header_kind = f"packages/{mod_id}/scripts/main.luau" if is_package else f"{mod_id}.luau"
    mod_identity_block = (
        "local mod_id = if vise.mod ~= nil then vise.mod.id else \"" + mod_id + "\"\n"
        if is_package
        else f'local mod_id = "{mod_id}"\n'
    )
    return (
        f"--!strict\n"
        f"-- {title} ({header_kind})\n"
        f"-- Author: {author}\n"
        f"--\n"
        f"-- Hot-reload safe VISE Luau mod template using vise.hot, vise.storage,\n"
        f"-- vise.events, vise.on_tick, and vise.on_unload.\n"
        f"\n"
        f'local MOD_TITLE = "{safe_title}"\n'
        f'local MOD_AUTHOR = "{safe_author}"\n'
        f"{mod_identity_block}"
        f"\n"
        f"type ModState = {{\n"
        f"    ticks: number,\n"
        f"    elapsed_seconds: number,\n"
        f"    pings: number,\n"
        f"}}\n"
        f"\n"
        f"local restored = vise.hot.take()\n"
        f"local saved_pings = vise.storage.get(\"pings\")\n"
        f"local state: ModState = if type(restored) == \"table\"\n"
        f"    then {{\n"
        f"        ticks = if type(restored.ticks) == \"number\" then restored.ticks else 0,\n"
        f"        elapsed_seconds = if type(restored.elapsed_seconds) == \"number\" then restored.elapsed_seconds else 0.0,\n"
        f"        pings = if type(restored.pings) == \"number\" then restored.pings else 0,\n"
        f"    }}\n"
        f"    else {{\n"
        f"        ticks = 0,\n"
        f"        elapsed_seconds = 0.0,\n"
        f"        pings = if type(saved_pings) == \"number\" then saved_pings else 0,\n"
        f"    }}\n"
        f"\n"
        f"vise.hot.keep(function()\n"
        f"    return state\n"
        f"end)\n"
        f"\n"
        f"vise.events.on(mod_id .. \":ping\", function(payload)\n"
        f"    state.pings += 1\n"
        f"    vise.storage.set(\"pings\", state.pings)\n"
        f"    vise.log(\"[\" .. mod_id .. \"] ping #\" .. tostring(state.pings))\n"
        f"    vise.events.emit(mod_id .. \":pong\", {{\n"
        f"        id = mod_id,\n"
        f"        pings = state.pings,\n"
        f"        payload = payload,\n"
        f"    }})\n"
        f"end)\n"
        f"\n"
        f"vise.on_tick(function(dt: number)\n"
        f"    if dt > 0 then\n"
        f"        state.ticks += 1\n"
        f"        state.elapsed_seconds += dt\n"
        f"    end\n"
        f"end)\n"
        f"\n"
        f"vise.on_unload(function(reason)\n"
        f"    vise.storage.set(\"pings\", state.pings)\n"
        f"    vise.log(\"[\" .. mod_id .. \"] unloaded (\" .. tostring(reason) .. \")\")\n"
        f"end)\n"
        f"\n"
        f"vise.log(\"[\" .. mod_id .. \"] \" .. MOD_TITLE .. \" by \" .. MOD_AUTHOR .. \" ready\")\n"
    )


def _scaffold_luau_test(mod_id: str) -> str:
    return (
        f"--!strict\n"
        f"-- Offline tests for {mod_id} (run with `vise-manage test .`).\n"
        f"\n"
        f'local T = require("vise_test")\n'
        f"\n"
        f'T.test("logs ready message on load", function()\n'
        f'    T.truthy(T.logged("[{mod_id}]"))\n'
        f"end)\n"
        f"\n"
        f'T.test("responds to ping event and persists count in storage", function()\n'
        f"    T.clear_events()\n"
        f'    vise.events.emit("{mod_id}:ping", {{ source = "test" }})\n'
        f'    local pongs = T.events("{mod_id}:pong")\n'
        f"    T.equal(#pongs, 1)\n"
        f"    T.equal(pongs[1].payload.pings, 1)\n"
        f"\n"
        f'    local stored, exists = T.storage_read("{mod_id}")\n'
        f"    T.truthy(exists)\n"
        f"    T.equal(stored.pings, 1)\n"
        f"end)\n"
        f"\n"
        f'T.test("ticks cleanly without script errors", function()\n'
        f"    T.wait(250)\n"
        f'    T.truthy(T.logged("ready"))\n'
        f"end)\n"
    )


def _scaffold_vscode_settings() -> str:
    settings_doc = {
        "files.associations": {
            "*.luau": "luau",
        },
        "luau-lsp.platform.type": "standard",
        "luau-lsp.types.definitionFiles": [
            "sdk/luau/vise.d.luau",
        ],
        "luau-lsp.types.disabledGlobals": [
            "os",
            "coroutine",
            "utf8",
            "debug",
            "print",
        ],
        "luau-lsp.diagnostics.workspace": True,
        "luau-lsp.diagnostics.strictDatamodelTypes": True,
        "luau-lsp.diagnostics.includeDependents": True,
        "luau-lsp.completion.enabled": True,
        "luau-lsp.completion.autocompleteEnd": True,
        "luau-lsp.completion.suggestImports": False,
        "luau-lsp.hover.enabled": True,
        "luau-lsp.hover.showTableKinds": True,
        "luau-lsp.hover.strictDatamodelTypes": True,
        "luau-lsp.inlayHints.functionReturnTypes": True,
        "luau-lsp.inlayHints.parameterNames": "literals",
    }
    return json.dumps(settings_doc, indent=2) + "\n"


def _scaffold_github_mod_tests_workflow() -> str:
    return (
        "name: Mod tests\n"
        "\n"
        "on:\n"
        "  push:\n"
        "  pull_request:\n"
        "\n"
        "permissions:\n"
        "  contents: read\n"
        "\n"
        "jobs:\n"
        "  test:\n"
        "    runs-on: ubuntu-latest\n"
        "    timeout-minutes: 20\n"
        "    steps:\n"
        "      - uses: actions/checkout@v4\n"
        "        with:\n"
        "          persist-credentials: false\n"
        "      - uses: letilav0/VISE/.github/actions/mod-test@main\n"
        "        with:\n"
        "          path: .\n"
    )


def _scaffold_cpp_cmakelists(mod_id: str) -> str:
    return (
        "cmake_minimum_required(VERSION 3.24)\n"
        f"project({mod_id} LANGUAGES CXX)\n"
        "\n"
        "find_package(VISE CONFIG REQUIRED)\n"
        "\n"
        f"add_library({mod_id} MODULE src/plugin.cpp)\n"
        f"target_link_libraries({mod_id} PRIVATE vise::sdk_cpp)\n"
        f"target_compile_features({mod_id} PRIVATE cxx_std_20)\n"
        "\n"
        "if(WIN32)\n"
        f"    set_target_properties({mod_id} PROPERTIES PREFIX \"\" SUFFIX \".asi\")\n"
        "else()\n"
        f"    set_target_properties({mod_id} PROPERTIES PREFIX \"lib\" SUFFIX \".so\")\n"
        "endif()\n"
    )


def _scaffold_cpp_plugin(mod_id: str, title: str, author: str) -> str:
    safe_id = _escape_cpp_string(mod_id)
    safe_title = _escape_cpp_string(title)
    safe_author = _escape_cpp_string(author)
    return (
        "#include <vise.hpp>\n"
        "#include <vise_builtins.hpp>\n"
        "\n"
        "#include <cstdint>\n"
        "\n"
        "namespace {\n"
        "\n"
        "vise::Host g_host(nullptr);\n"
        "vise_handle_t g_tick{};\n"
        "std::uint64_t g_ticks = 0;\n"
        "bool g_greeted = false;\n"
        "\n"
        "void VISE_CALL on_tick(void*, double dt_seconds)\n"
        "{\n"
        "    if (dt_seconds <= 0.0)\n"
        "        return;\n"
        "\n"
        "    ++g_ticks;\n"
        "    if (!g_greeted) {\n"
        "        g_greeted = true;\n"
        f"        g_host.log(VISE_LOG_INFO, \"[{safe_id}] first tick\");\n"
        "        if (g_host.has_natives()) {\n"
        f"            (void)vise::subtitle::show(g_host, \"{safe_title} loaded\", 2500);\n"
        "        }\n"
        "    }\n"
        "}\n"
        "\n"
        "} // namespace\n"
        "\n"
        "VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)\n"
        "{\n"
        "    const vise::Host api(host);\n"
        "    if (const auto st = api.check(); st != VISE_OK)\n"
        "        return st;\n"
        "    if (g_host)\n"
        "        return VISE_ERR_ALREADY_REGISTERED;\n"
        "    if (!host->unregister_tick || !api.has_capability(\"script_tick\"))\n"
        "        return VISE_ERR_NOT_SUPPORTED;\n"
        f"    if (const auto st = vise::fill_info(info, \"{safe_id}\", \"0.1.0\", \"{safe_author}\"); st != VISE_OK)\n"
        "        return st;\n"
        "    if (const auto st = api.register_tick(on_tick, nullptr, &g_tick); st != VISE_OK)\n"
        "        return st;\n"
        "\n"
        "    g_host = api;\n"
        "    g_ticks = 0;\n"
        "    g_greeted = false;\n"
        f"    g_host.log(VISE_LOG_INFO, \"[{safe_id}] {safe_title} initialized\");\n"
        "    return VISE_OK;\n"
        "}\n"
        "\n"
        "VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)\n"
        "{\n"
        "    if (g_host.get() != host)\n"
        "        return;\n"
        "    (void)g_host.unregister_tick(g_tick);\n"
        f"    g_host.log(VISE_LOG_INFO, \"[{safe_id}] shutdown\");\n"
        "    g_host = vise::Host(nullptr);\n"
        "}\n"
    )


def _scaffold_readme(mod_id: str, title: str, author: str, mod_type: str) -> str:
    if mod_type == "package":
        return (
            f"# {title}\n"
            f"\n"
            f"VISE one-folder mod package (`{mod_id}`) by {author}.\n"
            f"\n"
            f"## Layout\n"
            f"\n"
            f"- `vise.mod.json` — package manifest (`vise.mod.v1`)\n"
            f"- `scripts/main.luau` — hot-reload safe Luau entry script\n"
            f"- `tests/mod.test.luau` — offline tests using `lib/vise_test`\n"
            f"- `.vscode/settings.json` — Luau-LSP configuration\n"
            f"- `.github/workflows/mod-tests.yml` — CI test workflow\n"
            f"\n"
            f"## Install\n"
            f"\n"
            f"Copy this folder to `<runner>/packages/{mod_id}/`.\n"
            f"\n"
            f"## Validate & Test Offline\n"
            f"\n"
            f"```bash\n"
            f"python3 path/to/VISE/scripts/vise-manage.py validate scripts/main.luau --strict\n"
            f"python3 path/to/VISE/scripts/vise-manage.py test .\n"
            f"```\n"
        )
    if mod_type == "luau":
        return (
            f"# {title}\n"
            f"\n"
            f"Standalone VISE Luau script (`{mod_id}.luau`) by {author}.\n"
            f"\n"
            f"## Install\n"
            f"\n"
            f"Copy `{mod_id}.luau` into `<runner>/scripts/`.\n"
            f"\n"
            f"## Validate & Test Offline\n"
            f"\n"
            f"```bash\n"
            f"python3 path/to/VISE/scripts/vise-manage.py validate {mod_id}.luau --strict\n"
            f"python3 path/to/VISE/scripts/vise-manage.py test .\n"
            f"```\n"
        )
    return (
        f"# {title}\n"
        f"\n"
        f"Native C++20 VISE plugin (`{mod_id}`) by {author}.\n"
        f"\n"
        f"## Build & Offline Smoke Test\n"
        f"\n"
        f"```powershell\n"
        f'cmake -S . -B build -A x64 "-DCMAKE_PREFIX_PATH=<path-to-VISE-SDK>"\n'
        f"cmake --build build --config Release\n"
        f"& '<path-to-VISE-SDK>\\bin\\vise-sdk-host.exe' .\\build\\Release\\{mod_id}.asi\n"
        f"```\n"
        f"\n"
        f"## Install\n"
        f"\n"
        f"Copy `build/Release/{mod_id}.asi` into `<runner>/plugins/`.\n"
    )


def _build_scaffold_files(
    mod_id: str,
    title: str,
    author: str,
    mod_type: str,
) -> Dict[str, str]:
    if mod_type == "package":
        manifest = {
            "schema": MOD_PACKAGE_SCHEMA,
            "id": mod_id,
            "name": title,
            "version": "0.1.0",
            "author": author,
            "entry": "scripts/main.luau",
            "plugins": [],
            "load_order": 0,
        }
        return {
            "vise.mod.json": json.dumps(manifest, indent=2) + "\n",
            "scripts/main.luau": _scaffold_luau_entry(mod_id, title, author, is_package=True),
            "tests/mod.test.luau": _scaffold_luau_test(mod_id),
            ".vscode/settings.json": _scaffold_vscode_settings(),
            ".github/workflows/mod-tests.yml": _scaffold_github_mod_tests_workflow(),
            "README.md": _scaffold_readme(mod_id, title, author, "package"),
        }
    if mod_type == "luau":
        return {
            f"{mod_id}.luau": _scaffold_luau_entry(mod_id, title, author, is_package=False),
            f"tests/{mod_id}.test.luau": _scaffold_luau_test(mod_id),
            "README.md": _scaffold_readme(mod_id, title, author, "luau"),
        }
    if mod_type == "cpp":
        return {
            "CMakeLists.txt": _scaffold_cpp_cmakelists(mod_id),
            "src/plugin.cpp": _scaffold_cpp_plugin(mod_id, title, author),
            "README.md": _scaffold_readme(mod_id, title, author, "cpp"),
        }
    raise CliError(f"Unsupported scaffold type '{mod_type}'.")


def cmd_new(args: argparse.Namespace) -> int:
    mod_id = validate_scaffold_id(args.name)
    mod_type = str(args.type)
    author = _sanitize_scaffold_text(args.author, "Author", "author")
    title = _sanitize_scaffold_text(args.title, _default_title_from_id(mod_id), "title")

    out_dir = Path(args.out) if args.out else Path.cwd() / mod_id
    if out_dir.is_symlink():
        raise CliError(f"Refusing to write into symlinked output path: '{out_dir}'.")
    if out_dir.exists():
        if not out_dir.is_dir():
            raise CliError(f"Output path exists and is not a directory: '{out_dir}'.")
        if any(out_dir.iterdir()) and not args.force:
            raise CliError(
                f"Output directory '{out_dir}' is not empty. Re-run with --force to overwrite."
            )
    else:
        out_dir.mkdir(parents=True, exist_ok=True)

    files_map = _build_scaffold_files(mod_id, title, author, mod_type)
    written_rel: List[str] = []
    for rel_path in sorted(files_map):
        dest = ensure_safe_write_target(out_dir, out_dir / rel_path)
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_text(files_map[rel_path], encoding="utf-8", newline="\n")
        written_rel.append(rel_path)

    payload: Dict[str, Any] = {
        "schema": NEW_SCAFFOLD_SCHEMA,
        "id": mod_id,
        "title": title,
        "author": author,
        "type": mod_type,
        "out_dir": str(out_dir.resolve()),
        "files": written_rel,
    }
    if args.json:
        print(json.dumps(payload, indent=2))
    else:
        print(f"Created VISE {mod_type} mod '{mod_id}' ({title}) in {out_dir.resolve()}:")
        for rel_path in written_rel:
            print(f"  {rel_path}")
    return 0


# ---------------------------------------------------------------------------
# mods Subcommand (Layer 1 Loose Overrides & Layer 2 Streaming Assets)
# ---------------------------------------------------------------------------


def _format_size_human(size_bytes: int) -> str:
    if size_bytes < 1024:
        return f"{size_bytes} B"
    if size_bytes < 1024 * 1024:
        return f"{size_bytes / 1024.0:.1f} KiB"
    return f"{size_bytes / (1024.0 * 1024.0):.2f} MiB"


def cmd_mods(args: argparse.Namespace) -> int:
    raw_target = _extract_runner_dir_arg(args)
    target_dir, requested_dir, redirected, _ = resolve_runner_dir(raw_target)
    mods_info = _scan_mods(target_dir)

    payload: Dict[str, Any] = {
        "schema": "vise.mods.v1",
        "target": str(target_dir),
        "requested_target": str(requested_dir),
        "redirected": redirected,
        "mods_dir": mods_info["mods_dir"],
        "stream_dir": mods_info["stream_dir"],
        "exists": mods_info["exists"],
        "summary": {
            "layer1_count": mods_info["layer1_count"],
            "layer1_mounts": mods_info["layer1_mounts"],
            "layer1_bytes": mods_info["layer1_bytes"],
            "layer1_long_paths": mods_info["layer1_long_paths"],
            "layer2_count": mods_info["layer2_count"],
            "layer2_bytes": mods_info["layer2_bytes"],
            "layer2_rsc8_valid": mods_info["layer2_rsc8_valid"],
            "layer2_non_rsc8": mods_info["layer2_non_rsc8"],
            "layer2_long_paths": mods_info["layer2_long_paths"],
            "skipped_stream_ignored": mods_info["skipped_stream_ignored"],
            "total_files": mods_info["total_files"],
            "total_bytes": mods_info["total_bytes"],
        },
        "layer1": mods_info["layer1"],
        "layer2": mods_info["layer2"],
    }

    if args.json:
        print(json.dumps(payload, indent=2))
    else:
        print(f"VISE Mods Inventory - {target_dir}")
        if redirected:
            print(f"  (Auto-redirected from {requested_dir})")
        if not mods_info["exists"]:
            print("  mods/ directory not found (0 Layer 1 overrides, 0 Layer 2 stream assets).")
            return 0

        print()
        print(
            f"Layer 1 Loose Overrides ({mods_info['layer1_count']} file(s), "
            f"{_format_size_human(mods_info['layer1_bytes'])}):"
        )
        if not mods_info["layer1"]:
            print("  (none)")
        for item in mods_info["layer1"]:
            flags: List[str] = []
            if item["path_too_long"]:
                flags.append(f"PATH>{VFS_MAX_LOCAL_PATH_BYTES}B ({item['path_bytes']}B)")
            if item["is_symlink"]:
                flags.append("SYMLINK")
            flag_str = f" [{' | '.join(flags)}]" if flags else ""
            print(
                f"  {item['vfs_path']}  ({item['rel_path']}, {_format_size_human(item['size_bytes'])}){flag_str}"
            )

        print()
        print(
            f"Layer 2 Streaming Assets - mods/stream/ ({mods_info['layer2_count']} file(s), "
            f"{mods_info['layer2_rsc8_valid']} RSC8 valid, {mods_info['layer2_non_rsc8']} non-RSC8, "
            f"{_format_size_human(mods_info['layer2_bytes'])}):"
        )
        if not mods_info["layer2"]:
            print("  (none)")
        for item in mods_info["layer2"]:
            rsc_tag = "RSC8" if item["is_rsc8"] else f"NON-RSC8:{item['magic_hex'] or 'SHORT'}"
            flags = [rsc_tag]
            if item["path_too_long"]:
                flags.append(f"PATH>{VFS_MAX_LOCAL_PATH_BYTES}B ({item['path_bytes']}B)")
            if item["is_symlink"]:
                flags.append("SYMLINK")
            print(
                f"  {item['rel_path']}  ({_format_size_human(item['size_bytes'])}, {', '.join(flags)})"
            )

    return 0


# ---------------------------------------------------------------------------
# toggle Subcommand (xinput1_4.dll <-> xinput1_4.dll.off)
# ---------------------------------------------------------------------------


def cmd_toggle(args: argparse.Namespace) -> int:
    raw_target = _extract_runner_dir_arg(args)
    target_dir, requested_dir, redirected, _ = resolve_runner_dir(raw_target)

    active_path = target_dir / "xinput1_4.dll"
    off_path = target_dir / "xinput1_4.dll.off"
    core_path = target_dir / "vise_core.dll"

    has_active = active_path.is_file()
    has_off = off_path.is_file()
    has_core = core_path.is_file()

    def _current_state() -> str:
        if has_active and has_off:
            return "conflict"
        if has_active:
            return "on" if has_core else "non_vise"
        if has_off:
            return "off"
        return "missing"

    if args.status:
        state = _current_state()
        payload: Dict[str, Any] = {
            "schema": "vise.toggle.v1",
            "action": "status",
            "target": str(target_dir),
            "requested_target": str(requested_dir),
            "redirected": redirected,
            "state": state,
            "changed": False,
            "active_proxy_exists": has_active,
            "disabled_proxy_exists": has_off,
            "vise_core_exists": has_core,
        }
        if args.json:
            print(json.dumps(payload, indent=2))
        else:
            labels = {
                "on": "ON (xinput1_4.dll active)",
                "off": "OFF (xinput1_4.dll.off disabled)",
                "non_vise": "NON-VISE (xinput1_4.dll present without vise_core.dll)",
                "conflict": "CONFLICT (both xinput1_4.dll and xinput1_4.dll.off exist)",
                "missing": "MISSING (no xinput1_4.dll or xinput1_4.dll.off found)",
            }
            print(f"VISE Proxy Status ({target_dir}): {labels[state]}")
        return 0

    if args.off or args.on:
        for proxy_candidate in (active_path, off_path, core_path):
            if proxy_candidate.is_symlink():
                raise CliError(
                    f"Refusing to toggle symlinked proxy or core file: '{proxy_candidate}'."
                )

    if args.off:
        if not has_core:
            raise CliError(
                "Refusing to toggle xinput1_4.dll because vise_core.dll is absent "
                "(xinput1_4.dll may belong to another tool or runner)."
            )
        if has_active and has_off:
            raise CliError(
                "Both xinput1_4.dll and xinput1_4.dll.off exist; resolve the conflict manually before toggling off."
            )
        if has_off and not has_active:
            payload = {
                "schema": "vise.toggle.v1",
                "action": "off",
                "target": str(target_dir),
                "requested_target": str(requested_dir),
                "redirected": redirected,
                "state": "off",
                "changed": False,
                "active_proxy_exists": False,
                "disabled_proxy_exists": True,
                "vise_core_exists": True,
            }
            if args.json:
                print(json.dumps(payload, indent=2))
            else:
                print(f"VISE is already OFF ({off_path}).")
            return 0
        if not has_active:
            raise CliError(f"No xinput1_4.dll found in '{target_dir}' to disable.")

        active_path.rename(off_path)
        payload = {
            "schema": "vise.toggle.v1",
            "action": "off",
            "target": str(target_dir),
            "requested_target": str(requested_dir),
            "redirected": redirected,
            "state": "off",
            "changed": True,
            "from": str(active_path),
            "to": str(off_path),
            "active_proxy_exists": False,
            "disabled_proxy_exists": True,
            "vise_core_exists": True,
        }
        if args.json:
            print(json.dumps(payload, indent=2))
        else:
            print(f"VISE toggled OFF: {active_path.name} -> {off_path.name} ({target_dir})")
        return 0

    if args.on:
        if not has_core:
            raise CliError(
                "Refusing to enable VISE proxy because vise_core.dll is absent "
                "(will not clobber or activate without a VISE installation)."
            )
        if has_active and has_off:
            raise CliError(
                "Refusing to clobber existing xinput1_4.dll while xinput1_4.dll.off is also present; "
                "back up or remove xinput1_4.dll first."
            )
        if has_active and not has_off:
            payload = {
                "schema": "vise.toggle.v1",
                "action": "on",
                "target": str(target_dir),
                "requested_target": str(requested_dir),
                "redirected": redirected,
                "state": "on",
                "changed": False,
                "active_proxy_exists": True,
                "disabled_proxy_exists": False,
                "vise_core_exists": True,
            }
            if args.json:
                print(json.dumps(payload, indent=2))
            else:
                print(f"VISE is already ON ({active_path}).")
            return 0
        if not has_off:
            raise CliError(f"No xinput1_4.dll.off found in '{target_dir}' to enable.")

        off_path.rename(active_path)
        payload = {
            "schema": "vise.toggle.v1",
            "action": "on",
            "target": str(target_dir),
            "requested_target": str(requested_dir),
            "redirected": redirected,
            "state": "on",
            "changed": True,
            "from": str(off_path),
            "to": str(active_path),
            "active_proxy_exists": True,
            "disabled_proxy_exists": False,
            "vise_core_exists": True,
        }
        if args.json:
            print(json.dumps(payload, indent=2))
        else:
            print(f"VISE toggled ON: {off_path.name} -> {active_path.name} ({target_dir})")
        return 0

    raise CliError("Specify one of --on, --off, or --status.")


# ---------------------------------------------------------------------------
# mnk Subcommand (plugins/vise-mnk.ini reader & writer)
# ---------------------------------------------------------------------------


def _inspect_plugin_user_configs(plugins_dir: Path) -> Dict[str, Any]:
    """Validate optional plugins/vise-mnk.ini and plugins/vise-menu-settings.json if present."""
    mnk_path = plugins_dir / "vise-mnk.ini"
    mnk_info: Dict[str, Any] = {
        "path": str(mnk_path),
        "exists": mnk_path.is_file(),
        "ok": True,
        "values": dict(MNK_DEFAULTS),
        "errors": [],
        "warnings": [],
        "clamped": [],
    }
    if mnk_path.is_file():
        try:
            raw_text = mnk_path.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError) as exc:
            mnk_info["ok"] = False
            mnk_info["errors"].append(f"could not read UTF-8 text: {exc}")
        else:
            if raw_text.startswith("\ufeff"):
                raw_text = raw_text[1:]
            cfg = dict(MNK_DEFAULTS)
            bool_keys = {
                "enabled": "enabled",
                "mouse_look_on_start": "mouse_look_on_start",
                "invert_y": "invert_y",
                "mouse_wheel_enabled": "mouse_wheel_enabled",
                "wheel_dpad": "mouse_wheel_enabled",
            }
            float_keys = {
                "sensitivity": "sensitivity",
                "aim_sens_mult": "aim_sens_mult",
                "aim_sensitivity": "aim_sens_mult",
                "deadzone_comp": "deadzone_comp",
                "mouse_smoothing": "mouse_smoothing",
                "walk_scale": "walk_scale",
            }
            for lineno, raw_line in enumerate(raw_text.splitlines(), start=1):
                line = _strip_inline_comment(raw_line)
                if not line:
                    continue
                if line.startswith("[") and line.endswith("]"):
                    continue
                if "=" not in line:
                    mnk_info["warnings"].append(f"line {lineno}: missing '=' separator")
                    continue
                raw_k, raw_v = line.split("=", 1)
                key = raw_k.strip().lower()
                val = raw_v.strip()
                if not key:
                    mnk_info["warnings"].append(f"line {lineno}: empty key")
                    continue
                if key in bool_keys:
                    low_v = val.lower()
                    if low_v in ("1", "true", "yes", "on"):
                        cfg[bool_keys[key]] = True
                    elif low_v in ("0", "false", "no", "off"):
                        cfg[bool_keys[key]] = False
                    else:
                        mnk_info["ok"] = False
                        mnk_info["errors"].append(
                            f"line {lineno}: invalid boolean '{val}' for '{key}'"
                        )
                elif key in float_keys:
                    norm_key = float_keys[key]
                    try:
                        parsed_f = float(val)
                    except ValueError:
                        mnk_info["ok"] = False
                        mnk_info["errors"].append(
                            f"line {lineno}: invalid number '{val}' for '{key}'"
                        )
                        continue
                    if not math.isfinite(parsed_f):
                        mnk_info["ok"] = False
                        mnk_info["errors"].append(
                            f"line {lineno}: non-finite number '{val}' for '{key}'"
                        )
                        continue
                    min_v, max_v = MNK_FLOAT_BOUNDS[norm_key]
                    clamped_f = round(max(min_v, min(max_v, parsed_f)), 2)
                    cfg[norm_key] = clamped_f
                    if parsed_f < min_v or parsed_f > max_v:
                        mnk_info["clamped"].append(
                            {
                                "key": norm_key,
                                "configured": parsed_f,
                                "clamped": clamped_f,
                                "min": min_v,
                                "max": max_v,
                            }
                        )
                else:
                    mnk_info["warnings"].append(f"line {lineno}: unknown key '{key}'")
            mnk_info["values"] = cfg

    menu_path = plugins_dir / "vise-menu-settings.json"
    menu_info: Dict[str, Any] = {
        "path": str(menu_path),
        "exists": menu_path.is_file(),
        "ok": True,
        "error": None,
    }
    if menu_path.is_file():
        try:
            data = json.loads(menu_path.read_text(encoding="utf-8"))
        except (OSError, UnicodeDecodeError, json.JSONDecodeError) as exc:
            menu_info["ok"] = False
            menu_info["error"] = str(exc)
        else:
            if not isinstance(data, dict):
                menu_info["ok"] = False
                menu_info["error"] = "expected top-level JSON object"

    locales_dir = plugins_dir / "locales"
    locales_info: Dict[str, Any] = {
        "path": str(locales_dir),
        "exists": locales_dir.is_dir(),
        "files": [],
        "invalid": [],
    }
    if locales_dir.is_dir():
        try:
            locale_entries = sorted(locales_dir.iterdir(), key=lambda p: p.name.lower())
        except OSError:
            locale_entries = []
        for entry in locale_entries:
            if not entry.is_file() or entry.suffix.lower() != ".json":
                continue
            locales_info["files"].append(entry.name)
            try:
                loc_data = json.loads(entry.read_text(encoding="utf-8"))
            except (OSError, UnicodeDecodeError, json.JSONDecodeError) as exc:
                locales_info["invalid"].append(
                    {"name": entry.name, "path": str(entry), "error": str(exc)}
                )
            else:
                if not isinstance(loc_data, dict):
                    locales_info["invalid"].append(
                        {
                            "name": entry.name,
                            "path": str(entry),
                            "error": "expected top-level JSON object",
                        }
                    )

    return {
        "vise_mnk_ini": mnk_info,
        "vise_menu_settings_json": menu_info,
        "locales": locales_info,
    }


def _parse_mnk_bool(raw: str, *, flag_name: Optional[str] = None, fallback: Optional[bool] = None) -> bool:
    low = raw.strip().lower()
    if low in ("1", "true", "yes", "on"):
        return True
    if low in ("0", "false", "no", "off"):
        return False
    if fallback is not None:
        return fallback
    label = f" for {flag_name}" if flag_name else ""
    raise CliError(f"Invalid boolean value '{raw}'{label}: expected true or false.")


def _clamp_mnk_float(key: str, val: float) -> Tuple[float, bool]:
    min_v, max_v = MNK_FLOAT_BOUNDS[key]
    if not math.isfinite(val):
        raise CliError(f"Invalid non-finite float value for '{key}'.")
    clamped = max(min_v, min(max_v, val))
    return round(clamped, 2), (clamped != val)


def _parse_mnk_ini_text(text: str) -> Dict[str, Any]:
    """Parse plugins/vise-mnk.ini matching plugins/vise-mnk/src/mnk_config.hpp."""
    if text.startswith("\ufeff"):
        text = text[1:]
    cfg = dict(MNK_DEFAULTS)
    for raw_line in text.splitlines():
        line = _strip_inline_comment(raw_line)
        if not line or line.startswith("[") or "=" not in line:
            continue
        raw_k, raw_v = line.split("=", 1)
        key = raw_k.strip().lower()
        val = raw_v.strip()
        if not key or not val:
            continue

        if key == "enabled":
            cfg["enabled"] = _parse_mnk_bool(val, fallback=cfg["enabled"])
        elif key == "mouse_look_on_start":
            cfg["mouse_look_on_start"] = _parse_mnk_bool(val, fallback=cfg["mouse_look_on_start"])
        elif key == "invert_y":
            cfg["invert_y"] = _parse_mnk_bool(val, fallback=cfg["invert_y"])
        elif key in ("mouse_wheel_enabled", "wheel_dpad"):
            cfg["mouse_wheel_enabled"] = _parse_mnk_bool(val, fallback=cfg["mouse_wheel_enabled"])
        elif key in ("sensitivity", "aim_sens_mult", "aim_sensitivity", "deadzone_comp", "mouse_smoothing", "walk_scale"):
            norm_key = "aim_sens_mult" if key == "aim_sensitivity" else key
            try:
                parsed_f = float(val)
            except ValueError:
                continue
            if math.isfinite(parsed_f):
                min_v, max_v = MNK_FLOAT_BOUNDS[norm_key]
                cfg[norm_key] = round(max(min_v, min(max_v, parsed_f)), 2)
    return cfg


def _serialize_mnk_ini(cfg: Dict[str, Any]) -> str:
    """Serialize plugins/vise-mnk.ini matching plugins/vise-mnk/src/mnk_config.hpp."""
    clamped_cfg = dict(cfg)
    for key, (min_v, max_v) in MNK_FLOAT_BOUNDS.items():
        val = float(clamped_cfg.get(key, MNK_DEFAULTS[key]))
        if not math.isfinite(val):
            val = float(MNK_DEFAULTS[key])
        clamped_cfg[key] = max(min_v, min(max_v, val))

    lines = [
        "# VISE Universal PC Mouse & Keyboard Plugin (vise-mnk.asi)",
        "[vise-mnk]",
        f"enabled = {'1' if clamped_cfg['enabled'] else '0'}",
        f"mouse_look_on_start = {'1' if clamped_cfg['mouse_look_on_start'] else '0'}",
        f"sensitivity = {clamped_cfg['sensitivity']:.2f}",
        f"aim_sens_mult = {clamped_cfg['aim_sens_mult']:.2f}",
        f"deadzone_comp = {clamped_cfg['deadzone_comp']:.2f}",
        f"mouse_smoothing = {clamped_cfg['mouse_smoothing']:.2f}",
        f"invert_y = {'1' if clamped_cfg['invert_y'] else '0'}",
        f"walk_scale = {clamped_cfg['walk_scale']:.2f}",
        f"mouse_wheel_enabled = {'1' if clamped_cfg['mouse_wheel_enabled'] else '0'}",
    ]
    return "\n".join(lines) + "\n"


MENU_TOGGLE_KEYS = {"insert": 45, "f4": 115, "f5": 116, "f8": 119, "f9": 120, "home": 36}


def cmd_menu_key(args: argparse.Namespace) -> int:
    target_dir, _, _, _ = resolve_runner_dir(_extract_runner_dir_arg(args))
    plugins_dir, _ = _resolve_managed_dirs(target_dir, "plugins_dir", "plugins")
    path = ensure_safe_write_target(plugins_dir, plugins_dir / "vise-menu-settings.json")
    settings: Dict[str, Any] = {"version": 1, "ui": {}}
    if path.exists():
        try:
            settings = json.loads(path.read_text(encoding="utf-8-sig"))
        except (ValueError, UnicodeError) as exc:
            raise CliError(f"Invalid menu settings '{path}': {exc}") from exc
        if not isinstance(settings, dict) or ("ui" in settings and not isinstance(settings["ui"], dict)):
            raise CliError(f"Invalid menu settings object in '{path}'.")
    # Legacy settings store UI fields at the root; preserve their layout.
    ui = settings.get("ui", settings)
    ui["toggle_vk"] = MENU_TOGGLE_KEYS[args.key]
    path.parent.mkdir(parents=True, exist_ok=True)
    _atomic_write(path, (json.dumps(settings, indent=2, ensure_ascii=False) + "\n").encode("utf-8"))
    if args.json:
        print(json.dumps({"path": str(path), "toggle_vk": ui["toggle_vk"]}))
    else:
        print(f"VISE Menu toggle set to {args.key.upper()} in '{path}'. Launch the game to use it.")
        if args.key == "f4":
            print("F4 also keeps Insert active; choose Home, F5, F8 or F9 to avoid Insert.")
    return 0


def cmd_mnk(args: argparse.Namespace) -> int:
    raw_target = _extract_runner_dir_arg(args)
    target_dir, requested_dir, redirected, _ = resolve_runner_dir(raw_target)
    plugins_dir, _ = _resolve_managed_dirs(target_dir, "plugins_dir", "plugins")
    ini_path = ensure_safe_write_target(plugins_dir, plugins_dir / "vise-mnk.ini")

    file_exists = ini_path.is_file()
    if file_exists:
        cfg = _parse_mnk_ini_text(ini_path.read_text(encoding="utf-8", errors="replace"))
    else:
        cfg = dict(MNK_DEFAULTS)

    clamped_notes: List[Dict[str, Any]] = []
    updated = False

    if args.enable:
        cfg["enabled"] = True
        updated = True
    elif args.disable:
        cfg["enabled"] = False
        updated = True

    float_flag_map = (
        ("sens", "sensitivity"),
        ("aim_sens", "aim_sens_mult"),
        ("deadzone", "deadzone_comp"),
        ("smoothing", "mouse_smoothing"),
        ("walk_scale", "walk_scale"),
    )
    for attr_name, cfg_key in float_flag_map:
        raw_val = getattr(args, attr_name, None)
        if raw_val is not None:
            clamped_val, was_clamped = _clamp_mnk_float(cfg_key, float(raw_val))
            cfg[cfg_key] = clamped_val
            updated = True
            if was_clamped:
                min_v, max_v = MNK_FLOAT_BOUNDS[cfg_key]
                clamped_notes.append(
                    {
                        "key": cfg_key,
                        "requested": float(raw_val),
                        "clamped": clamped_val,
                        "min": min_v,
                        "max": max_v,
                    }
                )

    if args.invert_y is not None:
        cfg["invert_y"] = _parse_mnk_bool(args.invert_y, flag_name="--invert-y")
        updated = True
    if args.mouse_look_on_start is not None:
        cfg["mouse_look_on_start"] = _parse_mnk_bool(
            args.mouse_look_on_start, flag_name="--mouse-look-on-start"
        )
        updated = True
    if args.mouse_wheel is not None:
        cfg["mouse_wheel_enabled"] = _parse_mnk_bool(
            args.mouse_wheel, flag_name="--mouse-wheel"
        )
        updated = True

    if updated:
        ini_path.parent.mkdir(parents=True, exist_ok=True)
        ini_path.write_text(_serialize_mnk_ini(cfg), encoding="utf-8")
        file_exists = True

    payload: Dict[str, Any] = {
        "schema": "vise.mnk.v1",
        "target": str(target_dir),
        "requested_target": str(requested_dir),
        "redirected": redirected,
        "config_path": str(ini_path),
        "file_exists": file_exists,
        "updated": updated,
        "config": cfg,
        "clamped": clamped_notes,
        "bounds": {k: {"min": v[0], "max": v[1]} for k, v in MNK_FLOAT_BOUNDS.items()},
    }

    if args.json:
        print(json.dumps(payload, indent=2))
    else:
        status_note = "updated" if updated else ("loaded" if file_exists else "defaults (file not yet created)")
        print(f"VISE Mouse & Keyboard Config ({status_note}) - {ini_path}")
        print(f"  enabled             : {'true' if cfg['enabled'] else 'false'}")
        print(f"  sensitivity         : {cfg['sensitivity']:.2f}  [0.10..5.00]")
        print(f"  aim_sens_mult       : {cfg['aim_sens_mult']:.2f}  [0.15..1.50]")
        print(f"  deadzone_comp       : {cfg['deadzone_comp']:.2f}  [0.00..0.35]")
        print(f"  mouse_smoothing     : {cfg['mouse_smoothing']:.2f}  [0.00..0.80]")
        print(f"  invert_y            : {'true' if cfg['invert_y'] else 'false'}")
        print(f"  walk_scale          : {cfg['walk_scale']:.2f}  [0.20..0.80]")
        print(f"  mouse_look_on_start : {'true' if cfg['mouse_look_on_start'] else 'false'}")
        print(f"  mouse_wheel_enabled : {'true' if cfg['mouse_wheel_enabled'] else 'false'}")
        for note in clamped_notes:
            print(
                f"  [CLAMPED] {note['key']}: requested {note['requested']} -> "
                f"{note['clamped']:.2f} (valid range [{note['min']:.2f}, {note['max']:.2f}])"
            )

    return 0


# ---------------------------------------------------------------------------
# .vmod packages (pack / install / list / verify / remove)
# ---------------------------------------------------------------------------

MAX_VMOD_JSON_BYTES = 1024 * 1024
MAX_VMOD_MANIFEST_BYTES = 2 * 1024 * 1024
MAX_VMOD_ID_LEN = 64
MAX_VMOD_TEXT_LEN = 120
MAX_VMOD_DEPENDS = 32
_VMOD_METADATA_NAME = "vmod.json"
_VMOD_ID_RE = re.compile(r"^[a-z0-9]+(?:-[a-z0-9]+)*$")
_VMOD_VERSION_RE = re.compile(r"^[0-9]{1,8}(?:\.[0-9]{1,8}){1,3}$")
_VMOD_FORBIDDEN_BASENAMES = frozenset({"xinput1_4.dll", "vicehook.dll", "vise_core.dll"})
_VMOD_SOURCE_KEYS = frozenset({
    "schema",
    "id",
    "name",
    "version",
    "author",
    "min_vise_version",
    "depends",
    "files",
})
_VMOD_RECORD_KEYS = frozenset({
    "id",
    "name",
    "version",
    "author",
    "min_vise_version",
    "depends",
    "files",
})
_VMOD_WIN_ILLEGAL = frozenset('?*"<>|')


def _is_reparse_point(path: Path) -> bool:
    """True for a symlink or a Windows junction. Junctions are not symlinks on 3.8."""
    if path.is_symlink():
        return True
    is_junction = getattr(path, "is_junction", None)
    if is_junction is None:
        return False
    try:
        return bool(is_junction())
    except OSError:
        return False


def _reject_reparse(path: Path) -> None:
    if _is_reparse_point(path):
        raise CliError(f"Refusing to follow symlink inside managed directory: '{path}'.")


def _canonical_json(data: Any) -> bytes:
    try:
        text = json.dumps(data, indent=2, sort_keys=True, ensure_ascii=False) + "\n"
        return text.encode("utf-8")
    except (TypeError, ValueError, UnicodeEncodeError) as exc:
        raise CliError(f"Could not encode JSON: {exc}") from exc


def _load_json_object(raw: bytes, label: str, *, max_bytes: int) -> Dict[str, Any]:
    if len(raw) > max_bytes:
        raise CliError(f"{label} exceeds maximum allowed size ({max_bytes} bytes).")
    if raw.startswith(b"\xef\xbb\xbf"):
        raise CliError(f"{label} must be UTF-8 without a BOM.")
    if b"\x00" in raw:
        raise CliError(f"{label} must not contain NUL bytes.")
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise CliError(f"{label} must be UTF-8.") from exc

    def pairs(items: List[Tuple[str, Any]]) -> Dict[str, Any]:
        obj: Dict[str, Any] = {}
        for key, value in items:
            if key in obj:
                raise CliError(f"Duplicate key '{key}' in {label}.")
            obj[key] = value
        return obj

    try:
        data = json.loads(text, object_pairs_hook=pairs)
    except CliError:
        raise
    except json.JSONDecodeError as exc:
        raise CliError(f"{label} is not valid JSON: {exc.msg}.") from exc
    except RecursionError as exc:
        raise CliError(f"{label} is nested too deeply.") from exc
    if not isinstance(data, dict):
        raise CliError(f"{label} root must be a JSON object.")
    return data


def _vmod_payload_block_reason(rel: str) -> Optional[str]:
    """Why rel cannot ship inside a .vmod, or None when it is an allowed payload."""
    if not rel.isascii():
        return "path must be ASCII"
    if any(ch in _VMOD_WIN_ILLEGAL for ch in rel):
        return "path contains characters Windows cannot store"
    parts = rel.split("/")
    if any(part.startswith(".") for part in parts):
        return "hidden path segments are not mod payloads"
    low_base = parts[-1].lower()
    if low_base in _VMOD_FORBIDDEN_BASENAMES:
        return f"foreign core file '{parts[-1]}' is not a mod payload"
    if low_base.endswith(".data") or any(part.lower() == ".data" for part in parts):
        return "'.data' files are not mod payloads"
    if len(rel.encode("utf-8")) > VFS_MAX_LOCAL_PATH_BYTES:
        return f"path exceeds {VFS_MAX_LOCAL_PATH_BYTES} bytes"
    if parts[0] == "scripts" and len(parts) >= 2:
        return None
    if parts[0] == "plugins" and len(parts) == 2:
        return None
    if len(parts) >= 3 and parts[0] == "plugins" and parts[1] == "locales":
        return None
    if len(parts) >= 3 and parts[0] == "mods" and parts[1] == "stream":
        return None
    return "path must stay under scripts/, plugins/, mods/stream/, or plugins/locales/"


def _canonical_archive_rel(raw: str, *, label: str) -> str:
    """Return a canonical forward-slash path or raise CliError. Rejects zip-slip."""
    if not isinstance(raw, str) or not raw or "\x00" in raw:
        raise CliError(f"Unsafe {label} path.")
    slashed = raw.replace("\\", "/")
    norm = normalize_archive_relpath(raw)
    if norm is None:
        raise CliError(
            f"Unsafe {label} path (path traversal, an absolute path, or a name "
            f"Windows cannot store): '{raw}'"
        )
    if norm != slashed:
        raise CliError(f"Unsafe {label} path (non-canonical entry): '{raw}'")
    return norm


def _canonical_vmod_rel(raw: str, *, label: str) -> str:
    rel = _canonical_archive_rel(raw, label=label)
    reason = _vmod_payload_block_reason(rel)
    if reason:
        raise CliError(f"Refusing payload '{rel}': {reason}.")
    return rel


def _reject_nested_payloads(paths: Iterable[str]) -> None:
    ordered = sorted(paths)
    for index, rel in enumerate(ordered):
        prefix = rel + "/"
        for other in ordered[index + 1:]:
            if not other.startswith(prefix):
                break
            raise CliError(f"Payload path '{rel}' conflicts with '{other}'.")


def _parse_vmod_id(value: Any) -> str:
    if (
        not isinstance(value, str)
        or len(value) > MAX_VMOD_ID_LEN
        or _VMOD_ID_RE.fullmatch(value) is None
    ):
        raise CliError(
            "vmod.json 'id' must be 1..64 characters of lowercase letters, digits, "
            "and single hyphens."
        )
    return value


def _parse_vmod_text(value: Any, field: str) -> str:
    if (
        not isinstance(value, str)
        or not value
        or value.strip() != value
        or len(value) > MAX_VMOD_TEXT_LEN
    ):
        raise CliError(
            f"vmod.json '{field}' must be 1..{MAX_VMOD_TEXT_LEN} characters "
            "without surrounding whitespace."
        )
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in value):
        raise CliError(f"vmod.json '{field}' contains a control character.")
    return value


def _parse_vmod_version(value: Any, field: str) -> str:
    if not isinstance(value, str) or _VMOD_VERSION_RE.fullmatch(value) is None:
        raise CliError(f"vmod.json '{field}' must be a dotted numeric version such as 1.2.3.")
    return value


def _parse_vmod_depends(value: Any, mod_id: str) -> List[str]:
    if not isinstance(value, list):
        raise CliError("vmod.json 'depends' must be an array of mod ids.")
    if len(value) > MAX_VMOD_DEPENDS:
        raise CliError(f"vmod.json 'depends' lists more than {MAX_VMOD_DEPENDS} mods.")
    parsed: List[str] = []
    seen: set[str] = set()
    for item in value:
        if (
            not isinstance(item, str)
            or len(item) > MAX_VMOD_ID_LEN
            or _VMOD_ID_RE.fullmatch(item) is None
        ):
            raise CliError("vmod.json 'depends' entries must be mod ids.")
        if item == mod_id:
            raise CliError(f"vmod.json mod '{mod_id}' cannot depend on itself.")
        if item in seen:
            raise CliError(f"vmod.json 'depends' lists '{item}' more than once.")
        seen.add(item)
        parsed.append(item)
    return parsed


def _parse_vmod_files(value: Any, *, label: str) -> Dict[str, str]:
    if not isinstance(value, dict):
        raise CliError(f"{label} 'files' must be an object of path to SHA-256.")
    if not value:
        raise CliError(f"{label} 'files' must list at least one payload.")
    parsed: Dict[str, str] = {}
    seen: Dict[str, str] = {}
    for raw_path, raw_hash in value.items():
        rel = _canonical_vmod_rel(str(raw_path) if isinstance(raw_path, str) else "", label=label)
        key = rel.lower()
        if key in seen:
            raise CliError(f"Case-colliding payload paths '{rel}' and '{seen[key]}'.")
        if not isinstance(raw_hash, str) or re.fullmatch(r"[a-fA-F0-9]{64}", raw_hash) is None:
            raise CliError(f"Invalid SHA-256 for '{rel}' in {label}.")
        seen[key] = rel
        parsed[rel] = raw_hash.lower()
    _reject_nested_payloads(parsed)
    return parsed


def _parse_vmod_document(data: Dict[str, Any], *, label: str, require_files: bool) -> Dict[str, Any]:
    unknown = sorted(set(data) - _VMOD_SOURCE_KEYS)
    if unknown:
        raise CliError(f"{label} has unknown key(s): {', '.join(unknown)}.")
    if data.get("schema") != VMOD_SCHEMA:
        raise CliError(f"{label} schema must be '{VMOD_SCHEMA}' (got {data.get('schema')!r}).")
    mod_id = _parse_vmod_id(data.get("id"))
    files: Optional[Dict[str, str]] = None
    if require_files or "files" in data:
        if "files" not in data:
            raise CliError(f"{label} is missing 'files'.")
        files = _parse_vmod_files(data.get("files"), label=label)
    return {
        "id": mod_id,
        "name": _parse_vmod_text(data.get("name"), "name"),
        "version": _parse_vmod_version(data.get("version"), "version"),
        "author": _parse_vmod_text(data.get("author"), "author"),
        "min_vise_version": _parse_vmod_version(data.get("min_vise_version"), "min_vise_version"),
        "depends": _parse_vmod_depends(data.get("depends", []), mod_id),
        "files": files,
    }


def _version_tuple(text: str) -> Optional[Tuple[int, ...]]:
    if _VMOD_VERSION_RE.fullmatch(text) is None:
        return None
    return tuple(int(part) for part in text.split("."))


def _version_older(have: Tuple[int, ...], need: Tuple[int, ...]) -> bool:
    width = max(len(have), len(need))
    have_padded = have + (0,) * (width - len(have))
    need_padded = need + (0,) * (width - len(need))
    return have_padded < need_padded


def _payload_hashes(payloads: Dict[str, bytes]) -> Dict[str, str]:
    return {rel: sha256_bytes(payloads[rel]) for rel in sorted(payloads)}


def _require_hash_agreement(declared: Dict[str, str], actual: Dict[str, str], label: str) -> None:
    if set(declared) != set(actual):
        extra = sorted(set(declared) - set(actual))
        missing = sorted(set(actual) - set(declared))
        detail: List[str] = []
        if missing:
            detail.append("missing " + ", ".join(missing))
        if extra:
            detail.append("unexpected " + ", ".join(extra))
        raise CliError(f"{label} file list does not match the payload ({'; '.join(detail)}).")
    for rel in sorted(declared):
        if declared[rel] != actual[rel]:
            raise CliError(f"SHA-256 mismatch for '{rel}' in {label}.")


def _iter_mod_source_files(root: Path) -> List[Tuple[str, Path]]:
    """Regular files under root. Refuses symlinks and does not follow them."""
    found: List[Tuple[str, Path]] = []
    for dirpath, dirnames, filenames in os.walk(root, followlinks=False):
        current = Path(dirpath)
        _reject_reparse(current)
        kept: List[str] = []
        for dirname in dirnames:
            child = current / dirname
            if _is_reparse_point(child):
                raise CliError(f"Refusing to follow symlink inside mod source: '{child}'.")
            kept.append(dirname)
        dirnames[:] = kept
        for filename in filenames:
            path = current / filename
            if _is_reparse_point(path):
                raise CliError(f"Refusing to read symlink from mod source: '{path}'.")
            if not path.is_file():
                continue
            rel = path.relative_to(root).as_posix()
            found.append((rel, path))
    found.sort(key=lambda item: item[0])
    return found


def _read_vmod_source(src: Path) -> Tuple[Dict[str, Any], Dict[str, bytes]]:
    if _is_reparse_point(src) or not src.is_dir():
        raise CliError(f"Mod source is not a directory: '{src}'.")
    root = src.resolve()
    metadata_path: Optional[Path] = None
    payloads: Dict[str, bytes] = {}
    seen_lower: Dict[str, str] = {}
    total = 0
    for rel, path in _iter_mod_source_files(root):
        if rel == _VMOD_METADATA_NAME:
            metadata_path = path
            continue
        canonical = _canonical_vmod_rel(rel, label="mod source")
        key = canonical.lower()
        if key in seen_lower:
            raise CliError(
                f"Case-colliding payload paths '{canonical}' and '{seen_lower[key]}'."
            )
        size = path.stat().st_size
        if size > MAX_BUNDLE_ENTRY_BYTES:
            raise CliError(
                f"Payload '{canonical}' exceeds maximum allowed size ({MAX_BUNDLE_ENTRY_BYTES} bytes)."
            )
        if total + size > MAX_BUNDLE_TOTAL_BYTES:
            raise CliError(
                f"Mod payload exceeds maximum allowed size ({MAX_BUNDLE_TOTAL_BYTES} bytes)."
            )
        # vmod.json occupies one archive slot, so the payload count stops one short of the cap.
        if len(payloads) >= MAX_BUNDLE_FILES - 1:
            raise CliError(f"Mod exceeds maximum allowed file count ({MAX_BUNDLE_FILES}).")
        with path.open("rb") as handle:
            data = _read_bounded_stream(
                handle,
                MAX_BUNDLE_ENTRY_BYTES,
                MAX_BUNDLE_TOTAL_BYTES - total,
                canonical,
            )
        if len(data) != size:
            raise CliError(f"Payload '{canonical}' changed while it was being read.")
        total += len(data)
        seen_lower[key] = canonical
        payloads[canonical] = data
    if metadata_path is None:
        raise CliError(f"Mod source is missing {_VMOD_METADATA_NAME}.")
    if not payloads:
        raise CliError("Mod has no payload files.")
    _reject_nested_payloads(payloads)
    meta_size = metadata_path.stat().st_size
    if meta_size > MAX_VMOD_JSON_BYTES:
        raise CliError(
            f"{_VMOD_METADATA_NAME} exceeds maximum allowed size ({MAX_VMOD_JSON_BYTES} bytes)."
        )
    with metadata_path.open("rb") as handle:
        raw = _read_bounded_stream(
            handle, MAX_VMOD_JSON_BYTES, MAX_VMOD_JSON_BYTES, _VMOD_METADATA_NAME
        )
    document = _parse_vmod_document(
        _load_json_object(raw, _VMOD_METADATA_NAME, max_bytes=MAX_VMOD_JSON_BYTES),
        label=_VMOD_METADATA_NAME,
        require_files=False,
    )
    actual = _payload_hashes(payloads)
    declared = document.get("files")
    if isinstance(declared, dict):
        _require_hash_agreement(declared, actual, _VMOD_METADATA_NAME)
    document["files"] = actual
    return document, payloads


def _vmod_zipinfo(name: str) -> zipfile.ZipInfo:
    info = zipfile.ZipInfo(filename=name, date_time=(1980, 1, 1, 0, 0, 0))
    info.compress_type = zipfile.ZIP_DEFLATED
    info.create_system = 0
    info.create_version = 20
    info.extract_version = 20
    info.external_attr = 0o100644 << 16
    info.extra = b""
    info.flag_bits = 0
    return info


def _write_deterministic_zip(path: Path, entries: Dict[str, bytes]) -> None:
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for name in sorted(entries):
            archive.writestr(_vmod_zipinfo(name), entries[name], compresslevel=9)


def _packaged_entries(document: Dict[str, Any], payloads: Dict[str, bytes]) -> Dict[str, bytes]:
    files = document["files"]
    if not isinstance(files, dict):
        raise CliError("Internal error: packaged manifest is missing files.")
    packaged = {
        "schema": VMOD_SCHEMA,
        "id": document["id"],
        "name": document["name"],
        "version": document["version"],
        "author": document["author"],
        "min_vise_version": document["min_vise_version"],
        "depends": list(document["depends"]),
        "files": {rel: files[rel] for rel in sorted(files)},
    }
    entries = {_VMOD_METADATA_NAME: _canonical_json(packaged)}
    entries.update(payloads)
    return entries


def _read_vmod_archive(package: Path) -> Tuple[Dict[str, Any], Dict[str, bytes]]:
    if _is_reparse_point(package) or not package.is_file():
        raise CliError(f".vmod path is not a file: '{package}'.")
    if not zipfile.is_zipfile(package):
        raise CliError(f"Not a .vmod zip archive: '{package}'.")
    payloads: Dict[str, bytes] = {}
    seen_lower: Dict[str, str] = {}
    metadata: Optional[bytes] = None
    total = 0
    try:
        with zipfile.ZipFile(package, "r") as archive:
            infos = archive.infolist()
            if len(infos) > MAX_BUNDLE_FILES:
                raise CliError(
                    f".vmod exceeds maximum allowed file count ({MAX_BUNDLE_FILES})."
                )
            for info in infos:
                if "\x00" in info.orig_filename or "\x00" in info.filename:
                    raise CliError(
                        f"Unsafe entry in .vmod archive (NUL in name): {info.orig_filename!r}"
                    )
                unix_mode = (info.external_attr >> 16) & 0xFFFF
                if stat.S_ISLNK(unix_mode):
                    raise CliError(f"Unsafe symlink entry in .vmod archive: '{info.filename}'")
                if (
                    stat.S_ISFIFO(unix_mode)
                    or stat.S_ISCHR(unix_mode)
                    or stat.S_ISBLK(unix_mode)
                    or stat.S_ISSOCK(unix_mode)
                ):
                    raise CliError(f"Unsafe special file entry in .vmod archive: '{info.filename}'")
                if info.flag_bits & 0x1:
                    raise CliError(f"Encrypted .vmod entry is not supported: '{info.filename}'")
                slashed = info.filename.replace("\\", "/")
                is_dir = info.is_dir() or slashed.endswith("/")
                raw_name = slashed[:-1] if is_dir and slashed.endswith("/") else slashed
                if is_dir:
                    if normalize_archive_relpath(raw_name) is None:
                        raise CliError(
                            f"Unsafe entry in .vmod archive (path traversal, an absolute path, "
                            f"or a name Windows cannot store): '{info.filename}'"
                        )
                    continue
                rel = _canonical_archive_rel(info.filename, label=".vmod archive")
                key = rel.lower()
                if key in seen_lower:
                    raise CliError(
                        f"Duplicate or case-colliding entry in .vmod archive: "
                        f"'{rel}' conflicts with '{seen_lower[key]}'."
                    )
                if info.file_size > MAX_BUNDLE_ENTRY_BYTES:
                    raise CliError(
                        f".vmod entry '{info.filename}' exceeds maximum allowed size "
                        f"({MAX_BUNDLE_ENTRY_BYTES} bytes)."
                    )
                with archive.open(info, "r") as handle:
                    payload = _read_bounded_stream(
                        handle,
                        MAX_BUNDLE_ENTRY_BYTES,
                        MAX_BUNDLE_TOTAL_BYTES - total,
                        info.filename,
                    )
                total += len(payload)
                seen_lower[key] = rel
                if rel == _VMOD_METADATA_NAME:
                    metadata = payload
                    continue
                _canonical_vmod_rel(rel, label=".vmod archive")
                payloads[rel] = payload
    except CliError:
        raise
    except (zipfile.BadZipFile, zipfile.LargeZipFile, zlib.error, EOFError, OSError) as exc:
        raise CliError(f"Failed to read .vmod archive '{package}': {exc}") from exc
    if metadata is None:
        raise CliError(f".vmod archive is missing {_VMOD_METADATA_NAME}.")
    if not payloads:
        raise CliError(".vmod archive has no payload files.")
    _reject_nested_payloads(payloads)
    document = _parse_vmod_document(
        _load_json_object(metadata, _VMOD_METADATA_NAME, max_bytes=MAX_VMOD_JSON_BYTES),
        label=_VMOD_METADATA_NAME,
        require_files=True,
    )
    files = document.get("files")
    if not isinstance(files, dict):
        raise CliError(f"{_VMOD_METADATA_NAME} is missing 'files'.")
    _require_hash_agreement(files, _payload_hashes(payloads), _VMOD_METADATA_NAME)
    return document, payloads


def _path_for_rel(target: Path, rel: str) -> Path:
    dest = target
    for part in rel.split("/"):
        dest = dest / part
    return dest


def _locate_vmod_file(target: Path, rel: str) -> Optional[Path]:
    """Existing file for a payload path, or None when the path is absent.

    Case-insensitive, so a Windows runner cannot hide a second mod behind Foo/foo.
    Symlinks, junctions, and a parent that is a file are refused before any write.
    """
    current = target
    parts = rel.split("/")
    for part in parts:
        _reject_reparse(current)
        if not current.exists():
            return None
        if not current.is_dir():
            try:
                shown = current.relative_to(target).as_posix()
            except ValueError:
                shown = str(current)
            raise CliError(f"File conflict: '{rel}' is blocked by '{shown}'.")
        match: Optional[Path] = None
        try:
            entries = list(current.iterdir())
        except OSError as exc:
            raise CliError(f"Cannot read '{current}': {exc.strerror or exc}.") from exc
        for entry in entries:
            if entry.name.lower() != part.lower():
                continue
            if match is not None:
                raise CliError(
                    f"File conflict: '{rel}' matches both '{match.name}' and '{entry.name}'."
                )
            match = entry
        if match is None:
            return None
        _reject_reparse(match)
        current = match
    _reject_reparse(current)
    if current.is_dir():
        raise CliError(f"File conflict: '{rel}' exists as a directory.")
    if not current.is_file():
        raise CliError(f"File conflict: '{rel}' is not a regular file.")
    ensure_safe_write_target(target, current)
    return current


def _empty_dirs_after(target: Path, removed: Sequence[Path]) -> None:
    parents = set()
    for dest in removed:
        for parent in dest.parents:
            if parent == target:
                break
            parents.add(parent)
    for folder in sorted(parents, key=lambda path: len(path.parts), reverse=True):
        try:
            if _is_reparse_point(folder) or not folder.is_dir():
                continue
            folder.rmdir()
        except OSError:
            pass


def _read_installed_mods(target: Path) -> List[Dict[str, Any]]:
    path = ensure_safe_write_target(target, target / VMOD_MANIFEST_FILE_NAME)
    if not path.exists():
        return []
    if _is_reparse_point(path) or not path.is_file():
        raise CliError(f"Installed mod manifest is not a regular file: '{path}'.")
    data = _load_json_object(
        path.read_bytes(),
        VMOD_MANIFEST_FILE_NAME,
        max_bytes=MAX_VMOD_MANIFEST_BYTES,
    )
    unknown = sorted(set(data) - {"schema", "mods"})
    if unknown:
        raise CliError(
            f"{VMOD_MANIFEST_FILE_NAME} has unknown key(s): {', '.join(unknown)}."
        )
    if data.get("schema") != VMOD_MANIFEST_SCHEMA:
        raise CliError(
            f"{VMOD_MANIFEST_FILE_NAME} schema must be '{VMOD_MANIFEST_SCHEMA}'."
        )
    rows = data.get("mods")
    if not isinstance(rows, list):
        raise CliError(f"{VMOD_MANIFEST_FILE_NAME} 'mods' must be an array.")
    mods: List[Dict[str, Any]] = []
    seen_ids: Dict[str, str] = {}
    owned: Dict[str, str] = {}
    for index, row in enumerate(rows, start=1):
        if not isinstance(row, dict):
            raise CliError(f"Installed mod entry {index} must be an object.")
        extra = sorted(set(row) - _VMOD_RECORD_KEYS)
        if extra:
            raise CliError(
                f"Installed mod entry {index} has unknown key(s): {', '.join(extra)}."
            )
        for required in _VMOD_RECORD_KEYS:
            if required not in row:
                raise CliError(f"Installed mod entry {index} is missing '{required}'.")
        record = _parse_vmod_document(
            {"schema": VMOD_SCHEMA, **row},
            label=f"installed mod entry {index}",
            require_files=True,
        )
        mod_id = str(record["id"])
        if mod_id in seen_ids:
            raise CliError(f"Installed mod id '{mod_id}' is listed more than once.")
        seen_ids[mod_id] = mod_id
        files = record["files"]
        if not isinstance(files, dict):
            raise CliError(f"Installed mod '{mod_id}' is missing files.")
        for rel in files:
            key = rel.lower()
            if key in owned:
                raise CliError(
                    f"Installed mod manifest lists '{rel}' for both "
                    f"'{owned[key]}' and '{mod_id}'."
                )
            owned[key] = mod_id
        mods.append(record)
    return mods


def _manifest_bytes(mods: Sequence[Dict[str, Any]]) -> bytes:
    rows: List[Dict[str, Any]] = []
    for record in sorted(mods, key=lambda item: str(item["id"])):
        files = record["files"]
        if not isinstance(files, dict):
            raise CliError("Internal error: mod record is missing files.")
        rows.append({
            "id": record["id"],
            "name": record["name"],
            "version": record["version"],
            "author": record["author"],
            "min_vise_version": record["min_vise_version"],
            "depends": list(record["depends"]),
            "files": {rel: files[rel] for rel in sorted(files)},
        })
    return _canonical_json({"schema": VMOD_MANIFEST_SCHEMA, "mods": rows})


def _ownership(mods: Sequence[Dict[str, Any]]) -> Dict[str, Tuple[str, str, str]]:
    """Case-folded path -> (mod id, stored path, sha256)."""
    owned: Dict[str, Tuple[str, str, str]] = {}
    for record in mods:
        files = record["files"]
        if not isinstance(files, dict):
            continue
        for rel, digest in files.items():
            owned[str(rel).lower()] = (str(record["id"]), str(rel), str(digest))
    return owned


def _enforce_min_vise_version(target: Path, document: Dict[str, Any]) -> None:
    info = _validate_bundle_manifest_json(target / "vise-bundle.json")
    have_text = info.get("version")
    if not info.get("valid") or not isinstance(have_text, str):
        return
    have = _version_tuple(have_text)
    need = _version_tuple(str(document["min_vise_version"]))
    if have is None or need is None or not _version_older(have, need):
        return
    raise CliError(
        f"Mod '{document['id']}' requires VISE {document['min_vise_version']} or newer; "
        f"this runner reports {have_text}."
    )


def _ensure_unlocked(paths: Sequence[Path]) -> None:
    """A running game keeps DLLs open. Fail before changing anything."""
    if os.name != "nt":
        return
    for dest in paths:
        if not dest.is_file():
            continue
        try:
            with open(dest, "r+b"):
                pass
        except OSError as exc:
            raise CliError(
                f"Cannot update '{dest}': {exc.strerror}. Close the game and retry; nothing was changed."
            ) from exc


def _mod_public_record(record: Dict[str, Any]) -> Dict[str, Any]:
    files = record["files"]
    if not isinstance(files, dict):
        files = {}
    return {
        "id": record["id"],
        "name": record["name"],
        "version": record["version"],
        "author": record["author"],
        "min_vise_version": record["min_vise_version"],
        "depends": list(record["depends"]),
        "files": {rel: files[rel] for rel in sorted(files)},
    }


def _mod_target_dir(raw: str) -> Path:
    target, _, _, _ = resolve_runner_dir(raw)
    return target


def _print_mod_result(payload: Dict[str, Any], lines: Sequence[str], as_json: bool) -> None:
    if as_json:
        print(json.dumps(payload, indent=2, sort_keys=True))
    else:
        for line in lines:
            print(line)


def cmd_mod_pack(args: argparse.Namespace) -> int:
    src = Path(args.directory)
    if not src.exists():
        raise CliError(f"Mod source does not exist: '{src}'.")
    out_path = Path(args.out)
    if out_path.suffix.lower() != ".vmod":
        raise CliError(f"--out must be a .vmod file (got '{out_path.name}').")
    if _is_reparse_point(out_path):
        raise CliError(f"Refusing to replace symlinked output '{out_path}'.")
    if out_path.exists() and not out_path.is_file():
        raise CliError(f"Output path is not a file: '{out_path}'.")
    parent = out_path.parent
    if _is_reparse_point(parent) or not parent.is_dir():
        raise CliError(f"Output directory does not exist: '{parent}'.")
    src_resolved = src.resolve()
    out_resolved = out_path.resolve()
    if out_resolved == src_resolved or src_resolved in out_resolved.parents:
        raise CliError("--out must be outside the mod source directory.")
    document, payloads = _read_vmod_source(src_resolved)
    entries = _packaged_entries(document, payloads)
    handle = tempfile.NamedTemporaryFile(
        dir=parent, prefix=".vmod-new-", suffix=".tmp", delete=False
    )
    tmp = Path(handle.name)
    handle.close()
    try:
        _write_deterministic_zip(tmp, entries)
        os.replace(tmp, out_path)
    finally:
        tmp.unlink(missing_ok=True)
    files = document["files"]
    file_map = files if isinstance(files, dict) else {}
    payload = {
        "schema": VMOD_PACK_SCHEMA,
        "id": document["id"],
        "name": document["name"],
        "version": document["version"],
        "out": str(out_path),
        "files": [{"path": rel, "sha256": file_map[rel]} for rel in sorted(file_map)],
    }
    _print_mod_result(
        payload,
        [f"Packed {document['id']} {document['version']} ({len(file_map)} files) -> {out_path}"],
        bool(args.json),
    )
    return 0


def cmd_mod_install(args: argparse.Namespace) -> int:
    package = Path(args.package)
    target = _mod_target_dir(args.target)
    document, payloads = _read_vmod_archive(package)
    _enforce_min_vise_version(target, document)
    installed = _read_installed_mods(target)
    mod_id = str(document["id"])
    present = {str(record["id"]) for record in installed if str(record["id"]) != mod_id}
    for dep in document["depends"]:
        if dep not in present:
            raise CliError(f"Mod '{mod_id}' depends on '{dep}', which is not installed.")
    owned = _ownership(installed)
    writes: List[Tuple[Path, Optional[bytes], bool]] = []
    replaced: List[str] = []
    for rel in sorted(payloads):
        key = rel.lower()
        existing = _locate_vmod_file(target, rel)
        owner = owned.get(key)
        if owner is not None and owner[0] != mod_id:
            raise CliError(f"File conflict: '{rel}' is owned by installed mod '{owner[0]}'.")
        if existing is None:
            dest = ensure_safe_write_target(target, _path_for_rel(target, rel))
        else:
            disk_hash = sha256_file(existing)
            if owner is None:
                raise CliError(
                    f"File conflict: '{rel}' already exists and is not owned by an installed mod."
                )
            if disk_hash != owner[2]:
                raise CliError(
                    f"File conflict: '{rel}' was edited after mod '{mod_id}' installed it. "
                    "Remove the mod or restore the file before upgrading."
                )
            dest = existing
        if not dest.is_file() or sha256_file(dest) != sha256_bytes(payloads[rel]):
            writes.append((dest, payloads[rel], False))
        replaced.append(rel)
    previous = next((record for record in installed if str(record["id"]) == mod_id), None)
    removed: List[str] = []
    if previous is not None:
        previous_files = previous["files"]
        if isinstance(previous_files, dict):
            new_keys = {rel.lower() for rel in payloads}
            for rel in sorted(str(path) for path in previous_files):
                if rel.lower() in new_keys:
                    continue
                existing = _locate_vmod_file(target, rel)
                if existing is None:
                    removed.append(rel)
                    continue
                if sha256_file(existing) != previous_files[rel]:
                    raise CliError(
                        f"File conflict: '{rel}' was edited after mod '{mod_id}' installed it. "
                        "Remove the mod or restore the file before upgrading."
                    )
                writes.append((existing, None, False))
                removed.append(rel)
    remaining = [record for record in installed if str(record["id"]) != mod_id]
    remaining.append(document)
    manifest_path = ensure_safe_write_target(target, target / VMOD_MANIFEST_FILE_NAME)
    manifest_body = _manifest_bytes(remaining)
    if not manifest_path.is_file() or manifest_path.read_bytes() != manifest_body:
        writes.append((manifest_path, manifest_body, False))
    _ensure_unlocked([dest for dest, _, _ in writes])
    _apply_install(target, writes)
    payload = {
        "schema": VMOD_INSTALL_SCHEMA,
        "id": mod_id,
        "name": document["name"],
        "version": document["version"],
        "target": str(target),
        "files": replaced,
        "removed": removed,
    }
    _print_mod_result(
        payload,
        [
            f"Installed {mod_id} {document['version']} into {target} ({len(replaced)} files)."
        ],
        bool(args.json),
    )
    return 0


def cmd_mod_list(args: argparse.Namespace) -> int:
    target = _mod_target_dir(args.target)
    mods = [_mod_public_record(record) for record in _read_installed_mods(target)]
    mods.sort(key=lambda item: str(item["id"]))
    payload = {"schema": VMOD_LIST_SCHEMA, "target": str(target), "mods": mods}
    if mods:
        lines = [
            f"{record['id']} {record['version']}  {record['name']}  by {record['author']}  "
            f"({len(record['files'])} files)"
            for record in mods
        ]
    else:
        lines = [f"No .vmod packages installed in {target}."]
    _print_mod_result(payload, lines, bool(args.json))
    return 0


def cmd_mod_verify(args: argparse.Namespace) -> int:
    target = _mod_target_dir(args.target)
    reports: List[Dict[str, Any]] = []
    lines: List[str] = []
    ok = True
    for record in sorted(_read_installed_mods(target), key=lambda item: str(item["id"])):
        files = record["files"]
        if not isinstance(files, dict):
            raise CliError(f"Installed mod '{record['id']}' is missing files.")
        file_reports: List[Dict[str, Any]] = []
        mod_ok = True
        failures: List[str] = []
        for rel in sorted(files):
            existing = _locate_vmod_file(target, rel)
            expected = str(files[rel])
            if existing is None:
                mod_ok = False
                failures.append(f"missing {rel}")
                file_reports.append({"path": rel, "status": "missing"})
                continue
            actual = sha256_file(existing)
            if actual != expected:
                mod_ok = False
                failures.append(f"mismatch {rel}")
                file_reports.append({
                    "path": rel,
                    "status": "mismatch",
                    "expected": expected,
                    "actual": actual,
                })
                continue
            file_reports.append({"path": rel, "status": "match"})
        if not mod_ok:
            ok = False
        reports.append({
            "id": record["id"],
            "version": record["version"],
            "ok": mod_ok,
            "files": file_reports,
        })
        if mod_ok:
            lines.append(f"{record['id']} {record['version']}  OK")
        else:
            lines.append(f"{record['id']} {record['version']}  FAIL")
            lines.extend(f"  {item}" for item in failures)
    if not reports:
        lines = [f"No .vmod packages installed in {target}."]
    payload = {
        "schema": VMOD_VERIFY_SCHEMA,
        "target": str(target),
        "ok": ok,
        "mods": reports,
    }
    _print_mod_result(payload, lines, bool(args.json))
    return 0 if ok else 1


def cmd_mod_remove(args: argparse.Namespace) -> int:
    target = _mod_target_dir(args.target)
    mod_id = str(args.mod_id)
    installed = _read_installed_mods(target)
    record = next((item for item in installed if str(item["id"]) == mod_id), None)
    if record is None:
        raise CliError(f"Mod '{mod_id}' is not installed in '{target}'.")
    for other in installed:
        if str(other["id"]) != mod_id and mod_id in other["depends"]:
            raise CliError(
                f"Cannot remove '{mod_id}': installed mod '{other['id']}' depends on it."
            )
    files = record["files"]
    if not isinstance(files, dict):
        raise CliError(f"Installed mod '{mod_id}' is missing files.")
    writes: List[Tuple[Path, Optional[bytes], bool]] = []
    removed: List[str] = []
    preserved: List[Dict[str, str]] = []
    missing: List[str] = []
    deleted_paths: List[Path] = []
    for rel in sorted(str(path) for path in files):
        existing = _locate_vmod_file(target, rel)
        if existing is None:
            missing.append(rel)
            continue
        if sha256_file(existing) != files[rel]:
            preserved.append({"path": rel, "reason": "changed since install"})
            continue
        writes.append((existing, None, False))
        deleted_paths.append(existing)
        removed.append(rel)
    remaining = [item for item in installed if str(item["id"]) != mod_id]
    manifest_path = ensure_safe_write_target(target, target / VMOD_MANIFEST_FILE_NAME)
    if remaining:
        writes.append((manifest_path, _manifest_bytes(remaining), False))
    else:
        writes.append((manifest_path, None, False))
    _ensure_unlocked([dest for dest, payload, _ in writes if payload is None or dest == manifest_path])
    _apply_install(target, writes)
    _empty_dirs_after(target, deleted_paths)
    payload = {
        "schema": VMOD_REMOVE_SCHEMA,
        "id": mod_id,
        "target": str(target),
        "removed": removed,
        "preserved": preserved,
        "missing": missing,
    }
    lines = [f"Removed {mod_id}."]
    lines.extend(f"  removed {rel}" for rel in removed)
    lines.extend(f"  preserved {item['path']} ({item['reason']})" for item in preserved)
    lines.extend(f"  missing {rel}" for rel in missing)
    _print_mod_result(payload, lines, bool(args.json))
    return 0


def cmd_pengvin(args: argparse.Namespace) -> int:
    """Print the native PengVIn launch line and refresh run-with-vise.sh when the core is present."""
    chosen = _optional_explicit_target(args)
    runner_exes: List[str] = []
    if chosen:
        raw = Path(chosen)
        if raw.is_file():
            raw = raw.parent
        if not raw.exists():
            raise CliError(f"PengVIn directory does not exist: '{raw}'")
        if not raw.is_dir():
            raise CliError(f"PengVIn path is not a directory: '{raw}'")
        target_dir, _, _, runner_exes = resolve_runner_dir(str(raw))
    else:
        target_dir = _detect_install_runner("linux")
        runner_exes = _find_runner_executables(target_dir, linux_only=True)

    launch_bin = _pick_linux_launch_bin(runner_exes)
    core = target_dir / "libvise_core.so"
    wrapper = target_dir / _RUN_WITH_VISE_REL
    core_present = core.is_file()
    wrote_wrapper = False
    if core_present and not args.dry_run:
        wrapper_dest = ensure_safe_write_target(target_dir, wrapper)
        _atomic_write(wrapper_dest, _run_with_vise_bytes(launch_bin), executable=True)
        wrote_wrapper = True
    hint = (
        f"LD_PRELOAD=\"{core}\" VISE_ROOT_DIR=\"{target_dir}\" "
        f"VISE_LINUX_TARGET_COMM=\"{launch_bin}\" \"{target_dir / launch_bin}\""
    )
    steam = (
        f"LD_PRELOAD=\"{core}\" VISE_ROOT_DIR=\"{target_dir}\" "
        f"VISE_LINUX_TARGET_COMM=\"{launch_bin}\" %command%"
    )
    warning = (
        "Do not import libvise_core.so or plugins/libvise-luau.so as PengVIn launcher plugins. "
        'The plugin UI reports "Built for an old PengVIn". Use run-with-vise.sh or LD_PRELOAD.'
    )
    if args.json:
        print(
            json.dumps(
                {
                    "schema": "vise.pengvin.v1",
                    "target": str(target_dir),
                    "binary": launch_bin,
                    "core_present": core_present,
                    "wrapper": str(wrapper),
                    "wrapper_written": wrote_wrapper,
                    "dry_run": bool(args.dry_run),
                    "launch_hint": hint,
                    "steam_launch_option": steam,
                    "warning": warning,
                },
                indent=2,
            )
        )
    else:
        print(warning)
        print(f"Runner: {target_dir}")
        print(f"Binary: {launch_bin}")
        if not core_present:
            print("libvise_core.so is not installed yet. Run install --platform linux against this directory.")
        print(f"Terminal: \"{wrapper}\"")
        print(f"Direct: {hint}")
        print(f"Steam launch options: {steam}")
        if args.dry_run:
            print("Dry run: run-with-vise.sh was not written.")
        elif wrote_wrapper:
            print(f"Wrote {wrapper}")
    return 0


# ---------------------------------------------------------------------------
# CLI Argument Parser
# ---------------------------------------------------------------------------


def _add_pengvin_dir_aliases(parser: argparse.ArgumentParser) -> None:
    parser.add_argument(
        "--game-dir",
        dest="game_dir",
        default=None,
        help="PengVIn game directory. Same as --target.",
    )
    parser.add_argument(
        "--runner-dir",
        dest="runner_dir_alias",
        default=None,
        help="PengVIn runner directory. Same as --target.",
    )


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="vise-manage",
        description="VISE One-Command Installer, Diagnostics Doctor & Mod Manager CLI.",
    )
    parser.add_argument("--version", action="version", version=f"vise-manage {CLI_VERSION}")
    sub = parser.add_subparsers(dest="command", required=True)

    # install
    p_install = sub.add_parser(
        "install",
        help="Install or update VISE runtime, profiles, plugins, and config into a runner directory.",
    )
    p_install.add_argument("--target", help="Runner directory. If omitted, detect a native or Windows runner or launcher build.")
    _add_pengvin_dir_aliases(p_install)
    p_install.add_argument(
        "--no-trainer", "--without-menu",
        action="store_true",
        help="Skip copying the built-in F4 trainer plugin. An existing trainer is kept.",
    )
    p_install.add_argument(
        "--bundle",
        default=None,
        help="Path to VISE runner bundle directory, .zip, or .tar.gz (auto-discovered if omitted).",
    )
    p_install.add_argument(
        "--platform",
        choices=("auto", "windows", "linux"),
        default="auto",
        help="Target platform (default: auto).",
    )
    p_install.add_argument(
        "--dry-run",
        action="store_true",
        help="Preview planned file operations without modifying the filesystem.",
    )
    p_install.add_argument(
        "--force-config",
        action="store_true",
        help="Overwrite existing vise.ini using the current defaults.",
    )
    p_install.add_argument(
        "--disable-bundled-vicehook",
        action="store_true",
        help=(
            "Move bundled mods/ViceHook.dll, mods/BogdyMenu.asi, mods/BogdyMenu, and the launcher marker into "
            "mods_disabled_external/ before installing VISE's root ViceHook.dll."
        ),
    )
    p_install.add_argument(
        "--keep-kerosene-hotkeys",
        action="store_true",
        help=(
            "Leave Kerosene extra hotkeys on auto. By default, install sets clean_key, ghost_key, "
            "noclip_key, first_person_key, waypoint_key, undo_teleport_key, auto_drive_key, "
            "vehicle_jump_key, restore_character_key, and spooner_key to none when they are still auto, "
            "and writes that file if Kerosene.asi is present without settings.ini. menu_key and any "
            "custom binding are kept."
        ),
    )
    p_install.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_install.set_defaults(func=cmd_install)

    p_menu_key = sub.add_parser("menu-key", help="Change the VISE Menu toggle key while the game is closed.")
    p_menu_key.add_argument("key", type=str.lower, choices=tuple(MENU_TOGGLE_KEYS))
    p_menu_key.add_argument("--target", help="Runner directory containing the VISE Menu settings.")
    _add_pengvin_dir_aliases(p_menu_key)
    p_menu_key.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_menu_key.set_defaults(func=cmd_menu_key)

    p_pengvin = sub.add_parser(
        "pengvin",
        help="Print the PengVIn LD_PRELOAD command and write run-with-vise.sh when libvise_core.so is present.",
    )
    p_pengvin.add_argument("--target", default=None, help="PengVIn directory. Auto-detected when omitted.")
    _add_pengvin_dir_aliases(p_pengvin)
    p_pengvin.add_argument("--dry-run", action="store_true", help="Print the launch command without writing the wrapper.")
    p_pengvin.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_pengvin.set_defaults(func=cmd_pengvin)

    # uninstall
    p_uninstall = sub.add_parser(
        "uninstall",
        help="Remove the files the installer wrote, keeping anything changed since.",
    )
    p_uninstall.add_argument("--target", default=None, help="Runner directory VISE was installed into.")
    _add_pengvin_dir_aliases(p_uninstall)
    p_uninstall.add_argument("--dry-run", action="store_true", help="List what would happen and change nothing.")
    p_uninstall.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_uninstall.set_defaults(func=cmd_uninstall)

    # doctor
    p_doctor = sub.add_parser(
        "doctor",
        help="Run comprehensive health checks on a VISE runner installation and vise.log.",
    )
    p_doctor.add_argument(
        "runner_dir",
        nargs="?",
        default=None,
        help="Target runner directory to inspect (auto-redirects <root> -> <root>/bin when applicable).",
    )
    p_doctor.add_argument(
        "--target",
        dest="target_opt",
        default=None,
        help="Target runner directory to inspect (alias for positional runner_dir).",
    )
    _add_pengvin_dir_aliases(p_doctor)
    p_doctor.add_argument(
        "--platform",
        choices=("auto", "windows", "linux"),
        default="auto",
        help="Runner platform (default: auto).",
    )
    p_doctor.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_doctor.set_defaults(func=cmd_doctor)

    # mods
    p_mods = sub.add_parser(
        "mods",
        help="List Layer 1 loose overrides (mods/<mount>/) and Layer 2 streaming assets (mods/stream/).",
    )
    p_mods.add_argument(
        "runner_dir",
        nargs="?",
        default=None,
        help="Target runner directory (auto-redirects <root> -> <root>/bin when applicable).",
    )
    p_mods.add_argument(
        "--target",
        dest="target_opt",
        default=None,
        help="Target runner directory (alias for positional runner_dir).",
    )
    p_mods.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_mods.set_defaults(func=cmd_mods)

    # toggle
    p_toggle = sub.add_parser(
        "toggle",
        help="Cleanly enable, disable, or inspect the VISE proxy (xinput1_4.dll <-> xinput1_4.dll.off).",
    )
    p_toggle.add_argument(
        "runner_dir",
        nargs="?",
        default=None,
        help="Target runner directory (auto-redirects <root> -> <root>/bin when applicable).",
    )
    p_toggle.add_argument(
        "--target",
        dest="target_opt",
        default=None,
        help="Target runner directory (alias for positional runner_dir).",
    )
    toggle_grp = p_toggle.add_mutually_exclusive_group(required=True)
    toggle_grp.add_argument("--on", action="store_true", help="Enable VISE proxy (xinput1_4.dll.off -> xinput1_4.dll).")
    toggle_grp.add_argument("--off", action="store_true", help="Disable VISE proxy (xinput1_4.dll -> xinput1_4.dll.off).")
    toggle_grp.add_argument("--status", action="store_true", help="Inspect current VISE proxy toggle state.")
    p_toggle.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_toggle.set_defaults(func=cmd_toggle)

    # mnk
    p_mnk = sub.add_parser(
        "mnk",
        help="Read or update plugins/vise-mnk.ini for the PC Mouse & Keyboard plugin.",
    )
    p_mnk.add_argument(
        "runner_dir",
        nargs="?",
        default=None,
        help="Target runner directory (auto-redirects <root> -> <root>/bin when applicable).",
    )
    p_mnk.add_argument(
        "--target",
        dest="target_opt",
        default=None,
        help="Target runner directory (alias for positional runner_dir).",
    )
    mnk_en_grp = p_mnk.add_mutually_exclusive_group(required=False)
    mnk_en_grp.add_argument("--enable", action="store_true", help="Enable vise-mnk plugin (enabled = 1).")
    mnk_en_grp.add_argument("--disable", action="store_true", help="Disable vise-mnk plugin (enabled = 0).")
    p_mnk.add_argument("--sens", type=float, default=None, help="Camera sensitivity [0.10..5.00].")
    p_mnk.add_argument("--aim-sens", dest="aim_sens", type=float, default=None, help="Aim sensitivity multiplier [0.15..1.50].")
    p_mnk.add_argument("--deadzone", type=float, default=None, help="Deadzone compensation [0.00..0.35].")
    p_mnk.add_argument("--invert-y", dest="invert_y", default=None, help="Invert mouse Y axis (true|false).")
    p_mnk.add_argument("--smoothing", type=float, default=None, help="Mouse smoothing [0.00..0.80].")
    p_mnk.add_argument("--walk-scale", dest="walk_scale", type=float, default=None, help="Walk stick scale [0.20..0.80].")
    p_mnk.add_argument("--mouse-look-on-start", dest="mouse_look_on_start", default=None, help="Start with mouse look enabled (true|false).")
    p_mnk.add_argument("--mouse-wheel", dest="mouse_wheel", default=None, help="Enable mouse wheel D-pad mapping (true|false).")
    p_mnk.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_mnk.set_defaults(func=cmd_mnk)

    # plugins
    p_plugins = sub.add_parser(
        "plugins",
        help="List, enable, or disable native VISE plugins (.asi / .so).",
    )
    p_plugins.add_argument("action", choices=("list", "enable", "disable"), help="Plugin action.")
    p_plugins.add_argument("name", nargs="?", default=None, help="Plugin filename or stem (for enable/disable).")
    p_plugins.add_argument("--target", required=True, help="Target runner directory.")
    p_plugins.add_argument("--force", action="store_true", help="Overwrite if destination already exists.")
    p_plugins.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_plugins.set_defaults(func=cmd_plugins)

    # scripts
    p_scripts = sub.add_parser(
        "scripts",
        help="List, enable, or disable Luau scripts (.luau).",
    )
    p_scripts.add_argument("action", choices=("list", "enable", "disable"), help="Script action.")
    p_scripts.add_argument("name", nargs="?", default=None, help="Script filename or stem (for enable/disable).")
    p_scripts.add_argument("--target", required=True, help="Target runner directory.")
    p_scripts.add_argument("--force", action="store_true", help="Overwrite if destination already exists.")
    p_scripts.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_scripts.set_defaults(func=cmd_scripts)

    # new
    p_scaffold = sub.add_parser(
        "new",
        help="Scaffold a new VISE mod project (one-folder package, standalone Luau script, or C++20 plugin).",
    )
    p_scaffold.add_argument("name", help="Lowercase mod/package ID slug (e.g. my_mod).")
    p_scaffold.add_argument(
        "--type",
        choices=("luau", "package", "cpp"),
        default="package",
        help="Scaffold type: package (default, packages/<id>/), luau (standalone script), or cpp (CMake C++20 plugin).",
    )
    p_scaffold.add_argument(
        "--out",
        default=None,
        help="Output directory (default: ./<id>).",
    )
    p_scaffold.add_argument(
        "--author",
        default="Author",
        help="Author name embedded in project metadata (default: Author).",
    )
    p_scaffold.add_argument(
        "--title",
        default=None,
        help="Display name for the mod (default: title-cased <name>).",
    )
    p_scaffold.add_argument(
        "--force",
        action="store_true",
        help="Allow overwriting files in a non-empty target directory.",
    )
    p_scaffold.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_scaffold.set_defaults(func=cmd_new)

    # new-mod
    p_new = sub.add_parser(
        "new-mod",
        help="Scaffold a new C++20, C11, or Luau VISE mod project.",
    )
    p_new.add_argument("name", help="Mod display name (e.g. MyCoolMod).")
    p_new.add_argument(
        "--template",
        "--lang",
        dest="template",
        choices=("cpp", "c", "luau"),
        required=True,
        help="Mod template language.",
    )
    p_new.add_argument("--out", "--out-dir", dest="out", required=True, help="Output directory.")
    p_new.add_argument("--author", default=None, help="Author name embedded in plugin metadata.")
    p_new.add_argument("--vise-root", default=None, help="Optional path to VISE repository or SDK root.")
    p_new.add_argument(
        "--with-vscode",
        action="store_true",
        help="Copy the VISE VS Code Modder Kit (tasks, vise.ini schema, snippets, settings) into .vscode/.",
    )
    p_new.add_argument("--force", action="store_true", help="Allow writing into a non-empty directory.")
    p_new.set_defaults(func=cmd_new_mod)

    # lookup
    p_lookup = sub.add_parser(
        "lookup",
        help="Instant offline search across VISE 1.0.2.1 natives, vehicles, weapons, explosions, radio, and mods.",
    )
    p_lookup.add_argument(
        "query",
        help="Search term, native name, numeric ID, or 0x... hash.",
    )
    p_lookup.add_argument(
        "--kind",
        choices=LOOKUP_KINDS,
        default="all",
        help="Filter dataset category (default: all).",
    )
    p_lookup.add_argument(
        "--limit",
        type=int,
        default=25,
        help="Maximum number of results to display (default: 25).",
    )
    p_lookup.add_argument(
        "--repo",
        default=None,
        help="Path to VISE repository root (auto-discovered if omitted).",
    )
    p_lookup.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_lookup.set_defaults(func=cmd_lookup)

    # validate
    p_validate = sub.add_parser(
        "validate",
        help="Validate .luau mod script(s) or a scripts/ folder against 1.0.2.1 native & ABI profiles.",
    )
    p_validate.add_argument(
        "paths",
        nargs="*",
        default=None,
        help="One or more .luau files or directories to validate (default: scripts/).",
    )
    p_validate.add_argument(
        "--strict",
        action="store_true",
        help="Treat warnings as validation failures (exit code 1).",
    )
    p_validate.add_argument(
        "--check",
        action="store_true",
        help="Concise CI check mode.",
    )
    p_validate.add_argument(
        "--repo",
        default=None,
        help="Optional path to VISE repository root for native & ABI profiles.",
    )
    p_validate.add_argument(
        "--max-source-bytes",
        type=int,
        default=None,
        metavar="N",
        help="Source size limit to check against: the max_source_bytes value from vise.ini (default: 262144).",
    )
    p_validate.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_validate.set_defaults(func=cmd_validate)

    # test
    p_test = sub.add_parser(
        "test",
        help="Run a Luau mod's tests (tests/*.test.luau) offline against a fake game.",
    )
    p_test.add_argument("path", nargs="?", default=".", help="The mod's scripts folder (default: current folder).")
    p_test.add_argument("--tests", default=None, help="Folder with the *.test.luau files (default: <path>/tests).")
    p_test.add_argument("--filter", default=None, help="Only report tests whose name contains this text.")
    p_test.add_argument(
        "--seconds",
        type=float,
        default=None,
        help="Game seconds each test file may run before it counts as stuck (default: 120).",
    )
    p_test.add_argument("--verbose", action="store_true", help="Also print the scripts' vise.log lines.")
    p_test.add_argument("--keep", action="store_true", help="Keep each test's temporary copy of the mod.")
    p_test.add_argument("--bail", action="store_true", help="Stop after the first failing test file.")
    p_test.add_argument("--list", dest="list_tests", action="store_true", help="List discovered test files without running them.")
    p_test.add_argument("--json", dest="json_out", default=None, help="Write JSON test report to <path> (or '-' for stdout).")
    p_test.add_argument("--junit", dest="junit_out", default=None, help="Write JUnit XML test report to <path>.")
    p_test.add_argument("--watch", action="store_true", help="Re-run tests automatically when .luau files change.")
    p_test.add_argument("--runner", default=None, help="Path to vise-mod-test (default: found in the VISE build).")
    p_test.add_argument("--repo", default=None, help="Optional path to the VISE repository or bundle root.")
    p_test.set_defaults(func=cmd_test)

    # diff
    p_diff = sub.add_parser(
        "diff",
        help="Diff two GTA VI build profiles or native-map profiles (delegates to scripts/profile-diff.py).",
    )
    p_diff.add_argument("old_profile", help="Baseline/old profile JSON path.")
    p_diff.add_argument("new_profile", help="Candidate/new profile JSON path.")
    p_diff.add_argument(
        "--fail-on-breaking",
        action="store_true",
        help="Exit with code 2 if any breaking ABI or profile changes are detected.",
    )
    p_diff.add_argument(
        "--markdown-out",
        default=None,
        help="Optional path to also write a Markdown diff report.",
    )
    p_diff.add_argument(
        "--json-out",
        default=None,
        help="Optional path to also write a JSON diff report.",
    )
    p_diff.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_diff.set_defaults(func=cmd_diff)

    # mod (unified .vmod packages). Distinct from `mods`, which only inventories mods/.
    p_mod = sub.add_parser(
        "mod",
        help="Pack, install, list, verify, and remove .vmod packages.",
    )
    mod_sub = p_mod.add_subparsers(dest="mod_command", required=True)

    p_mod_pack = mod_sub.add_parser(
        "pack",
        help="Validate a mod directory and write a deterministic .vmod archive.",
    )
    p_mod_pack.add_argument("directory", help="Mod source directory containing vmod.json.")
    p_mod_pack.add_argument("--out", required=True, help="Output .vmod path.")
    p_mod_pack.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_mod_pack.set_defaults(func=cmd_mod_pack)

    p_mod_install = mod_sub.add_parser(
        "install",
        help="Install a .vmod into a runner directory.",
    )
    p_mod_install.add_argument("package", help="Path to a .vmod package.")
    p_mod_install.add_argument("--target", required=True, help="Runner directory.")
    p_mod_install.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_mod_install.set_defaults(func=cmd_mod_install)

    p_mod_list = mod_sub.add_parser(
        "list",
        help="List .vmod packages installed in a runner directory.",
    )
    p_mod_list.add_argument("--target", required=True, help="Runner directory.")
    p_mod_list.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_mod_list.set_defaults(func=cmd_mod_list)

    p_mod_verify = mod_sub.add_parser(
        "verify",
        help="Verify installed .vmod files against their SHA-256 manifest.",
    )
    p_mod_verify.add_argument("--target", required=True, help="Runner directory.")
    p_mod_verify.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_mod_verify.set_defaults(func=cmd_mod_verify)

    p_mod_remove = mod_sub.add_parser(
        "remove",
        help="Remove a .vmod, keeping files that were edited after install.",
    )
    p_mod_remove.add_argument("mod_id", help="Installed mod id.")
    p_mod_remove.add_argument("--target", required=True, help="Runner directory.")
    p_mod_remove.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_mod_remove.set_defaults(func=cmd_mod_remove)

    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except (CliError, OSError) as exc:
        if getattr(args, "json", False):
            print(json.dumps({"error": str(exc)}))
        else:
            print(f"Error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
