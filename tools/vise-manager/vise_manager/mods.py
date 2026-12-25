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

import json
import os
import re
import shutil
from collections.abc import Sequence
from pathlib import Path
from typing import Any

from .models import AssetItem, MOD_PACKAGE_SCHEMA, ModToggleError, PluginItem, ScriptItem

__all__ = [
    "list_plugins",
    "toggle_plugin",
    "list_scripts",
    "toggle_script",
    "list_assets",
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
    {"xinput1_4.dll", "xinput1_4.dll.off", "vise_core.dll", "vicehook.dll", "vise.ini", "vise-bundle.json"}
)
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
        "patches": 0,
        "legacy_mods_asi": 0,
        "total": 0,
    }
    if not root.is_dir():
        return counts

    plugins = list_plugins(root)
    counts["user_plugins"] = sum(1 for p in plugins if p.name.lower() not in _CORE_PLUGIN_NAMES)
    counts["scripts"] = len(list_scripts(root))

    for asset in list_assets(root):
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


def _validate_zip_rel(name: str) -> tuple[str, ...]:
    if not name or "\x00" in name or "\\" in name or name.startswith("/"):
        raise ModToggleError(f"Unsafe archive entry: {name!r}")
    if len(name) >= 2 and name[1] == ":" and name[0].isalpha():
        raise ModToggleError(f"Unsafe archive entry (drive letter): {name!r}")
    parts: list[str] = []
    for part in name.split("/"):
        if part in ("", "."):
            continue
        if part == ".." or ":" in part:
            raise ModToggleError(f"Unsafe archive entry (traversal): {name!r}")
        if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in part):
            raise ModToggleError(f"Unsafe archive entry (control char): {name!r}")
        parts.append(part)
    if not parts:
        raise ModToggleError(f"Unsafe archive entry: {name!r}")
    return tuple(parts)


def _route_single_mod_name(filename: str) -> Path | None:
    low = filename.lower()
    if low in _PROTECTED_CORE_NAMES:
        raise ModToggleError(f"Refusing to overwrite protected VISE runtime file: {filename}")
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


def install_mod_file(
    runner_dir: Path,
    source: str | Path,
    *,
    overwrite: bool = False,
) -> list[str]:
    """Install a single mod file or ``.zip`` archive into ``runner_dir``.

    Routes ``.asi`` -> ``plugins/``, ``.luau`` -> ``scripts/``, ``.dgtex`` ->
    ``mods/textures/``, ``.vpatch.json`` -> ``mods/patches/``, RAGE streaming
    assets -> ``mods/stream/``, and ``.zip`` archives by inspecting their layout
    (VISE mod package, XML preset pack, structured ``plugins/``/``scripts/``/``mods/``,
    or flat mod files). Refuses path traversal, symlinks, and core runtime overwrites.
    """
    import stat
    import zipfile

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

        planned: list[tuple[Path, bytes]] = []
        with archive:
            entries: list[tuple[zipfile.ZipInfo, tuple[str, ...]]] = []
            for info in archive.infolist():
                parts = _validate_zip_rel(info.filename)
                mode = (info.external_attr >> 16) & 0xFFFF
                if stat.S_ISLNK(mode):
                    raise ModToggleError(f"Unsafe symlink in mod archive: {info.filename!r}")
                if info.is_dir() or info.filename.endswith("/"):
                    continue
                entries.append((info, parts))

            if not entries:
                raise ModToggleError(f"Mod archive '{src.name}' contains no files.")

            tops = {parts[0] for _info, parts in entries}
            known_roots = {"plugins", "scripts", "mods", "packages"}
            preserved_roots = known_roots | _PACKAGE_ASSET_DIRS | {"addon"}
            strip = (
                1
                if len(tops) == 1
                and next(iter(tops)).lower() not in preserved_roots
                and all(len(parts) > 1 for _info, parts in entries)
                else 0
            )
            logical_entries = [(info, parts[strip:]) for info, parts in entries]
            for _info, parts in logical_entries:
                if parts[-1].lower() in _PROTECTED_CORE_NAMES:
                    raise ModToggleError(f"Refusing to overwrite protected file: {parts[-1]}")
            top_files = {parts[0].lower() for _info, parts in logical_entries if len(parts) == 1}
            top_dirs = {parts[0].lower() for _info, parts in logical_entries if len(parts) > 1}
            slug = _sanitize_package_id(src.stem, replace_sep="-", fallback="mod")

            if "vise-package.json" in top_files or "vise.mod.json" in top_files:
                pkg_slug = slug
                for info, parts in logical_entries:
                    if len(parts) == 1 and parts[0].lower() in ("vise.mod.json", "vise-package.json"):
                        try:
                            meta = json.loads(archive.read(info).decode("utf-8-sig"))
                            raw_id = meta.get("id") if isinstance(meta, dict) else None
                            if isinstance(raw_id, str) and raw_id.strip():
                                pkg_slug = _sanitize_package_id(raw_id, fallback=slug)
                        except (OSError, ValueError, UnicodeDecodeError):
                            pass
                        break
                for info, parts in logical_entries:
                    payload = archive.read(info)
                    planned.append((Path("packages") / pkg_slug / Path(*parts), payload))
            elif "preset.json" in top_files:
                for info, parts in logical_entries:
                    planned.append((Path("mods") / "patches" / slug / Path(*parts), archive.read(info)))
            elif top_dirs & known_roots:
                for info, parts in logical_entries:
                    first = parts[0].lower()
                    if first not in known_roots:
                        continue
                    planned.append((Path(*parts), archive.read(info)))
            else:
                has_asi = any(parts[-1].lower().endswith(".asi") for _info, parts in logical_entries)
                stream_entries = [
                    (info, parts)
                    for info, parts in logical_entries
                    if Path(parts[-1].lower()).suffix in STREAM_EXTENSIONS
                ]
                tex_entries = [
                    (info, parts)
                    for info, parts in logical_entries
                    if parts[-1].lower().endswith(TEXTURE_EXTENSIONS)
                ]
                patch_entries = [
                    (info, parts)
                    for info, parts in logical_entries
                    if parts[-1].lower().endswith(".vpatch.json")
                ]
                asset_type_count = sum(
                    bool(bucket) for bucket in (stream_entries, tex_entries, patch_entries)
                )

                if (top_dirs & _PACKAGE_ASSET_DIRS) or (not has_asi and asset_type_count >= 2):
                    pkg_slug = slug
                    title = _humanize_title(src.stem, pkg_slug)
                    manifest_bytes = (
                        json.dumps(
                            {
                                "schema": MOD_PACKAGE_SCHEMA,
                                "id": pkg_slug,
                                "name": title,
                                "version": "1.0.0",
                            },
                            indent=2,
                        ).encode("utf-8")
                        + b"\n"
                    )
                    planned.append((Path("packages") / pkg_slug / "vise.mod.json", manifest_bytes))
                    pkg_base = Path("packages") / pkg_slug
                    if top_dirs & _PACKAGE_ASSET_DIRS:
                        for info, parts in logical_entries:
                            if len(parts) > 1 and parts[0].lower() in (_PACKAGE_ASSET_DIRS | {"assets"}):
                                planned.append((pkg_base / Path(*parts), archive.read(info)))
                            else:
                                low = parts[-1].lower()
                                ext = Path(low).suffix
                                if low.endswith(TEXTURE_EXTENSIONS):
                                    planned.append((pkg_base / "textures" / parts[-1], archive.read(info)))
                                elif low.endswith(".vpatch.json"):
                                    planned.append((pkg_base / "patches" / Path(*parts), archive.read(info)))
                                elif ext in STREAM_EXTENSIONS:
                                    sub = (
                                        Path("addon") / parts[-1]
                                        if len(parts) >= 2 and parts[-2].lower() == "addon"
                                        else Path(*parts)
                                    )
                                    planned.append((pkg_base / "stream" / sub, archive.read(info)))
                                else:
                                    planned.append((pkg_base / Path(*parts), archive.read(info)))
                    else:
                        for info, parts in stream_entries:
                            sub = (
                                Path("addon") / parts[-1]
                                if len(parts) >= 2 and parts[-2].lower() == "addon"
                                else Path(*parts)
                            )
                            planned.append((pkg_base / "stream" / sub, archive.read(info)))
                        for info, parts in tex_entries:
                            planned.append((pkg_base / "textures" / Path(*parts), archive.read(info)))
                        for info, parts in patch_entries:
                            planned.append((pkg_base / "patches" / Path(*parts), archive.read(info)))
                else:
                    handled_infos: set[int] = set()
                    if len(stream_entries) >= 2:
                        for info, parts in stream_entries:
                            sub = (
                                Path("addon") / parts[-1]
                                if len(parts) >= 2 and parts[-2].lower() == "addon"
                                else Path(*parts)
                            )
                            planned.append((Path("mods") / "stream" / slug / sub, archive.read(info)))
                            handled_infos.add(id(info))
                    if len(tex_entries) >= 2:
                        for info, parts in tex_entries:
                            planned.append((Path("mods") / "textures" / slug / Path(*parts), archive.read(info)))
                            handled_infos.add(id(info))
                    if len(patch_entries) >= 2:
                        for info, parts in patch_entries:
                            planned.append((Path("mods") / "patches" / slug / Path(*parts), archive.read(info)))
                            handled_infos.add(id(info))

                    for info, parts in logical_entries:
                        if id(info) in handled_infos:
                            continue
                        if len(parts) == 1:
                            rel_dest = _route_single_mod_name(parts[0])
                            if rel_dest is not None:
                                planned.append((rel_dest, archive.read(info)))
                        elif (
                            len(parts) == 2
                            and parts[0].lower() == "addon"
                            and Path(parts[-1].lower()).suffix in STREAM_EXTENSIONS
                        ):
                            planned.append((Path("mods") / "stream" / "addon" / parts[-1], archive.read(info)))

        if not planned:
            raise ModToggleError(
                f"No supported mod files found in '{src.name}' "
                "(expected .asi, .luau, .dgtex, .vpatch.json, preset.json, or plugins/scripts/mods/packages)."
            )

        seen_dests: set[str] = set()
        for rel_dest, _data in planned:
            key = rel_dest.as_posix().casefold()
            if key in seen_dests:
                raise ModToggleError(f"Duplicate destination in archive '{src.name}': {rel_dest.as_posix()}")
            seen_dests.add(key)

        written: list[str] = []
        for rel_dest, data in planned:
            dest = root / rel_dest
            if dest.exists() and not overwrite:
                raise ModToggleError(
                    f"Destination already exists: {rel_dest.as_posix()} (enable overwrite to replace)."
                )
        for rel_dest, data in planned:
            dest = root / rel_dest
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)
            written.append(rel_dest.as_posix())
        return written

    rel_dest = _route_single_mod_name(src.name)
    if rel_dest is None:
        raise ModToggleError(
            f"Unsupported mod file '{src.name}' "
            "(supported: .asi, .luau, .dgtex, .vpatch.json, streaming assets, or .zip)."
        )
    dest = root / rel_dest
    if dest.exists() and not overwrite:
        raise ModToggleError(f"Destination already exists: {rel_dest.as_posix()}")
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dest)
    return [rel_dest.as_posix()]
