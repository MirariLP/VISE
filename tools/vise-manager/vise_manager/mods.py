"""Plugin/script inventory, enable/disable toggles and proxy switch.

Layout rules follow ``docs/launcher-integration.md`` and ``scripts/vise-manage.py``:

* Plugins live in ``plugins/*.asi`` and ``plugins/.disabled/*.asi``.
* Scripts live in ``scripts/*.luau`` and ``scripts/.disabled/*.luau`` (the
  ``scripts/lib`` module tree is never listed).
* Toggling moves a file between the active folder and ``.disabled/``; the
  destination is never clobbered and ``name`` must be a bare basename.
* The VISE proxy is enabled by the presence of ``xinput1_4.dll`` and disabled
  by renaming it to ``xinput1_4.dll.off``.
"""

from __future__ import annotations

from dataclasses import dataclass
import json
import os
import re
import shutil
import stat
import zipfile
from collections.abc import Sequence
from pathlib import Path, PureWindowsPath
from typing import Any

from .models import (
    AssetItem,
    MOD_PACKAGE_SCHEMA,
    ModToggleError,
    PluginItem,
    ScriptItem,
    ViseManagerError,
)

__all__ = [
    "list_plugins",
    "toggle_plugin",
    "list_scripts",
    "toggle_script",
    "list_assets",
    "count_grouped_loose_assets",
    "inspect_package_contents",
    "toggle_asset",
    "toggle_asset_group",
    "toggle_package_subitem",
    "summarize_existing_mods",
    "is_proxy_enabled",
    "set_proxy_enabled",
    "install_mod_file",
]

PLUGIN_EXTENSIONS: tuple[str, ...] = (".asi",)
SCRIPT_EXTENSIONS: tuple[str, ...] = (".luau",)
TEXTURE_EXTENSIONS: tuple[str, ...] = (".dgtex",)
MODEL_STREAM_EXTENSIONS: frozenset[str] = frozenset({".zdr", ".zdd", ".zft"})
TEXTURE_STREAM_EXTENSIONS: frozenset[str] = frozenset({".ztd"})
ANIM_STREAM_EXTENSIONS: frozenset[str] = frozenset({".zcd", ".mrf", ".zfd", ".zmmd"})
STREAM_EXTENSIONS: tuple[str, ...] = (
    ".zft",
    ".zdr",
    ".ztd",
    ".zcd",
    ".zdd",
    ".zbn",
    ".zmap",
    ".ztyp",
    ".zmt",
    ".zvr",
    ".zpt",
    ".mrf",
    ".zfd",
    ".zmmd",
)
_STREAM_IGNORED_EXTENSIONS: frozenset[str] = frozenset({".txt", ".md", ".ini"})
_RESERVED_MODS_SUBDIRS: frozenset[str] = frozenset(
    {"stream", "textures", "patches", ".disabled", ".vise_cache", "bogdymenu"}
)
_CORE_PLUGIN_NAMES: frozenset[str] = frozenset(
    {
        "vise-menu.asi",
        "vise-luau.asi",
        "vise-vfs.asi",
        "vise-mnk.asi",
        "vise-console.asi",
        "vise-textures.asi",
    }
)
_PROTECTED_CORE_NAMES: frozenset[str] = frozenset(
    {
        "xinput1_4.dll",
        "xinput1_4.dll.off",
        "vise_core.dll",
        "vicehook.dll",
        "vise.ini",
        "vise-bundle.json",
        "sha256sums.txt",
        "dinput8.dll",
        "version.dll",
        "winmm.dll",
    }
)
_BLOCKED_EXECUTABLE_EXTENSIONS: frozenset[str] = frozenset(
    {
        ".exe",
        ".bat",
        ".cmd",
        ".ps1",
        ".psm1",
        ".vbs",
        ".vbe",
        ".jse",
        ".wsf",
        ".wsh",
        ".msi",
        ".msp",
        ".scr",
        ".com",
        ".jar",
        ".hta",
        ".pif",
    }
)
_SKIP_JUNK_DIRS: frozenset[str] = frozenset(
    {"__macosx", ".git", ".github", ".vscode", ".vs", "__pycache__"}
)
_SKIP_EXACT_NAMES: frozenset[str] = frozenset(
    {
        ".ds_store",
        "thumbs.db",
        "desktop.ini",
        "cmakelists.txt",
        "makefile",
        ".gitignore",
        ".gitattributes",
        ".editorconfig",
        ".clang-format",
        ".clang-tidy",
        "manifest.json",
    }
)
_SKIP_DOC_STEMS: frozenset[str] = frozenset(
    {"readme", "license", "licence", "changelog", "notice", "authors", "copying", "credits"}
)
_SKIP_DOC_EXTS: frozenset[str] = frozenset({"", ".txt", ".md", ".markdown", ".rst", ".rtf"})
_SKIP_DEV_EXTENSIONS: frozenset[str] = frozenset(
    {
        ".md",
        ".markdown",
        ".rst",
        ".py",
        ".pyc",
        ".pyo",
        ".sh",
        ".pdb",
        ".map",
        ".exp",
        ".lib",
        ".obj",
        ".o",
        ".a",
        ".cpp",
        ".cc",
        ".cxx",
        ".c",
        ".h",
        ".hpp",
        ".hxx",
        ".inl",
        ".cs",
        ".csproj",
        ".sln",
        ".vcxproj",
        ".filters",
        ".user",
        ".cmake",
        ".ilk",
        ".iobj",
        ".ipdb",
        ".log",
    }
)
_COMPANION_CONFIG_EXTENSIONS: frozenset[str] = frozenset(
    {".ini", ".cfg", ".json", ".toml", ".xml", ".yaml", ".yml"}
)
_KNOWN_ROOTS: frozenset[str] = frozenset({"plugins", "scripts", "mods", "packages"})
_LAUNCHER_WRAPPER_DIRS: frozenset[str] = frozenset(
    {"larp", "vodka", "vicehook", "bin", "game", "root", "release", "dist"}
)
MAX_MOD_ARCHIVE_ENTRIES = 4096
MAX_MOD_ARCHIVE_BYTES = 512 * 1024 * 1024  # 512 MiB uncompressed ceiling (matches vise.website)
DISABLED_DIR_NAME = ".disabled"
PROXY_NAME = "xinput1_4.dll"
PROXY_DISABLED_NAME = "xinput1_4.dll.off"

_WINDOWS_RESERVED_NAMES: frozenset[str] = frozenset(
    {
        "con",
        "prn",
        "aux",
        "nul",
        *(f"com{i}" for i in range(1, 10)),
        *(f"lpt{i}" for i in range(1, 10)),
    }
)
_RESERVED_PACKAGE_IDS: frozenset[str] = frozenset({"lib", "examples", ".data", ".disabled"})
_PACKAGE_TOGGLE_SUBCATS: frozenset[str] = frozenset({"stream", "textures", "patches", "overrides"})
_PACKAGE_ASSET_DIRS: frozenset[str] = frozenset({"stream", "textures", "patches", "overrides"})
_STREAM_BADGE_MAP: dict[str, str] = {
    "model": "MODEL",
    "texture": "TEXTURE",
    "anim": "ANIM",
    "stream": "STREAM",
}
_STREAM_COUNT_KEY_MAP: dict[str, str] = {
    "model": "models",
    "texture": "textures",
    "anim": "anims",
    "stream": "stream",
}


def _safe_size(path: Path) -> int:
    """Return the file size, or 0 when it cannot be read."""
    try:
        return path.stat().st_size
    except OSError:
        return 0


def _absolute(path: Path) -> Path:
    """Return ``path`` as an absolute path without resolving symlinks/casing."""
    return path if path.is_absolute() else path.resolve()


def _list_files(directory: Path, extensions: tuple[str, ...]) -> list[Path]:
    """List regular top-level files with an allowed extension, sorted by name."""
    if directory.is_symlink() or not directory.is_dir():
        return []
    try:
        entries = sorted(directory.iterdir(), key=lambda p: p.name.lower())
    except OSError:
        return []
    found: list[Path] = []
    for entry in entries:
        if entry.is_symlink() or not entry.is_file():
            continue
        if entry.suffix.lower() not in extensions:
            continue
        found.append(entry)
    return found


def _validate_basename(
    raw_name: str, kind: str, extensions: tuple[str, ...]
) -> str:
    """Validate a bare plugin/script basename and complete a missing extension.

    Refuses empty names, control characters, path separators, drive letters,
    traversal segments, hidden names, reserved Windows device names and
    extensions outside ``extensions``.
    """
    if not isinstance(raw_name, str):
        raise ModToggleError(f"Invalid {kind} name: expected a string")
    name = raw_name.strip()
    if not name:
        raise ModToggleError(f"Invalid {kind} name: name must not be empty")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in name):
        raise ModToggleError(
            f"Invalid {kind} name '{raw_name}': control characters are not allowed"
        )
    if any(ch in name for ch in "/\\:"):
        raise ModToggleError(
            f"Invalid {kind} name '{raw_name}': path separators and drive letters are not allowed"
        )
    if name in (".", "..", DISABLED_DIR_NAME) or ".." in name:
        raise ModToggleError(
            f"Invalid {kind} name '{raw_name}': path traversal segments are not allowed"
        )
    if name.startswith("."):
        raise ModToggleError(
            f"Invalid {kind} name '{raw_name}': hidden filenames are not allowed"
        )
    if name.endswith((".", " ")):
        raise ModToggleError(
            f"Invalid {kind} name '{raw_name}': trailing dots or spaces are not allowed"
        )
    stem = name.split(".", 1)[0].lower()
    if name.lower() in _WINDOWS_RESERVED_NAMES or stem in _WINDOWS_RESERVED_NAMES:
        raise ModToggleError(f"Invalid {kind} name '{raw_name}': reserved filename")

    lowered = name.lower()
    if not any(lowered.endswith(ext) for ext in extensions):
        if "." not in name:
            name = name + extensions[0]
        else:
            allowed = ", ".join(extensions)
            raise ModToggleError(
                f"Invalid {kind} name '{raw_name}': expected extension {allowed}"
            )
    return name


def _check_toggle_dirs(src_dir: Path, dst_dir: Path, kind: str) -> None:
    """Refuse to move files through symlinked plugin/script directories."""
    for directory in (src_dir, dst_dir):
        if directory.is_symlink():
            raise ModToggleError(
                f"Refusing to operate on symlinked {kind} directory: '{directory}'"
            )


def _move_item(
    runner_dir: Path,
    name: str,
    enabled: bool,
    *,
    kind: str,
    folder: str,
    extensions: tuple[str, ...],
) -> tuple[Path, str]:
    """Move one plugin/script between the active folder and ``.disabled/``."""
    safe_name = _validate_basename(name, kind, extensions)
    active_dir = runner_dir / folder
    disabled_dir = active_dir / DISABLED_DIR_NAME
    if enabled:
        src_dir, dst_dir = disabled_dir, active_dir
    else:
        src_dir, dst_dir = active_dir, disabled_dir

    _check_toggle_dirs(src_dir, dst_dir, kind)
    src = src_dir / safe_name
    dst = dst_dir / safe_name
    if src.is_symlink():
        raise ModToggleError(f"Refusing to move symlinked {kind}: '{src}'")
    if not src.is_file():
        state = "disabled" if enabled else "enabled"
        raise ModToggleError(
            f"{kind.capitalize()} '{safe_name}' was not found among {state} {kind}s in '{src_dir}'"
        )
    if dst.exists() or dst.is_symlink():
        raise ModToggleError(
            f"Cannot move {kind} '{safe_name}': destination already exists: '{dst}'"
        )
    try:
        dst_dir.mkdir(parents=True, exist_ok=True)
        shutil.move(str(src), str(dst))
    except OSError as exc:
        raise ModToggleError(
            f"Failed to move {kind} '{safe_name}': {exc}"
        ) from exc
    return dst, safe_name


def list_plugins(runner_dir: Path) -> list[PluginItem]:
    """List ``plugins/*.asi`` (enabled) and ``plugins/.disabled/*.asi`` (disabled)."""
    runner_dir = Path(runner_dir)
    items: list[PluginItem] = []
    for directory, enabled in (
        (runner_dir / "plugins", True),
        (runner_dir / "plugins" / DISABLED_DIR_NAME, False),
    ):
        for path in _list_files(directory, PLUGIN_EXTENSIONS):
            items.append(
                PluginItem(
                    name=path.name,
                    path=_absolute(path),
                    enabled=enabled,
                    size=_safe_size(path),
                )
            )
    return items


def toggle_plugin(runner_dir: Path, name: str, enabled: bool) -> PluginItem:
    """Enable or disable one plugin by moving it to/from ``plugins/.disabled/``."""
    dst, safe_name = _move_item(
        Path(runner_dir),
        name,
        bool(enabled),
        kind="plugin",
        folder="plugins",
        extensions=PLUGIN_EXTENSIONS,
    )
    return PluginItem(
        name=dst.name or safe_name,
        path=_absolute(dst),
        enabled=bool(enabled),
        size=_safe_size(dst),
    )


def list_scripts(runner_dir: Path) -> list[ScriptItem]:
    """List ``scripts/*.luau`` (enabled) and ``scripts/.disabled/*.luau`` (disabled).

    Nested module trees such as ``scripts/lib/**`` are intentionally ignored.
    """
    runner_dir = Path(runner_dir)
    items: list[ScriptItem] = []
    for directory, enabled in (
        (runner_dir / "scripts", True),
        (runner_dir / "scripts" / DISABLED_DIR_NAME, False),
    ):
        for path in _list_files(directory, SCRIPT_EXTENSIONS):
            items.append(
                ScriptItem(
                    name=path.name,
                    path=_absolute(path),
                    enabled=enabled,
                    relative=path.name,
                    size=_safe_size(path),
                    is_module=False,
                )
            )
    return items


def toggle_script(runner_dir: Path, name: str, enabled: bool) -> ScriptItem:
    """Enable or disable one script by moving it to/from ``scripts/.disabled/``."""
    dst, safe_name = _move_item(
        Path(runner_dir),
        name,
        bool(enabled),
        kind="script",
        folder="scripts",
        extensions=SCRIPT_EXTENSIONS,
    )
    return ScriptItem(
        name=dst.name or safe_name,
        path=_absolute(dst),
        enabled=bool(enabled),
        relative=dst.name or safe_name,
        size=_safe_size(dst),
        is_module=False,
    )


def _is_reparse(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
        is_junction = getattr(os.path, "isjunction", None)
        return bool(is_junction and is_junction(path))
    except OSError:
        return True


def _dir_size(directory: Path) -> int:
    total = 0
    if _is_reparse(directory) or not directory.is_dir():
        return 0
    for current, dir_names, file_names in os.walk(directory):
        dir_names[:] = [d for d in dir_names if not _is_reparse(Path(current) / d)]
        for fn in file_names:
            full = Path(current) / fn
            if not _is_reparse(full):
                total += _safe_size(full)
    return total


def _validate_relative_asset_path(raw_rel: str, kind: str) -> tuple[str, ...]:
    if not isinstance(raw_rel, str):
        raise ModToggleError(f"Invalid {kind} path: expected a string")
    cleaned = raw_rel.strip().replace("\\", "/")
    if not cleaned or cleaned.startswith("/") or "\x00" in cleaned:
        raise ModToggleError(f"Invalid {kind} path: {raw_rel!r}")
    if len(cleaned) >= 2 and cleaned[1] == ":" and cleaned[0].isalpha():
        raise ModToggleError(f"Invalid {kind} path: drive letters are not allowed")
    parts: list[str] = []
    for part in cleaned.split("/"):
        if part in ("", "."):
            continue
        if part in ("..", DISABLED_DIR_NAME) or ":" in part or part.startswith("."):
            raise ModToggleError(f"Invalid {kind} path segment: {part!r}")
        if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in part):
            raise ModToggleError(f"Invalid {kind} path: control characters are not allowed")
        if part.endswith((".", " ")):
            raise ModToggleError(f"Invalid {kind} path segment: {part!r}")
        stem = part.split(".", 1)[0].lower()
        if part.lower() in _WINDOWS_RESERVED_NAMES or stem in _WINDOWS_RESERVED_NAMES:
            raise ModToggleError(f"Invalid {kind} path: reserved name {part!r}")
        parts.append(part)
    if not parts:
        raise ModToggleError(f"Invalid {kind} path: empty")
    return tuple(parts)


def _classify_stream_ext(suffix: str) -> str:
    low = suffix.lower()
    if low in MODEL_STREAM_EXTENSIONS:
        return "model"
    if low in TEXTURE_STREAM_EXTENSIONS:
        return "texture"
    if low in ANIM_STREAM_EXTENSIONS:
        return "anim"
    return "stream"


def _walk_asset_files(root: Path, *, skip_top_dirs: frozenset[str] = frozenset()) -> list[tuple[str, Path]]:
    """Recursively list regular non-symlink files under ``root`` while skipping ``.disabled``."""
    results: list[tuple[str, Path]] = []
    if _is_reparse(root) or not root.is_dir():
        return results
    for current, dir_names, file_names in os.walk(root):
        cur_path = Path(current)
        is_root = cur_path == root
        kept_dirs: list[str] = []
        for d in sorted(dir_names, key=str.lower):
            low = d.lower()
            if low == DISABLED_DIR_NAME or low.startswith("."):
                continue
            if is_root and low in skip_top_dirs:
                continue
            if _is_reparse(cur_path / d):
                continue
            kept_dirs.append(d)
        dir_names[:] = kept_dirs
        for fn in sorted(file_names, key=str.lower):
            if fn.startswith("."):
                continue
            full = cur_path / fn
            if _is_reparse(full) or not full.is_file():
                continue
            rel = full.relative_to(root).as_posix()
            results.append((rel, full))
    return results


def list_assets(runner_dir: Path) -> list[AssetItem]:
    """List installed models, textures, packages, and loose VFS overrides.

    Covers:
    * ``mods/stream/**`` & ``mods/stream/.disabled/**`` (3D models, drawables,
      animations, streaming add-ons)
    * ``mods/textures/**/*.dgtex`` & ``mods/textures/.disabled/**/*.dgtex``
    * ``packages/<id>/`` & ``packages/.disabled/<id>/``
    * ``mods/<mount>/**`` & ``mods/.disabled/<mount>/**`` (loose VFS overrides)
    """
    runner_dir = Path(runner_dir)
    items: list[AssetItem] = []

    # 1. Streamed models, drawables, animations, and streaming add-ons (mods/stream/)
    stream_root = runner_dir / "mods" / "stream"
    for base, enabled in ((stream_root, True), (stream_root / DISABLED_DIR_NAME, False)):
        for rel, full in _walk_asset_files(base):
            ext = full.suffix.lower()
            if not ext or ext in _STREAM_IGNORED_EXTENSIONS:
                continue
            cat = _classify_stream_ext(ext)
            items.append(
                AssetItem(
                    name=rel,
                    category=cat,
                    path=_absolute(full),
                    relative=rel,
                    enabled=enabled,
                    size=_safe_size(full),
                    detail="mods/stream",
                    toggleable=True,
                )
            )

    # 2. DirectStorage textures (mods/textures/*.dgtex)
    tex_root = runner_dir / "mods" / "textures"
    for base, enabled in ((tex_root, True), (tex_root / DISABLED_DIR_NAME, False)):
        for rel, full in _walk_asset_files(base):
            if full.suffix.lower() != ".dgtex":
                continue
            items.append(
                AssetItem(
                    name=rel,
                    category="texture",
                    path=_absolute(full),
                    relative=rel,
                    enabled=enabled,
                    size=_safe_size(full),
                    detail="mods/textures",
                    toggleable=True,
                )
            )

    # 3. One-folder VISE mod packages (packages/<id>/)
    pkg_root = runner_dir / "packages"
    for base, enabled in ((pkg_root, True), (pkg_root / DISABLED_DIR_NAME, False)):
        if _is_reparse(base) or not base.is_dir():
            continue
        try:
            children = sorted(base.iterdir(), key=lambda p: p.name.lower())
        except OSError:
            children = []
        for child in children:
            if child.name.startswith(".") or _is_reparse(child) or not child.is_dir():
                continue
            manifest_path = child / "vise.mod.json"
            if not manifest_path.is_file():
                manifest_path = child / "vise-package.json"
            display_name = child.name
            version_tag = "packages/"
            if manifest_path.is_file() and not _is_reparse(manifest_path):
                try:
                    meta = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
                    if isinstance(meta, dict):
                        if isinstance(meta.get("name"), str) and meta["name"].strip():
                            display_name = meta["name"].strip()
                        if isinstance(meta.get("version"), str) and meta["version"].strip():
                            version_tag = f"v{meta['version'].strip()}"
                except (OSError, ValueError, UnicodeError):
                    pass
            items.append(
                AssetItem(
                    name=display_name,
                    category="package",
                    path=_absolute(child),
                    relative=child.name,
                    enabled=enabled,
                    size=_dir_size(child),
                    detail=version_tag,
                    toggleable=True,
                )
            )

    # 4. Loose VFS overrides (mods/<mount>/...)
    mods_root = runner_dir / "mods"
    for base, enabled in ((mods_root, True), (mods_root / DISABLED_DIR_NAME, False)):
        for rel, full in _walk_asset_files(base, skip_top_dirs=_RESERVED_MODS_SUBDIRS):
            parts = rel.split("/")
            if len(parts) < 2:
                continue
            low_name = full.name.lower()
            if low_name.endswith(".vpatch.json") or low_name.endswith(".asi") or low_name == "vicehook.dll":
                continue
            items.append(
                AssetItem(
                    name=rel,
                    category="override",
                    path=_absolute(full),
                    relative=rel,
                    enabled=enabled,
                    size=_safe_size(full),
                    detail=f"{parts[0]}:/",
                    toggleable=True,
                )
            )

    return items


def _prune_empty_parents(start: Path, stop: Path) -> None:
    cur = start
    while cur != stop and cur != cur.parent:
        try:
            if not any(cur.iterdir()):
                cur.rmdir()
                cur = cur.parent
            else:
                break
        except OSError:
            break


def _check_no_reparse_chain(base: Path, parts: tuple[str, ...], kind: str) -> None:
    cur = base
    for part in parts:
        cur = cur / part
        if (cur.exists() or cur.is_symlink()) and _is_reparse(cur):
            raise ModToggleError(f"Refusing to traverse symlinked {kind} path: '{cur}'")


def _is_valid_package_id(candidate: str) -> bool:
    """Match ``core/include/vise/mod_package.hpp::valid_package_id``."""
    if not candidate or len(candidate) > 64:
        return False
    first = candidate[0]
    if not (first.isascii() and first.isalnum()):
        return False
    if not all(ch.isascii() and (ch.isalnum() or ch in "._-") for ch in candidate):
        return False
    if candidate.endswith(".") or ".." in candidate:
        return False
    low = candidate.lower()
    if low in _RESERVED_PACKAGE_IDS:
        return False
    stem = low.split(".", 1)[0]
    if stem in _WINDOWS_RESERVED_NAMES:
        return False
    return True


def _sanitize_package_id(raw: str, *, replace_sep: str = "", fallback: str = "mod") -> str:
    """Sanitize a package id matching ``mod_package.hpp`` (allowing ``.``)."""
    text = (raw or "").strip()
    chars: list[str] = []
    for ch in text:
        if ch.isascii() and (ch.isalnum() or ch in "._-"):
            chars.append(ch)
        elif replace_sep:
            chars.append(replace_sep)
    cleaned = "".join(chars)
    while ".." in cleaned:
        cleaned = cleaned.replace("..", ".")
    if replace_sep:
        cleaned = re.sub(rf"{re.escape(replace_sep)}+", replace_sep, cleaned)
    cleaned = cleaned.lstrip("._-").rstrip(".-")
    if len(cleaned) > 64:
        cleaned = cleaned[:64].rstrip(".-")
    if _is_valid_package_id(cleaned):
        return cleaned
    return fallback if _is_valid_package_id(fallback) else "mod"


def _humanize_title(stem: str, fallback: str) -> str:
    text = re.sub(r"[-_]+", " ", (stem or "").strip())
    text = re.sub(r"\s+", " ", text).strip()
    if not text:
        return fallback
    if text == text.lower():
        return text.title()
    return text


def _safe_package_member(pkg_dir: Path, raw_rel: str) -> tuple[str, Path] | None:
    """Validate and resolve a package-relative file path strictly inside ``pkg_dir``."""
    try:
        parts = _validate_relative_asset_path(raw_rel, "package member")
    except ModToggleError:
        return None
    cur = pkg_dir
    for part in parts:
        cur = cur / part
        if _is_reparse(cur):
            return None
    if not cur.is_file():
        return None
    try:
        resolved_root = pkg_dir.resolve()
        resolved_file = cur.resolve()
        resolved_file.relative_to(resolved_root)
    except (OSError, ValueError):
        return None
    return "/".join(parts), cur


def inspect_package_contents(pkg_dir: Path, enabled: bool = True) -> dict[str, Any]:
    """Inspect a one-folder VISE package directory for manifest metadata and children.

    Scans ``packages/<id>/`` or ``packages/.disabled/<id>/`` safely without
    following symlinks or reparse points. Returns manifest fields, per-subsystem
    ``counts``, and a structured ``children`` list.
    """
    pkg_dir = Path(pkg_dir)
    counts: dict[str, int] = {
        "scripts": 0,
        "plugins": 0,
        "models": 0,
        "textures": 0,
        "anims": 0,
        "stream": 0,
        "patches": 0,
        "overrides": 0,
        "assets": 0,
        "total": 0,
    }
    default_id = pkg_dir.name
    result: dict[str, Any] = {
        "id": default_id,
        "name": default_id,
        "version": "",
        "entry": "",
        "plugins": [],
        "load_order": 0,
        "has_manifest": False,
        "enabled": bool(enabled),
        "counts": counts,
        "children": [],
    }
    if _is_reparse(pkg_dir) or not pkg_dir.is_dir():
        return result

    manifest_path = pkg_dir / "vise.mod.json"
    if not manifest_path.is_file():
        manifest_path = pkg_dir / "vise-package.json"

    declared_plugins: list[str] = []
    entry_rel = ""
    if manifest_path.is_file() and not _is_reparse(manifest_path):
        try:
            meta = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
        except (OSError, ValueError, UnicodeError):
            meta = None
        if isinstance(meta, dict):
            result["has_manifest"] = True
            if isinstance(meta.get("id"), str) and meta["id"].strip():
                result["id"] = meta["id"].strip()
            if isinstance(meta.get("name"), str) and meta["name"].strip():
                result["name"] = meta["name"].strip()
            else:
                result["name"] = result["id"]
            if isinstance(meta.get("version"), str) and meta["version"].strip():
                result["version"] = meta["version"].strip()
            if isinstance(meta.get("entry"), str) and meta["entry"].strip():
                entry_rel = meta["entry"].strip().replace("\\", "/")
                result["entry"] = entry_rel
            if isinstance(meta.get("plugins"), list):
                declared_plugins = [
                    p.strip().replace("\\", "/")
                    for p in meta["plugins"]
                    if isinstance(p, str) and p.strip()
                ]
                result["plugins"] = declared_plugins
            raw_order = meta.get("load_order")
            if isinstance(raw_order, int) and not isinstance(raw_order, bool):
                result["load_order"] = raw_order

    children: list[dict[str, Any]] = []

    # 1. Scripts (declared entry + scripts/**/*.luau including scripts/lib/*.luau)
    seen_scripts: set[str] = set()
    if entry_rel:
        resolved_entry = _safe_package_member(pkg_dir, entry_rel)
        if resolved_entry is not None:
            norm_rel, full = resolved_entry
            if full.suffix.lower() in SCRIPT_EXTENSIONS:
                seen_scripts.add(norm_rel.casefold())
                children.append(
                    {
                        "name": full.name,
                        "relative": norm_rel,
                        "category": "script",
                        "sub_category": "scripts",
                        "badge": "LUAU",
                        "size": _safe_size(full),
                        "path": str(_absolute(full)),
                        "enabled": bool(enabled),
                        "toggleable": False,
                    }
                )
                counts["scripts"] += 1

    scripts_dir = pkg_dir / "scripts"
    for rel, full in _walk_asset_files(scripts_dir):
        if full.suffix.lower() not in SCRIPT_EXTENSIONS:
            continue
        pkg_rel = f"scripts/{rel}"
        if pkg_rel.casefold() in seen_scripts:
            continue
        seen_scripts.add(pkg_rel.casefold())
        children.append(
            {
                "name": full.name,
                "relative": pkg_rel,
                "category": "script",
                "sub_category": "scripts",
                "badge": "LUAU",
                "size": _safe_size(full),
                "path": str(_absolute(full)),
                "enabled": bool(enabled),
                "toggleable": False,
            }
        )
        counts["scripts"] += 1

    # 2. Plugins (declared .asi/.so + undeclared .asi warning)
    seen_plugins: set[str] = set()
    for decl in declared_plugins:
        resolved_plugin = _safe_package_member(pkg_dir, decl)
        if resolved_plugin is None:
            continue
        norm_rel, full = resolved_plugin
        ext = full.suffix.lower()
        if ext not in (".asi", ".so") or norm_rel.casefold() in seen_plugins:
            continue
        seen_plugins.add(norm_rel.casefold())
        children.append(
            {
                "name": full.name,
                "relative": norm_rel,
                "category": "plugin",
                "sub_category": "plugins",
                "badge": "ASI" if ext == ".asi" else "SO",
                "size": _safe_size(full),
                "path": str(_absolute(full)),
                "enabled": bool(enabled),
                "toggleable": False,
                "undeclared": False,
            }
        )
        counts["plugins"] += 1

    for rel, full in _walk_asset_files(pkg_dir):
        if full.suffix.lower() != ".asi":
            continue
        if rel.casefold() in seen_plugins:
            continue
        seen_plugins.add(rel.casefold())
        children.append(
            {
                "name": full.name,
                "relative": rel,
                "category": "plugin",
                "sub_category": "plugins",
                "badge": "ASI",
                "size": _safe_size(full),
                "path": str(_absolute(full)),
                "enabled": False,
                "toggleable": False,
                "undeclared": True,
                "warning": "Undeclared in vise.mod.json plugins list (not loaded by VISE)",
            }
        )
        counts["plugins"] += 1

    # 3. Stream (stream/** and stream/.disabled/**)
    stream_dir = pkg_dir / "stream"
    stream_children: list[dict[str, Any]] = []
    for base, sub_enabled in ((stream_dir, True), (stream_dir / DISABLED_DIR_NAME, False)):
        for rel, full in _walk_asset_files(base):
            ext = full.suffix.lower()
            if not ext or ext in _STREAM_IGNORED_EXTENSIONS:
                continue
            cat = _classify_stream_ext(ext)
            stream_children.append(
                {
                    "name": full.name,
                    "relative": rel,
                    "category": cat,
                    "sub_category": "stream",
                    "badge": _STREAM_BADGE_MAP[cat],
                    "size": _safe_size(full),
                    "path": str(_absolute(full)),
                    "enabled": sub_enabled,
                    "toggleable": True,
                }
            )
            counts[_STREAM_COUNT_KEY_MAP[cat]] += 1
    stream_children.sort(key=lambda c: c["relative"].lower())
    children.extend(stream_children)

    # 4. Textures (textures/**/*.dgtex and textures/.disabled/**/*.dgtex)
    tex_dir = pkg_dir / "textures"
    tex_children: list[dict[str, Any]] = []
    for base, sub_enabled in ((tex_dir, True), (tex_dir / DISABLED_DIR_NAME, False)):
        for rel, full in _walk_asset_files(base):
            if full.suffix.lower() not in TEXTURE_EXTENSIONS:
                continue
            tex_children.append(
                {
                    "name": full.name,
                    "relative": rel,
                    "category": "texture",
                    "sub_category": "textures",
                    "badge": "TEXTURE",
                    "size": _safe_size(full),
                    "path": str(_absolute(full)),
                    "enabled": sub_enabled,
                    "toggleable": True,
                }
            )
            counts["textures"] += 1
    tex_children.sort(key=lambda c: c["relative"].lower())
    children.extend(tex_children)

    # 5. Patches (patches/**/*.vpatch.json and patches/.disabled/**/*.vpatch.json)
    patch_dir = pkg_dir / "patches"
    patch_children: list[dict[str, Any]] = []
    for base, sub_enabled in ((patch_dir, True), (patch_dir / DISABLED_DIR_NAME, False)):
        for rel, full in _walk_asset_files(base):
            if not full.name.lower().endswith(".vpatch.json"):
                continue
            patch_children.append(
                {
                    "name": full.name,
                    "relative": rel,
                    "category": "patch",
                    "sub_category": "patches",
                    "badge": "PATCH",
                    "size": _safe_size(full),
                    "path": str(_absolute(full)),
                    "enabled": sub_enabled,
                    "toggleable": True,
                }
            )
            counts["patches"] += 1
    patch_children.sort(key=lambda c: c["relative"].lower())
    children.extend(patch_children)

    # 6. Overrides (overrides/<mount>/** and overrides/.disabled/<mount>/**)
    ov_dir = pkg_dir / "overrides"
    ov_children: list[dict[str, Any]] = []
    for base, sub_enabled in ((ov_dir, True), (ov_dir / DISABLED_DIR_NAME, False)):
        for rel, full in _walk_asset_files(base):
            if len(rel.split("/")) < 2:
                continue
            low_name = full.name.lower()
            if low_name.endswith(".vpatch.json") or low_name.endswith(".asi") or low_name == "vicehook.dll":
                continue
            ov_children.append(
                {
                    "name": full.name,
                    "relative": rel,
                    "category": "override",
                    "sub_category": "overrides",
                    "badge": "VFS",
                    "size": _safe_size(full),
                    "path": str(_absolute(full)),
                    "enabled": sub_enabled,
                    "toggleable": True,
                }
            )
            counts["overrides"] += 1
    ov_children.sort(key=lambda c: c["relative"].lower())
    children.extend(ov_children)

    # 7. Assets (assets/**)
    assets_dir = pkg_dir / "assets"
    for rel, full in _walk_asset_files(assets_dir):
        children.append(
            {
                "name": full.name,
                "relative": f"assets/{rel}",
                "category": "asset",
                "sub_category": "assets",
                "badge": "ASSET",
                "size": _safe_size(full),
                "path": str(_absolute(full)),
                "enabled": bool(enabled),
                "toggleable": False,
            }
        )
        counts["assets"] += 1

    counts["total"] = len(children)
    result["children"] = children
    return result


def toggle_package_subitem(
    runner_dir: Path,
    pkg_id: str,
    sub_category: str,
    sub_relative: str,
    enabled: bool,
) -> dict[str, Any]:
    """Enable or disable one toggleable asset inside a VISE package.

    Supports ``stream``, ``textures``, ``patches``, and ``overrides`` on either
    an active (``packages/<id>/``) or disabled (``packages/.disabled/<id>/``)
    package directory.
    """
    root = Path(runner_dir)
    pkg_parts = _validate_relative_asset_path(pkg_id, "package")
    if len(pkg_parts) != 1:
        raise ModToggleError("Package sub-item toggle expects a single package directory id.")
    pkg_name = pkg_parts[0]

    sub_cat = (sub_category or "").strip().lower()
    if sub_cat not in _PACKAGE_TOGGLE_SUBCATS:
        raise ModToggleError(
            f"Unsupported package sub-category {sub_category!r} "
            "(only stream, textures, patches, and overrides can be toggled individually)."
        )

    rel_parts = _validate_relative_asset_path(sub_relative, sub_cat)
    if sub_cat == "overrides" and len(rel_parts) < 2:
        raise ModToggleError(f"Invalid package override path: {sub_relative!r}")
    if sub_cat == "textures" and not rel_parts[-1].lower().endswith(TEXTURE_EXTENSIONS):
        raise ModToggleError(f"Invalid package texture path: {sub_relative!r}")
    if sub_cat == "patches" and not rel_parts[-1].lower().endswith(".vpatch.json"):
        raise ModToggleError(f"Invalid package patch path: {sub_relative!r}")

    packages_base = root / "packages"
    disabled_packages = packages_base / DISABLED_DIR_NAME
    _check_toggle_dirs(packages_base, disabled_packages, "package")

    active_pkg = packages_base / pkg_name
    disabled_pkg = disabled_packages / pkg_name
    if _is_reparse(active_pkg) or _is_reparse(disabled_pkg):
        raise ModToggleError(f"Refusing to operate on symlinked package '{pkg_name}'.")
    if active_pkg.is_dir():
        pkg_root = active_pkg
        pkg_enabled = True
    elif disabled_pkg.is_dir():
        pkg_root = disabled_pkg
        pkg_enabled = False
    else:
        raise ModToggleError(f"Package '{pkg_name}' was not found.")

    sub_root = pkg_root / sub_cat
    sub_disabled = sub_root / DISABLED_DIR_NAME
    _check_toggle_dirs(sub_root, sub_disabled, sub_cat)

    want_enabled = bool(enabled)
    src_root, dst_root = (sub_disabled, sub_root) if want_enabled else (sub_root, sub_disabled)
    _check_no_reparse_chain(src_root, rel_parts, sub_cat)
    _check_no_reparse_chain(dst_root, rel_parts, sub_cat)

    src = src_root.joinpath(*rel_parts)
    dst = dst_root.joinpath(*rel_parts)
    if _is_reparse(src):
        raise ModToggleError(f"Refusing to move symlinked package item: '{src}'")
    if not src.is_file():
        raise ModToggleError(
            f"Package item '{sub_cat}/{'/'.join(rel_parts)}' was not found in '{src_root}'."
        )
    if dst.exists() or _is_reparse(dst):
        raise ModToggleError(f"Destination already exists: '{dst}'")

    try:
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.move(str(src), str(dst))
        _prune_empty_parents(src.parent, sub_root)
    except OSError as exc:
        raise ModToggleError(
            f"Failed to toggle package item '{sub_cat}/{'/'.join(rel_parts)}': {exc}"
        ) from exc

    rel_posix = "/".join(rel_parts)
    return {
        "pkg_id": pkg_name,
        "pkg_enabled": pkg_enabled,
        "sub_category": sub_cat,
        "relative": rel_posix,
        "name": dst.name,
        "path": str(_absolute(dst)),
        "enabled": want_enabled,
        "size": _safe_size(dst),
    }


def _resolve_asset_target(
    root: Path,
    category: str,
    relative: str,
) -> tuple[str, tuple[str, ...], Path, bool, str]:
    cat = (category or "").strip().lower()
    parts = _validate_relative_asset_path(relative, cat or "asset")

    if cat in ("model", "anim", "stream"):
        base_dir = root / "mods" / "stream"
        is_dir_asset = False
        detail = "mods/stream"
    elif cat == "texture":
        if parts[-1].lower().endswith(".dgtex"):
            base_dir = root / "mods" / "textures"
            detail = "mods/textures"
        else:
            base_dir = root / "mods" / "stream"
            detail = "mods/stream"
        is_dir_asset = False
    elif cat == "package":
        if len(parts) != 1:
            raise ModToggleError("Package toggle expects a single package directory id.")
        base_dir = root / "packages"
        is_dir_asset = True
        detail = "packages/"
    elif cat == "override":
        if len(parts) < 2 or parts[0].lower() in _RESERVED_MODS_SUBDIRS:
            raise ModToggleError(f"Invalid override path: {relative!r}")
        base_dir = root / "mods"
        is_dir_asset = False
        detail = f"{parts[0]}:/"
    else:
        raise ModToggleError(f"Unsupported asset category: {category!r}")
    return cat, parts, base_dir, is_dir_asset, detail


def toggle_asset(runner_dir: Path, category: str, relative: str, enabled: bool) -> AssetItem:
    """Enable or disable a model, texture, package, or loose VFS override."""
    root = Path(runner_dir)
    cat, parts, base_dir, is_dir_asset, detail = _resolve_asset_target(root, category, relative)

    disabled_dir = base_dir / DISABLED_DIR_NAME
    src_root, dst_root = (disabled_dir, base_dir) if enabled else (base_dir, disabled_dir)
    _check_toggle_dirs(src_root, dst_root, cat)
    _check_no_reparse_chain(src_root, parts, cat)
    _check_no_reparse_chain(dst_root, parts, cat)

    src = src_root.joinpath(*parts)
    dst = dst_root.joinpath(*parts)
    if _is_reparse(src):
        raise ModToggleError(f"Refusing to move symlinked asset: '{src}'")
    if is_dir_asset:
        if not src.is_dir():
            raise ModToggleError(f"Package '{parts[0]}' was not found in '{src_root}'")
    else:
        if not src.is_file():
            raise ModToggleError(f"Asset '{'/'.join(parts)}' was not found in '{src_root}'")
    if dst.exists() or _is_reparse(dst):
        raise ModToggleError(f"Destination already exists: '{dst}'")

    try:
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.move(str(src), str(dst))
        _prune_empty_parents(src.parent, src_root)
    except OSError as exc:
        raise ModToggleError(f"Failed to move asset '{'/'.join(parts)}': {exc}") from exc

    rel_posix = "/".join(parts)
    size = _dir_size(dst) if is_dir_asset else _safe_size(dst)
    return AssetItem(
        name=parts[0] if is_dir_asset else rel_posix,
        category=cat,
        path=_absolute(dst),
        relative=rel_posix,
        enabled=bool(enabled),
        size=size,
        detail=detail,
        toggleable=True,
    )


def toggle_asset_group(
    runner_dir: Path,
    items: Sequence[tuple[str, str]],
    enabled: bool,
) -> list[AssetItem]:
    """Validate and atomically toggle a group of assets to ``enabled``.

    All items are validated upfront before any filesystem move occurs. Items
    already in the requested ``enabled`` state are left untouched (allowing a
    mixed tri-state folder group to cleanly enable all or disable all). If any
    move fails midway, previously moved items are rolled back.
    """
    root = Path(runner_dir)
    want_enabled = bool(enabled)
    if not items:
        raise ModToggleError("No assets provided for group toggle.")

    plan: list[dict[str, Any]] = []
    seen: set[tuple[str, str]] = set()
    for raw_item in items:
        if not isinstance(raw_item, (tuple, list)) or len(raw_item) != 2:
            raise ModToggleError(f"Invalid asset group item: {raw_item!r}")
        raw_cat, raw_rel = raw_item
        cat, parts, base_dir, is_dir_asset, detail = _resolve_asset_target(root, raw_cat, raw_rel)
        rel_posix = "/".join(parts)
        dedup_key = (cat, rel_posix.casefold())
        if dedup_key in seen:
            continue
        seen.add(dedup_key)

        disabled_dir = base_dir / DISABLED_DIR_NAME
        _check_toggle_dirs(base_dir, disabled_dir, cat)
        _check_no_reparse_chain(base_dir, parts, cat)
        _check_no_reparse_chain(disabled_dir, parts, cat)

        active_path = base_dir.joinpath(*parts)
        disabled_path = disabled_dir.joinpath(*parts)
        if _is_reparse(active_path) or _is_reparse(disabled_path):
            raise ModToggleError(f"Refusing to move symlinked asset: '{rel_posix}'")

        active_ok = active_path.is_dir() if is_dir_asset else active_path.is_file()
        disabled_ok = disabled_path.is_dir() if is_dir_asset else disabled_path.is_file()
        if active_ok and disabled_ok:
            raise ModToggleError(
                f"Cannot toggle asset '{rel_posix}': exists in both active and disabled folders."
            )
        if not active_ok and not disabled_ok:
            raise ModToggleError(f"Asset '{rel_posix}' was not found.")

        already_in_state = (want_enabled and active_ok) or (not want_enabled and disabled_ok)
        src_root, dst_root = (disabled_dir, base_dir) if want_enabled else (base_dir, disabled_dir)
        src = disabled_path if want_enabled else active_path
        dst = active_path if want_enabled else disabled_path
        if not already_in_state and (dst.exists() or _is_reparse(dst)):
            raise ModToggleError(f"Destination already exists: '{dst}'")

        plan.append(
            {
                "cat": cat,
                "parts": parts,
                "rel": rel_posix,
                "is_dir": is_dir_asset,
                "detail": detail,
                "already": already_in_state,
                "src_root": src_root,
                "dst_root": dst_root,
                "src": src,
                "dst": dst,
            }
        )

    completed: list[tuple[Path, Path, Path]] = []
    try:
        for entry in plan:
            if entry["already"]:
                continue
            src = entry["src"]
            dst = entry["dst"]
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.move(str(src), str(dst))
            completed.append((src, dst, entry["dst_root"]))
            _prune_empty_parents(src.parent, entry["src_root"])
    except OSError as exc:
        for orig_src, moved_dst, moved_dst_root in reversed(completed):
            try:
                orig_src.parent.mkdir(parents=True, exist_ok=True)
                shutil.move(str(moved_dst), str(orig_src))
                _prune_empty_parents(moved_dst.parent, moved_dst_root)
            except OSError:
                pass
        raise ModToggleError(f"Failed to toggle asset group: {exc}") from exc

    results: list[AssetItem] = []
    for entry in plan:
        final_path: Path = entry["dst"]
        size = _dir_size(final_path) if entry["is_dir"] else _safe_size(final_path)
        results.append(
            AssetItem(
                name=entry["parts"][0] if entry["is_dir"] else entry["rel"],
                category=entry["cat"],
                path=_absolute(final_path),
                relative=entry["rel"],
                enabled=want_enabled,
                size=size,
                detail=entry["detail"],
                toggleable=True,
            )
        )
    return results


def _loose_asset_bucket_key(asset: AssetItem) -> str | None:
    """Return the logical folder-group key for a loose asset, matching app.js looseFolderMeta."""
    rel = str(asset.relative or "").replace("\\", "/")
    parts = [p for p in rel.split("/") if p]
    if asset.category == "override":
        if len(parts) < 3:
            return None
        return f"override:{parts[0].lower()}/{parts[1].lower()}"
    if asset.detail == "mods/stream":
        if len(parts) < 2:
            return None
        if parts[0].lower() == "addon" and len(parts) >= 3:
            return f"mods/stream/addon/{parts[1].lower()}"
        return f"mods/stream/{parts[0].lower()}"
    if asset.detail == "mods/textures":
        if len(parts) < 2:
            return None
        return f"mods/textures/{parts[0].lower()}"
    return None


def count_grouped_loose_assets(assets: Sequence[AssetItem]) -> int:
    """Count logical loose-asset items (folder groups collapsed to 1, excluding packages)."""
    buckets: set[str] = set()
    standalone = 0
    for asset in assets:
        if asset.category == "package":
            continue
        key = _loose_asset_bucket_key(asset)
        if key is None:
            standalone += 1
        else:
            buckets.add(key)
    return len(buckets) + standalone


def summarize_existing_mods(runner_dir: Path) -> dict[str, int]:
    """Return read-only counts of all existing user mods, scripts, models, and assets."""
    root = Path(runner_dir)
    counts = {
        "user_plugins": 0,
        "scripts": 0,
        "models": 0,
        "textures": 0,
        "anims": 0,
        "stream": 0,
        "packages": 0,
        "overrides": 0,
        "grouped_loose_assets": 0,
        "patches": 0,
        "legacy_mods_asi": 0,
        "total": 0,
        "grouped_total": 0,
    }
    if not root.is_dir():
        return counts

    plugins = list_plugins(root)
    counts["user_plugins"] = sum(1 for p in plugins if p.name.lower() not in _CORE_PLUGIN_NAMES)
    counts["scripts"] = len(list_scripts(root))

    assets = list_assets(root)
    for asset in assets:
        if asset.category == "model":
            counts["models"] += 1
        elif asset.category == "texture":
            counts["textures"] += 1
        elif asset.category == "anim":
            counts["anims"] += 1
        elif asset.category == "stream":
            counts["stream"] += 1
        elif asset.category == "package":
            counts["packages"] += 1
        elif asset.category == "override":
            counts["overrides"] += 1
    counts["grouped_loose_assets"] = count_grouped_loose_assets(assets)

    patches_dir = root / "mods" / "patches"
    if patches_dir.is_dir() and not _is_reparse(patches_dir):
        counts["patches"] = sum(
            1 for _rel, p in _walk_asset_files(patches_dir) if p.name.lower().endswith(".vpatch.json")
        )

    mods_dir = root / "mods"
    if mods_dir.is_dir() and not _is_reparse(mods_dir):
        for entry in _list_files(mods_dir, PLUGIN_EXTENSIONS):
            low = entry.name.lower()
            if low != "bogdymenu.asi" and not low.startswith("vise-"):
                counts["legacy_mods_asi"] += 1

    counts["total"] = (
        counts["user_plugins"]
        + counts["scripts"]
        + counts["models"]
        + counts["textures"]
        + counts["anims"]
        + counts["stream"]
        + counts["packages"]
        + counts["overrides"]
        + counts["patches"]
        + counts["legacy_mods_asi"]
    )
    counts["grouped_total"] = (
        counts["user_plugins"]
        + counts["scripts"]
        + counts["packages"]
        + counts["grouped_loose_assets"]
        + counts["patches"]
        + counts["legacy_mods_asi"]
    )
    return counts


def is_proxy_enabled(runner_dir: Path) -> bool:
    """True when ``xinput1_4.dll`` is active and no ``xinput1_4.dll.off`` lingers."""
    runner_dir = Path(runner_dir)
    return (runner_dir / PROXY_NAME).is_file() and not (
        runner_dir / PROXY_DISABLED_NAME
    ).exists()


def set_proxy_enabled(runner_dir: Path, enabled: bool) -> bool:
    """Enable or disable the VISE proxy and return the resulting enabled state.

    Disabling renames ``xinput1_4.dll`` to ``xinput1_4.dll.off``; enabling
    renames it back and refuses to clobber an existing ``xinput1_4.dll``.
    """
    runner_dir = Path(runner_dir)
    active = runner_dir / PROXY_NAME
    disabled = runner_dir / PROXY_DISABLED_NAME
    if not runner_dir.is_dir():
        raise ModToggleError(f"Runner directory does not exist: '{runner_dir}'")

    for candidate in (active, disabled):
        if candidate.is_symlink():
            raise ModToggleError(
                f"Refusing to toggle symlinked proxy file: '{candidate}'"
            )
        if candidate.exists() and not candidate.is_file():
            raise ModToggleError(
                f"Proxy path is not a regular file: '{candidate}'"
            )

    if enabled:
        if active.exists() and disabled.exists():
            raise ModToggleError(
                "Both xinput1_4.dll and xinput1_4.dll.off exist; "
                "refusing to clobber xinput1_4.dll"
            )
        if active.is_file():
            return True
        if not disabled.is_file():
            raise ModToggleError(
                f"No {PROXY_DISABLED_NAME} found in '{runner_dir}' to enable VISE"
            )
        try:
            os.rename(disabled, active)
        except OSError as exc:
            raise ModToggleError(f"Failed to enable VISE proxy: {exc}") from exc
        return is_proxy_enabled(runner_dir)

    if active.exists() and disabled.exists():
        raise ModToggleError(
            "Both xinput1_4.dll and xinput1_4.dll.off exist; "
            "refusing to overwrite xinput1_4.dll.off"
        )
    if disabled.exists() and not active.exists():
        return False
    if not active.is_file():
        raise ModToggleError(
            f"No {PROXY_NAME} found in '{runner_dir}' to disable VISE"
        )
    try:
        os.rename(active, disabled)
    except OSError as exc:
        raise ModToggleError(f"Failed to disable VISE proxy: {exc}") from exc
    return is_proxy_enabled(runner_dir)


def _is_protected_runtime_name(filename: str) -> bool:
    """True for VISE core runtime files and foreign ASI loaders."""
    low = filename.lower()
    if low in _PROTECTED_CORE_NAMES:
        return True
    if low.startswith("scripthook") and low.endswith(".dll"):
        return True
    return False


def _is_blocked_executable_name(filename: str) -> bool:
    """True for dangerous executable / script extensions refused everywhere."""
    return Path(filename.lower()).suffix in _BLOCKED_EXECUTABLE_EXTENSIONS


def _is_doc_filename(filename: str) -> bool:
    """True for README/LICENSE/CHANGELOG/NOTICE/AUTHORS documentation files."""
    low = filename.lower()
    p = Path(low)
    ext = p.suffix
    if ext not in _SKIP_DOC_EXTS:
        return False
    stem = p.stem if ext else low
    for prefix in _SKIP_DOC_STEMS:
        if stem == prefix or stem.startswith((f"{prefix}-", f"{prefix}_", f"{prefix}.")):
            return True
    return False


def _is_always_skipped_entry(parts: tuple[str, ...]) -> bool:
    """True for OS junk, VCS files, docs, source files, and build artifacts at any depth."""
    for seg in parts[:-1]:
        if seg.lower() in _SKIP_JUNK_DIRS:
            return True
    leaf = parts[-1]
    low = leaf.lower()
    if low.startswith("._") or low in _SKIP_EXACT_NAMES:
        return True
    if _is_doc_filename(leaf):
        return True
    if Path(low).suffix in _SKIP_DEV_EXTENSIONS:
        return True
    return False


def _validate_zip_rel(
    name: str,
    *,
    error_cls: type[ViseManagerError] = ModToggleError,
) -> tuple[str, ...]:
    if not name or "\x00" in name or "\\" in name or name.startswith("/"):
        raise error_cls(f"Unsafe archive entry: {name!r}")
    if len(name) >= 2 and name[1] == ":" and name[0].isalpha():
        raise error_cls(f"Unsafe archive entry (drive letter): {name!r}")
    parts: list[str] = []
    for part in name.split("/"):
        if part in ("", "."):
            continue
        if part == ".." or ":" in part:
            raise error_cls(f"Unsafe archive entry (traversal): {name!r}")
        if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in part):
            raise error_cls(f"Unsafe archive entry (control char): {name!r}")
        parts.append(part)
    if not parts:
        raise error_cls(f"Unsafe archive entry: {name!r}")
    return tuple(parts)


def _validate_archive_parts(
    name: str,
    *,
    error_cls: type[ViseManagerError] = ModToggleError,
) -> tuple[str, ...]:
    """Validate an archive or ledger path segment-by-segment for Windows/POSIX safety."""
    parts = _validate_zip_rel(name, error_cls=error_cls)
    for part in parts:
        stem = part.split(".", 1)[0].lower()
        reserved = (
            os.path.isreserved(part)
            if hasattr(os.path, "isreserved")
            else PureWindowsPath(part).is_reserved()
        )
        if (
            part.endswith((" ", "."))
            or reserved
            or part.lower() in _WINDOWS_RESERVED_NAMES
            or stem in _WINDOWS_RESERVED_NAMES
            or re.search(r'[<>?"*|~]', part)
        ):
            raise error_cls(f"Unsafe package path: {name}")
    return parts


def _route_single_mod_name(
    filename: str,
    *,
    error_cls: type[ViseManagerError] = ModToggleError,
) -> Path | None:
    low = filename.lower()
    if _is_protected_runtime_name(filename):
        raise error_cls(f"Refusing to overwrite protected VISE runtime file: {filename}")
    if _is_blocked_executable_name(filename):
        raise error_cls(f"Blocked executable file is not allowed: {filename}")
    if low.endswith(".asi"):
        return Path("plugins") / filename
    if low.endswith(".luau"):
        return Path("scripts") / filename
    if low.endswith(".dgtex"):
        return Path("mods") / "textures" / filename
    if low.endswith(".vpatch.json"):
        return Path("mods") / "patches" / filename
    ext = Path(low).suffix
    if ext in STREAM_EXTENSIONS:
        return Path("mods") / "stream" / filename
    return None


def _validate_routed_dest(
    dest: str,
    *,
    allow_disabled: bool = False,
    error_cls: type[ViseManagerError] = ModToggleError,
) -> Path:
    """Validate a canonical runner-relative destination path."""
    parts = _validate_archive_parts(dest, error_cls=error_cls)
    leaf = parts[-1]
    if _is_protected_runtime_name(leaf):
        raise error_cls(f"Protected runtime file is not allowed: {dest}")
    if _is_blocked_executable_name(leaf):
        raise error_cls(f"Blocked executable file is not allowed: {dest}")
    if not allow_disabled and any(p.lower() == DISABLED_DIR_NAME for p in parts):
        raise error_cls(f"Packages cannot manage disabled files directly: {dest}")
    if len(parts) < 2:
        raise error_cls(f"Unsupported mod destination: {dest}")
    top = parts[0]
    if top in ("plugins", "scripts", "mods"):
        return Path(*parts)
    if top == "packages" and len(parts) >= 3:
        if parts[1] == DISABLED_DIR_NAME:
            if allow_disabled and len(parts) >= 4 and _is_valid_package_id(parts[2]):
                return Path(*parts)
            raise error_cls(f"Unsupported mod destination: {dest}")
        if _is_valid_package_id(parts[1]):
            return Path(*parts)
    raise error_cls(f"Unsupported mod destination: {dest}")


@dataclass(frozen=True)
class PlannedModEntry:
    """One destination file produced by ``plan_mod_archive``."""

    dest: str
    info: zipfile.ZipInfo | None = None
    content: bytes | None = None
    is_metadata_only: bool = False


@dataclass
class ModArchivePlan:
    """Validated destination plan and skipped non-runtime files for a mod ZIP."""

    entries: list[PlannedModEntry]
    skipped_files: list[str]
    skipped_protected: list[str]


def _strip_leading_dir(parts: tuple[str, ...], dirname: str) -> tuple[str, ...]:
    if len(parts) >= 2 and parts[0].lower() == dirname:
        return parts[1:]
    return parts


def _stream_subpath(parts: tuple[str, ...]) -> Path:
    """Preserve an immediate ``addon/`` parent directory for streamed assets."""
    clean = _strip_leading_dir(parts, "stream")
    if len(clean) >= 2 and clean[-2].lower() == "addon":
        return Path("addon") / clean[-1]
    return Path(*clean)


def _is_direct_mod_file(filename: str) -> bool:
    low = filename.lower()
    if low.endswith((".asi", ".luau", ".dgtex", ".vpatch.json")):
        return True
    return Path(low).suffix in STREAM_EXTENSIONS


def plan_mod_archive(
    archive: zipfile.ZipFile,
    archive_name: str,
    *,
    max_entries: int = MAX_MOD_ARCHIVE_ENTRIES,
    max_bytes: int = MAX_MOD_ARCHIVE_BYTES,
    error_cls: type[ViseManagerError] = ModToggleError,
) -> ModArchivePlan:
    """Inspect a mod ZIP archive and build a validated runner-relative install plan.

    Shared between local installs (``install_mod_file``) and Hub installs
    (``hub.install``) so both handle all real-world mod layouts identically:
    1. Unified VISE package (``vise.mod.json`` / ``vise-package.json`` or ``packages/<id>/``)
    2. Standard VISE structured archive (``plugins/``, ``scripts/``, ``mods/``, ``packages/``)
       with smart ViceHook ``mods/*.asi`` (+ same-stem config) -> ``plugins/`` migration
    3. Launcher wrapper folders (``Larp/mods/...``, ``VODKA/mods/...``, ``ViceHook/mods/...``,
       or any single outer directory)
    4. XML preset packs (``preset.json`` -> ``mods/patches/<slug>/``)
    5. Flat / loose-file archives (``.asi`` + companion configs/subfolders -> ``plugins/``,
       ``.luau`` + ``lib/``/assets, multi-file stream/texture/patch grouping)
    """
    raw_infos = archive.infolist()
    if len(raw_infos) > max_entries or sum(e.file_size for e in raw_infos) > max_bytes:
        raise error_cls("Archive exceeds installation limits.")

    skipped_files: list[str] = []
    skipped_protected: list[str] = []
    kept: list[tuple[zipfile.ZipInfo, str, tuple[str, ...]]] = []

    # Step 1: Hard security scan + universal skip rules (docs, dev files, OS junk, protected core).
    for info in raw_infos:
        orig = info.orig_filename
        parts = _validate_archive_parts(orig, error_cls=error_cls)
        mode = (info.external_attr >> 16) & 0xFFFF
        if stat.S_ISLNK(mode):
            raise error_cls(f"Archive links are unsupported: {orig!r}")
        if any(p.lower() == DISABLED_DIR_NAME for p in parts):
            raise error_cls("Packages cannot manage disabled files directly.")
        if info.is_dir() or orig.endswith("/"):
            continue
        leaf = parts[-1]
        if _is_blocked_executable_name(leaf):
            raise error_cls(f"Blocked executable file is not allowed in mod archive: {orig}")
        orig_posix = "/".join(parts)
        if _is_protected_runtime_name(leaf):
            skipped_files.append(orig_posix)
            skipped_protected.append(orig_posix)
            continue
        if _is_always_skipped_entry(parts):
            skipped_files.append(orig_posix)
            continue
        kept.append((info, orig_posix, parts))

    # Step 2: Strip wrapper directories (single outer dir, Larp/, VODKA/, ViceHook/, etc.)
    # while skipping stray root-level .txt documentation files at each unwrapped level.
    preserved_outer = _KNOWN_ROOTS | _PACKAGE_ASSET_DIRS | {"addon"}
    logical = list(kept)
    wrapper_name: str | None = None

    while logical:
        # Root-level .txt files are never runtime files at the runner/package root.
        next_logical: list[tuple[zipfile.ZipInfo, str, tuple[str, ...]]] = []
        dropped_txt = False
        for item in logical:
            _info, orig_posix, parts = item
            if len(parts) == 1 and parts[0].lower().endswith(".txt"):
                skipped_files.append(orig_posix)
                dropped_txt = True
            else:
                next_logical.append(item)
        logical = next_logical
        if not logical:
            break

        tops = {parts[0] for _info, _orig, parts in logical}
        if len(tops) == 1 and all(len(parts) > 1 for _info, _orig, parts in logical):
            top = next(iter(tops))
            if top.lower() not in preserved_outer:
                if wrapper_name is None and top.lower() not in _LAUNCHER_WRAPPER_DIRS:
                    wrapper_name = top
                logical = [(info, orig_posix, parts[1:]) for info, orig_posix, parts in logical]
                continue

        # Handle launcher wrapper folder (e.g. Larp/mods/Foo.asi) alongside stray root non-mod files.
        top_files_now = {parts[0].lower() for _info, _orig, parts in logical if len(parts) == 1}
        top_dirs_now = {parts[0].lower() for _info, _orig, parts in logical if len(parts) > 1}
        if (
            not (top_dirs_now & _KNOWN_ROOTS)
            and "vise.mod.json" not in top_files_now
            and "vise-package.json" not in top_files_now
            and "preset.json" not in top_files_now
        ):
            launcher_candidates = [
                d
                for d in top_dirs_now
                if d in _LAUNCHER_WRAPPER_DIRS
                and any(
                    len(parts) >= 2
                    and parts[0].lower() == d
                    and (
                        (len(parts) > 2 and parts[1].lower() in _KNOWN_ROOTS)
                        or (len(parts) == 2 and parts[1].lower() in ("vise.mod.json", "vise-package.json"))
                    )
                    for _info, _orig, parts in logical
                )
            ]
            if len(launcher_candidates) == 1:
                wrap_dir = launcher_candidates[0]
                outside = [item for item in logical if item[2][0].lower() != wrap_dir]
                if not any(_is_direct_mod_file(parts[-1]) for _info, _orig, parts in outside):
                    for _info, orig_posix, _parts in outside:
                        skipped_files.append(orig_posix)
                    logical = [
                        (info, orig_posix, parts[1:])
                        for info, orig_posix, parts in logical
                        if parts[0].lower() == wrap_dir
                    ]
                    continue

        if not dropped_txt:
            break

    top_files = {parts[0].lower() for _info, _orig, parts in logical if len(parts) == 1}
    top_dirs = {parts[0].lower() for _info, _orig, parts in logical if len(parts) > 1}
    archive_stem = Path(archive_name).stem
    slug = _sanitize_package_id(archive_stem, replace_sep="-", fallback="mod")

    planned: list[PlannedModEntry] = []

    def add_entry(
        dest_path: Path | str,
        info: zipfile.ZipInfo | None = None,
        *,
        content: bytes | None = None,
        is_metadata_only: bool = False,
    ) -> None:
        dest_str = dest_path.as_posix() if isinstance(dest_path, Path) else str(dest_path)
        _validate_routed_dest(dest_str, allow_disabled=False, error_cls=error_cls)
        planned.append(
            PlannedModEntry(
                dest=dest_str,
                info=info,
                content=content,
                is_metadata_only=is_metadata_only,
            )
        )

    # Step 3: Layout detection and routing.
    if "vise.mod.json" in top_files or "vise-package.json" in top_files:
        # Layout 1: Unified VISE Package with manifest at logical root.
        fallback_id = _sanitize_package_id(
            wrapper_name or archive_stem,
            replace_sep="-",
            fallback="mod",
        )
        pkg_id = fallback_id
        for info, _orig, parts in logical:
            if len(parts) == 1 and parts[0].lower() in ("vise.mod.json", "vise-package.json"):
                try:
                    meta = json.loads(archive.read(info).decode("utf-8-sig"))
                    raw_id = meta.get("id") if isinstance(meta, dict) else None
                    if isinstance(raw_id, str) and raw_id.strip():
                        pkg_id = _sanitize_package_id(raw_id, fallback=fallback_id)
                except (OSError, ValueError, UnicodeDecodeError):
                    pass
                break
        for info, _orig, parts in logical:
            is_meta = len(parts) == 1 and parts[0].lower() in ("vise.mod.json", "vise-package.json")
            add_entry(Path("packages") / pkg_id / Path(*parts), info, is_metadata_only=is_meta)

    elif "preset.json" in top_files:
        # Layout 4: XML Preset Pack -> mods/patches/<slug>/**
        for info, _orig, parts in logical:
            is_meta = len(parts) == 1 and parts[0].lower() == "preset.json"
            add_entry(Path("mods") / "patches" / slug / Path(*parts), info, is_metadata_only=is_meta)

    elif top_dirs & _KNOWN_ROOTS:
        # Layout 2: Standard VISE structured archive (plugins/, scripts/, mods/, packages/)
        # with automatic ViceHook mods/*.asi (+ same-stem config) -> plugins/ migration.
        mods_asi_stems = {
            Path(parts[1]).stem.lower()
            for _info, _orig, parts in logical
            if len(parts) == 2
            and parts[0].lower() == "mods"
            and parts[1].lower().endswith(".asi")
        }
        root_asi_present = any(
            len(parts) == 1 and parts[0].lower().endswith(".asi")
            for _info, _orig, parts in logical
        )
        for info, orig_posix, parts in logical:
            first = parts[0].lower()
            if len(parts) >= 2 and first in ("plugins", "scripts"):
                add_entry(Path(first, *parts[1:]), info)
            elif len(parts) >= 2 and first == "mods":
                if len(parts) == 2 and parts[1].lower().endswith(".asi"):
                    add_entry(Path("plugins") / parts[1], info)
                elif (
                    len(parts) == 2
                    and Path(parts[1]).stem.lower() in mods_asi_stems
                    and Path(parts[1].lower()).suffix in _COMPANION_CONFIG_EXTENSIONS
                ):
                    add_entry(Path("plugins") / parts[1], info)
                else:
                    sub = parts[1].lower() if parts[1].lower() in ("stream", "textures", "patches") else parts[1]
                    add_entry(Path("mods", sub, *parts[2:]), info)
            elif len(parts) >= 3 and first == "packages":
                is_meta = len(parts) == 3 and parts[2].lower() in ("vise.mod.json", "vise-package.json")
                add_entry(Path("packages", *parts[1:]), info, is_metadata_only=is_meta)
            elif len(parts) == 1:
                routed = _route_single_mod_name(parts[0], error_cls=error_cls)
                if routed is not None:
                    add_entry(routed, info)
                elif root_asi_present and Path(parts[0].lower()).suffix in _COMPANION_CONFIG_EXTENSIONS:
                    add_entry(Path("plugins") / parts[0], info)
                else:
                    skipped_files.append(orig_posix)
            elif len(parts) >= 2 and first in ("stream", "textures", "patches"):
                add_entry(Path("mods", first, *parts[1:]), info)
            elif len(parts) >= 3 and first == "overrides":
                add_entry(Path("mods", *parts[1:]), info)
            else:
                skipped_files.append(orig_posix)

    else:
        # Layout 5 (and auto-wrapped asset/script packages): Flat / Loose-file archives.
        asi_entries = [
            item for item in logical if item[2][-1].lower().endswith(".asi")
        ]
        luau_entries = [
            item for item in logical if item[2][-1].lower().endswith(".luau")
        ]
        stream_entries = [
            item for item in logical if Path(item[2][-1].lower()).suffix in STREAM_EXTENSIONS
        ]
        tex_entries = [
            item for item in logical if item[2][-1].lower().endswith(TEXTURE_EXTENSIONS)
        ]
        patch_entries = [
            item for item in logical if item[2][-1].lower().endswith(".vpatch.json")
        ]
        has_asi = bool(asi_entries)
        has_luau = bool(luau_entries)
        asset_type_count = sum(bool(b) for b in (stream_entries, tex_entries, patch_entries))

        if (not has_asi and (top_dirs & _PACKAGE_ASSET_DIRS)) or (
            not has_asi and not has_luau and asset_type_count >= 2
        ):
            # Auto-wrapped asset package -> packages/<slug>/ with generated vise.mod.json
            pkg_slug = slug
            title = _humanize_title(archive_stem, pkg_slug)
            manifest: dict[str, Any] = {
                "schema": MOD_PACKAGE_SCHEMA,
                "id": pkg_slug,
                "name": title,
                "version": "1.0.0",
            }
            root_luaus = [parts[0] for _i, _o, parts in luau_entries if len(parts) == 1]
            if root_luaus:
                preferred = next(
                    (n for n in root_luaus if n.lower() in ("main.luau", "init.luau")),
                    root_luaus[0],
                )
                manifest["entry"] = f"scripts/{preferred}"
            manifest_bytes = json.dumps(manifest, indent=2).encode("utf-8") + b"\n"
            pkg_base = Path("packages") / pkg_slug
            add_entry(pkg_base / "vise.mod.json", content=manifest_bytes, is_metadata_only=True)

            if top_dirs & _PACKAGE_ASSET_DIRS:
                for info, _orig, parts in logical:
                    if len(parts) > 1 and parts[0].lower() in (_PACKAGE_ASSET_DIRS | {"assets"}):
                        first = parts[0].lower()
                        add_entry(pkg_base / first / Path(*parts[1:]), info)
                    else:
                        low = parts[-1].lower()
                        ext = Path(low).suffix
                        if low.endswith(TEXTURE_EXTENSIONS):
                            add_entry(pkg_base / "textures" / parts[-1], info)
                        elif low.endswith(".vpatch.json"):
                            add_entry(pkg_base / "patches" / Path(*parts), info)
                        elif ext in STREAM_EXTENSIONS:
                            add_entry(pkg_base / "stream" / _stream_subpath(parts), info)
                        elif low.endswith(".luau"):
                            add_entry(pkg_base / "scripts" / Path(*parts), info)
                        else:
                            add_entry(pkg_base / Path(*parts), info)
            else:
                handled_ids: set[int] = set()
                for info, _orig, parts in stream_entries:
                    add_entry(pkg_base / "stream" / _stream_subpath(parts), info)
                    handled_ids.add(id(info))
                for info, _orig, parts in tex_entries:
                    add_entry(pkg_base / "textures" / Path(*parts), info)
                    handled_ids.add(id(info))
                for info, _orig, parts in patch_entries:
                    add_entry(pkg_base / "patches" / Path(*parts), info)
                    handled_ids.add(id(info))
                for info, orig_posix, _parts in logical:
                    if id(info) not in handled_ids:
                        skipped_files.append(orig_posix)

        elif has_asi:
            # Flat .asi plugin archive (with optional .ini/.cfg/.json configs, companion folders,
            # and any accompanying scripts/stream/texture/patch files).
            handled_ids = set()
            if len(stream_entries) >= 2:
                for info, _orig, parts in stream_entries:
                    add_entry(Path("mods") / "stream" / slug / _stream_subpath(parts), info)
                    handled_ids.add(id(info))
            elif len(stream_entries) == 1:
                info, _orig, parts = stream_entries[0]
                add_entry(Path("mods") / "stream" / _stream_subpath(parts), info)
                handled_ids.add(id(info))

            if len(tex_entries) >= 2:
                for info, _orig, parts in tex_entries:
                    add_entry(
                        Path("mods") / "textures" / slug / Path(*_strip_leading_dir(parts, "textures")),
                        info,
                    )
                    handled_ids.add(id(info))
            elif len(tex_entries) == 1:
                info, _orig, parts = tex_entries[0]
                add_entry(Path("mods") / "textures" / parts[-1], info)
                handled_ids.add(id(info))

            if len(patch_entries) >= 2:
                for info, _orig, parts in patch_entries:
                    add_entry(
                        Path("mods") / "patches" / slug / Path(*_strip_leading_dir(parts, "patches")),
                        info,
                    )
                    handled_ids.add(id(info))
            elif len(patch_entries) == 1:
                info, _orig, parts = patch_entries[0]
                add_entry(Path("mods") / "patches" / parts[-1], info)
                handled_ids.add(id(info))

            for info, _orig, parts in logical:
                if id(info) in handled_ids:
                    continue
                low = parts[-1].lower()
                if low.endswith(".luau"):
                    add_entry(Path("scripts") / Path(*parts), info)
                elif low.endswith(".asi"):
                    add_entry(Path("plugins") / parts[-1], info)
                else:
                    # Companion .ini, .cfg, .json, .png, .ttf, locales/**, themes/**, etc.
                    add_entry(Path("plugins") / Path(*parts), info)

        elif has_luau:
            # Flat .luau script archive (optionally with lib/ or companion configs/assets).
            root_luaus = [parts[0] for _i, _o, parts in luau_entries if len(parts) == 1]
            non_luau_companions = [
                item
                for item in logical
                if not item[2][-1].lower().endswith(".luau")
                and Path(item[2][-1].lower()).suffix not in STREAM_EXTENSIONS
                and not item[2][-1].lower().endswith(TEXTURE_EXTENSIONS)
                and not item[2][-1].lower().endswith(".vpatch.json")
            ]
            single_entry = (
                next((n for n in root_luaus if n.lower() in ("main.luau", "init.luau")), None)
                or (root_luaus[0] if len(root_luaus) == 1 else None)
            )
            if non_luau_companions and single_entry is not None:
                # Wrap into a self-contained VISE package so assets/configs stay cleanly scoped.
                pkg_slug = slug
                title = _humanize_title(archive_stem, pkg_slug)
                manifest_bytes = (
                    json.dumps(
                        {
                            "schema": MOD_PACKAGE_SCHEMA,
                            "id": pkg_slug,
                            "name": title,
                            "version": "1.0.0",
                            "entry": f"scripts/{single_entry}",
                        },
                        indent=2,
                    ).encode("utf-8")
                    + b"\n"
                )
                pkg_base = Path("packages") / pkg_slug
                add_entry(pkg_base / "vise.mod.json", content=manifest_bytes, is_metadata_only=True)
                for info, _orig, parts in logical:
                    low = parts[-1].lower()
                    ext = Path(low).suffix
                    if low.endswith(".luau"):
                        add_entry(pkg_base / "scripts" / Path(*parts), info)
                    elif ext in STREAM_EXTENSIONS:
                        add_entry(pkg_base / "stream" / _stream_subpath(parts), info)
                    elif low.endswith(TEXTURE_EXTENSIONS):
                        add_entry(pkg_base / "textures" / parts[-1], info)
                    elif low.endswith(".vpatch.json"):
                        add_entry(pkg_base / "patches" / Path(*parts), info)
                    else:
                        add_entry(pkg_base / Path(*parts), info)
            else:
                handled_ids = set()
                if len(stream_entries) >= 2:
                    for info, _orig, parts in stream_entries:
                        add_entry(Path("mods") / "stream" / slug / _stream_subpath(parts), info)
                        handled_ids.add(id(info))
                elif len(stream_entries) == 1:
                    info, _orig, parts = stream_entries[0]
                    add_entry(Path("mods") / "stream" / _stream_subpath(parts), info)
                    handled_ids.add(id(info))

                if len(tex_entries) >= 2:
                    for info, _orig, parts in tex_entries:
                        add_entry(
                            Path("mods") / "textures" / slug / Path(*_strip_leading_dir(parts, "textures")),
                            info,
                        )
                        handled_ids.add(id(info))
                elif len(tex_entries) == 1:
                    info, _orig, parts = tex_entries[0]
                    add_entry(Path("mods") / "textures" / parts[-1], info)
                    handled_ids.add(id(info))

                if len(patch_entries) >= 2:
                    for info, _orig, parts in patch_entries:
                        add_entry(
                            Path("mods") / "patches" / slug / Path(*_strip_leading_dir(parts, "patches")),
                            info,
                        )
                        handled_ids.add(id(info))
                elif len(patch_entries) == 1:
                    info, _orig, parts = patch_entries[0]
                    add_entry(Path("mods") / "patches" / parts[-1], info)
                    handled_ids.add(id(info))

                for info, _orig, parts in logical:
                    if id(info) in handled_ids:
                        continue
                    add_entry(Path("scripts") / Path(*parts), info)

        else:
            # Pure stream / texture / patch loose-file archive.
            handled_ids = set()
            if len(stream_entries) >= 2:
                for info, _orig, parts in stream_entries:
                    add_entry(Path("mods") / "stream" / slug / _stream_subpath(parts), info)
                    handled_ids.add(id(info))
            elif len(stream_entries) == 1:
                info, _orig, parts = stream_entries[0]
                if len(parts) == 1:
                    add_entry(Path("mods") / "stream" / parts[0], info)
                    handled_ids.add(id(info))
                elif len(parts) >= 2 and parts[-2].lower() == "addon":
                    add_entry(Path("mods") / "stream" / "addon" / parts[-1], info)
                    handled_ids.add(id(info))
                else:
                    add_entry(Path("mods") / "stream" / parts[-1], info)
                    handled_ids.add(id(info))

            if len(tex_entries) >= 2:
                for info, _orig, parts in tex_entries:
                    add_entry(
                        Path("mods") / "textures" / slug / Path(*_strip_leading_dir(parts, "textures")),
                        info,
                    )
                    handled_ids.add(id(info))
            elif len(tex_entries) == 1:
                info, _orig, parts = tex_entries[0]
                add_entry(Path("mods") / "textures" / parts[-1], info)
                handled_ids.add(id(info))

            if len(patch_entries) >= 2:
                for info, _orig, parts in patch_entries:
                    add_entry(
                        Path("mods") / "patches" / slug / Path(*_strip_leading_dir(parts, "patches")),
                        info,
                    )
                    handled_ids.add(id(info))
            elif len(patch_entries) == 1:
                info, _orig, parts = patch_entries[0]
                add_entry(Path("mods") / "patches" / parts[-1], info)
                handled_ids.add(id(info))

            for info, orig_posix, _parts in logical:
                if id(info) not in handled_ids:
                    skipped_files.append(orig_posix)

    # Step 4: Verify at least one real mod payload remains and destinations are unique.
    has_real_mod_file = any(not entry.is_metadata_only for entry in planned)
    if not planned or not has_real_mod_file:
        if skipped_protected:
            listed = ", ".join(skipped_protected[:5])
            raise error_cls(
                f"Refusing to install archive containing only protected runtime file(s): {listed}"
            )
        if skipped_files:
            preview = ", ".join(skipped_files[:5])
            raise error_cls(
                f"No installable mod files found in '{archive_name}' "
                f"(skipped {len(skipped_files)} non-runtime file(s): {preview})."
            )
        raise error_cls(
            f"No supported mod files found in '{archive_name}' "
            "(expected .asi, .luau, .dgtex, .vpatch.json, preset.json, vise.mod.json, or plugins/scripts/mods/packages)."
        )

    seen_dests: set[str] = set()
    for entry in planned:
        key = entry.dest.casefold()
        if key in seen_dests:
            raise error_cls(f"Duplicate destination in archive '{archive_name}': {entry.dest}")
        seen_dests.add(key)

    return ModArchivePlan(
        entries=planned,
        skipped_files=skipped_files,
        skipped_protected=skipped_protected,
    )


def install_mod_file(
    runner_dir: Path,
    source: str | Path,
    *,
    overwrite: bool = False,
    skipped_out: list[str] | None = None,
) -> list[str]:
    """Install a single mod file or ``.zip`` archive into ``runner_dir``.

    Routes ``.asi`` -> ``plugins/``, ``.luau`` -> ``scripts/``, ``.dgtex`` ->
    ``mods/textures/``, ``.vpatch.json`` -> ``mods/patches/``, RAGE streaming
    assets -> ``mods/stream/``, and ``.zip`` archives via the shared
    ``plan_mod_archive`` layout engine (VISE packages, structured folders,
    ViceHook ``mods/*.asi`` migration, launcher wrappers, XML preset packs,
    and flat plugin/script/asset archives). Refuses path traversal, symlinks,
    blocked executables, and core runtime overwrites.
    """
    root = Path(runner_dir)
    if not root.is_dir():
        raise ModToggleError(f"Runner directory does not exist: {root}")
    src = Path(source)
    if src.is_symlink() or not src.is_file():
        raise ModToggleError(f"Mod file does not exist: {src}")

    low_name = src.name.lower()
    if low_name.endswith(".zip"):
        try:
            archive = zipfile.ZipFile(src, "r")
        except (zipfile.BadZipFile, OSError, ValueError) as exc:
            raise ModToggleError(f"Invalid mod archive '{src.name}': {exc}") from exc

        with archive:
            plan = plan_mod_archive(archive, src.name, error_cls=ModToggleError)
            for entry in plan.entries:
                rel_parts = tuple(entry.dest.split("/"))
                _check_no_reparse_chain(root, rel_parts, "mod")
                dest = root.joinpath(*rel_parts)
                if dest.exists() and not overwrite:
                    raise ModToggleError(
                        f"Destination already exists: {entry.dest} (enable overwrite to replace)."
                    )

            written: list[str] = []
            for entry in plan.entries:
                dest = root.joinpath(*entry.dest.split("/"))
                dest.parent.mkdir(parents=True, exist_ok=True)
                if entry.info is not None:
                    with archive.open(entry.info) as stream_in, dest.open("wb") as stream_out:
                        shutil.copyfileobj(stream_in, stream_out)
                else:
                    dest.write_bytes(entry.content or b"")
                written.append(entry.dest)

        if skipped_out is not None:
            skipped_out.extend(plan.skipped_files)
        return written

    rel_dest = _route_single_mod_name(src.name, error_cls=ModToggleError)
    if rel_dest is None:
        raise ModToggleError(
            f"Unsupported mod file '{src.name}' "
            "(supported: .asi, .luau, .dgtex, .vpatch.json, streaming assets, or .zip)."
        )
    _check_no_reparse_chain(root, rel_dest.parts, "mod")
    dest = root / rel_dest
    if dest.exists() and not overwrite:
        raise ModToggleError(f"Destination already exists: {rel_dest.as_posix()}")
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dest)
    return [rel_dest.as_posix()]
