"""vise.xml_preset.v1 preset discovery, state and .vpatch.json conflicts.

Preset discovery and state handling mirror
``plugins/vise-vfs/src/xml_preset_registry.hpp`` (``PresetRegistry``):

* ``mods/**/preset.json`` manifests are scanned up to depth 8, skipping dot
  directories, symlinks, files over 64 KiB, bad manifests and duplicate ids.
* ``mods/.vise_presets.json`` overlays ``enabled`` overrides onto
  ``default_enabled`` (default ``true``).
* Radio groups keep at most one enabled preset; explicit-on state entries win
  (lowest id among several), otherwise the lowest id among the enabled ones.

Patch conflict detection mirrors ``tools/vpatch_check.py conflicts``: patch
documents are validated like ``vise.xml_patch.v1``, grouped by normalized
virtual target, ordered by ``(priority, mod, source_path)`` and reported with
the same ``field``/``detail`` names and ordering. Standalone ``.vpatch.json``
files stay active; files owned by a preset follow that preset's enabled state
when ``enabled_only=True``.
"""

from __future__ import annotations

import json
import math
import os
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Optional, Sequence

from .models import (
    PRESET_MANIFEST_SCHEMA,
    PRESET_STATE_SCHEMA,
    XML_PATCH_SCHEMA,
    PresetConflict,
    PresetError,
    PresetInfo,
)

__all__ = [
    "scan_presets",
    "save_preset_state",
    "set_preset_enabled",
    "detect_patch_conflicts",
    "patch_conflicts",
]

PRESET_MANIFEST_NAME = "preset.json"
PRESET_STATE_NAME = ".vise_presets.json"
PRESET_STATE_TMP_NAME = ".vise_presets.json.tmp"
MAX_MANIFEST_BYTES = 64 * 1024
MAX_DISCOVERY_DEPTH = 8
MAX_PRESET_JSON_DEPTH = 8
MAX_PRESET_JSON_ARRAY = 256

# --- vise.xml_patch.v1 validation limits (mirrors tools/vpatch_check.py) ---

MAX_DOCUMENT_BYTES = 16 * 1024 * 1024
MAX_OPS = 4096
MAX_XML_DEPTH = 128
MAX_JSON_DEPTH = 64
MAX_XML_NODES = 262144
MAX_ATTRS = 256
INT_MIN = -2147483648
INT_MAX = 2147483647

PATCH_OPS: tuple[str, ...] = (
    "set_attr",
    "scale_attr",
    "add_attr",
    "set_text",
    "bitset_set",
    "bitset_clear",
    "append_child",
    "remove_node",
    "upsert_item",
)
_STRING_OP_FIELDS: tuple[str, ...] = (
    "attr",
    "value",
    "xml",
    "mask",
    "dedupe_text",
    "dedupe_child",
    "dedupe_value",
    "match_child",
    "match_value",
)
_NUMBER_OP_FIELDS: tuple[str, ...] = ("factor", "delta", "min", "max")


def _ascii_lower(text: str) -> str:
    """Fold only ASCII ``A-Z`` (matching the C++ helpers)."""
    return "".join(chr(ord(ch) + 32) if "A" <= ch <= "Z" else ch for ch in text)


def _byte_len(text: str) -> int:
    """UTF-8 byte length, or a huge number when the text cannot be encoded."""
    try:
        return len(text.encode("utf-8"))
    except UnicodeEncodeError:
        return 1 << 60


def _contains_control(text: str) -> bool:
    """True when ``text`` contains C0 controls or DEL (C++ ``contains_control``)."""
    return any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in text)


# ---------------------------------------------------------------------------
# Preset manifests, discovery and state
# ---------------------------------------------------------------------------


def _is_slug(text: str) -> bool:
    """``xml_preset_registry.hpp detail::is_slug``: 1-64 chars, ``[a-z0-9][a-z0-9_-]*``."""
    if not isinstance(text, str) or not text or len(text) > 64:
        return False
    first = text[0]
    if not (("a" <= first <= "z") or ("0" <= first <= "9")):
        return False
    for ch in text:
        if not (
            ("a" <= ch <= "z")
            or ("0" <= ch <= "9")
            or ch == "-"
            or ch == "_"
        ):
            return False
    return True


def _valid_patch_filename(name: str) -> bool:
    """``xml_preset_registry.hpp detail::valid_patch_filename``."""
    if not isinstance(name, str) or not name:
        return False
    if _byte_len(name) > 180 or _contains_control(name):
        return False
    if any(ch in name for ch in "/\\:"):
        return False
    if name in (".", "..") or ".." in name:
        return False
    suffix = ".vpatch.json"
    if len(name) <= len(suffix):
        return False
    return _ascii_lower(name[-len(suffix) :]) == suffix


def _check_preset_json_depth(value: Any, depth: int) -> None:
    """Enforce the C++ parser's depth and array-size limits."""
    if isinstance(value, dict):
        if depth >= MAX_PRESET_JSON_DEPTH:
            raise ValueError("object nesting exceeds limit")
        for child in value.values():
            _check_preset_json_depth(child, depth + 1)
    elif isinstance(value, list):
        if depth >= MAX_PRESET_JSON_DEPTH:
            raise ValueError("array nesting exceeds limit")
        if len(value) > MAX_PRESET_JSON_ARRAY:
            raise ValueError("array exceeds limit")
        for child in value:
            _check_preset_json_depth(child, depth + 1)


def _parse_preset_json(raw: str) -> Any:
    """Parse preset/state JSON with the registry's parser rules (BOM, duplicates, limits)."""
    if raw.startswith("\ufeff"):
        raw = raw[1:]

    def _reject_constant(name: str) -> Any:
        raise ValueError(f"invalid constant {name}")

    def _no_duplicate_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        obj: dict[str, Any] = {}
        for key, value in pairs:
            if key in obj:
                raise ValueError("duplicate object key")
            obj[key] = value
        return obj

    value = json.loads(
        raw,
        parse_constant=_reject_constant,
        object_pairs_hook=_no_duplicate_keys,
    )
    _check_preset_json_depth(value, 0)
    return value


def _read_limited(path: Path) -> Optional[str]:
    """Read a regular, non-symlink file capped at 64 KiB as UTF-8."""
    try:
        if path.is_symlink() or not path.is_file():
            return None
        size = path.stat().st_size
        if size > MAX_MANIFEST_BYTES:
            return None
        data = path.read_bytes()
    except OSError:
        return None
    if len(data) > MAX_MANIFEST_BYTES:
        return None
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        return None


def _parse_manifest(raw: str, preset_dir: Path, relative_dir: str) -> Optional[PresetInfo]:
    """Validate one ``preset.json`` like ``detail::manifest_from_json``."""
    try:
        root = _parse_preset_json(raw)
    except (ValueError, RecursionError):
        return None
    if not isinstance(root, dict):
        return None

    schema = root.get("schema")
    if not isinstance(schema, str) or schema != PRESET_MANIFEST_SCHEMA:
        return None

    preset_id = root.get("id")
    if not isinstance(preset_id, str) or not _is_slug(preset_id):
        return None

    title = root.get("title")
    if (
        not isinstance(title, str)
        or not title
        or _byte_len(title) > 255
        or _contains_control(title)
    ):
        return None

    description = ""
    if "description" in root:
        raw_description = root["description"]
        if (
            not isinstance(raw_description, str)
            or _byte_len(raw_description) > 1024
            or _contains_control(raw_description)
        ):
            return None
        description = raw_description

    group = ""
    if "group" in root:
        raw_group = root["group"]
        if not isinstance(raw_group, str):
            return None
        if raw_group and not _is_slug(raw_group):
            return None
        group = raw_group

    default_enabled = True
    if "default_enabled" in root:
        raw_default = root["default_enabled"]
        if not isinstance(raw_default, bool):
            return None
        default_enabled = raw_default

    conflicts_with: list[str] = []
    if "conflicts_with" in root:
        raw_conflicts = root["conflicts_with"]
        if isinstance(raw_conflicts, list):
            conflicts_with = [item for item in raw_conflicts if isinstance(item, str)]

    raw_patches = root.get("patches")
    if not isinstance(raw_patches, list) or not raw_patches:
        return None
    patches: list[str] = []
    for item in raw_patches:
        if not isinstance(item, str) or not _valid_patch_filename(item):
            return None
        if item in patches:
            return None
        patches.append(item)

    missing = [name for name in patches if not (preset_dir / name).is_file()]
    return PresetInfo(
        id=preset_id,
        title=title,
        description=description,
        group=group,
        conflicts_with=conflicts_with,
        default_enabled=default_enabled,
        enabled=default_enabled,
        preset_dir=preset_dir,
        relative_dir=relative_dir,
        patches=patches,
        missing_patches=missing,
    )


def _is_link(path: Path) -> bool:
    return path.is_symlink() or (hasattr(path, "is_junction") and path.is_junction())


def _collect_manifests(directory: Path, found: list[Path], depth: int) -> None:
    """Recursively collect ``preset.json`` files (depth <= 8, no dot dirs/symlinks)."""
    if depth > MAX_DISCOVERY_DEPTH:
        return
    try:
        if _is_link(directory) or not directory.is_dir():
            return
        entries = list(directory.iterdir())
    except OSError:
        return
    for entry in entries:
        try:
            if _is_link(entry):
                continue
            if entry.is_dir():
                if entry.name.startswith("."):
                    continue
                _collect_manifests(entry, found, depth + 1)
            elif entry.is_file() and entry.name == PRESET_MANIFEST_NAME:
                found.append(entry)
        except OSError:
            continue


def _enforce_radio_groups(presets: list[PresetInfo], explicit_on: set[str]) -> None:
    """Replicate ``detail::enforce_radio_groups`` exactly.

    At most one enabled preset per non-empty group survives. Explicit-on state
    entries win (lowest id among several); otherwise the lowest id among the
    currently enabled presets is kept.
    """
    groups: dict[str, list[int]] = {}
    for index, preset in enumerate(presets):
        if preset.group and preset.enabled:
            groups.setdefault(preset.group, []).append(index)
    for indexes in groups.values():
        if len(indexes) < 2:
            continue
        keep = indexes[0]
        saw_explicit = False
        for index in indexes:
            if presets[index].id in explicit_on:
                if not saw_explicit or presets[index].id < presets[keep].id:
                    keep = index
                    saw_explicit = True
        if not saw_explicit:
            for index in indexes:
                if presets[index].id < presets[keep].id:
                    keep = index
        for index in indexes:
            presets[index].enabled = index == keep


def _load_state_overrides(mods_root: Path) -> dict[str, bool]:
    """Load ``mods/.vise_presets.json`` overrides; any problem yields no overrides."""
    raw = _read_limited(mods_root / PRESET_STATE_NAME)
    if raw is None:
        return {}
    try:
        root = _parse_preset_json(raw)
    except (ValueError, RecursionError):
        return {}
    if not isinstance(root, dict):
        return {}
    schema = root.get("schema")
    if not isinstance(schema, str) or schema != PRESET_STATE_SCHEMA:
        return {}
    enabled = root.get("enabled")
    if not isinstance(enabled, dict):
        return {}
    overrides: dict[str, bool] = {}
    for key, value in enabled.items():
        if not _is_slug(key) or not isinstance(value, bool):
            continue
        overrides[key] = value
    return overrides


def _iter_active_package_patch_dirs(packages_root: Optional[Path]) -> list[tuple[str, Path]]:
    """Return ``(pkg_id, packages/<pkg_id>/patches)`` for active packages."""
    if packages_root is None:
        return []
    pkg_root = Path(packages_root)
    if _is_link(pkg_root) or not pkg_root.is_dir():
        return []
    try:
        children = sorted(pkg_root.iterdir(), key=lambda p: p.name.lower())
    except OSError:
        return []
    found: list[tuple[str, Path]] = []
    for child in children:
        try:
            if child.name.startswith(".") or _is_link(child) or not child.is_dir():
                continue
            patches_dir = child / "patches"
            if _is_link(patches_dir) or not patches_dir.is_dir():
                continue
            found.append((child.name, patches_dir))
        except OSError:
            continue
    return found


def scan_presets(
    mods_root: Path,
    packages_root: Optional[Path] = None,
) -> list[PresetInfo]:
    """Discover, validate and resolve all presets under ``mods_root`` and active packages.

    When ``packages_root`` is provided, active ``packages/<id>/patches/**/preset.json``
    manifests are discovered alongside ``mods/`` using the ``@pkg/<id>/patches/...``
    relative prefix matching C++ ``PresetRegistry``. Returns presets in sorted
    manifest path order with state overrides applied and radio groups enforced.
    """
    mods_root = Path(mods_root)
    has_mods = not _is_link(mods_root) and mods_root.is_dir()
    pkg_patch_dirs = _iter_active_package_patch_dirs(packages_root)
    if not has_mods and not pkg_patch_dirs:
        return []

    manifests: list[tuple[str, Path]] = []
    if has_mods:
        found: list[Path] = []
        _collect_manifests(mods_root, found, 0)

        def _sort_key(path: Path) -> str:
            try:
                return path.relative_to(mods_root).as_posix()
            except ValueError:
                return path.as_posix()

        found.sort(key=_sort_key)
        for path in found:
            relative_parent = path.parent.relative_to(mods_root)
            relative_dir = "" if relative_parent == Path(".") else relative_parent.as_posix()
            manifests.append((relative_dir, path))

    for pkg_id, patches_dir in pkg_patch_dirs:
        pkg_found: list[Path] = []
        _collect_manifests(patches_dir, pkg_found, 0)
        pkg_found.sort(key=lambda p: p.relative_to(patches_dir).as_posix())
        for path in pkg_found:
            rel_parent = path.parent.relative_to(patches_dir)
            suffix = "" if rel_parent == Path(".") else "/" + rel_parent.as_posix()
            manifests.append((f"@pkg/{pkg_id}/patches{suffix}", path))

    presets: list[PresetInfo] = []
    seen_ids: set[str] = set()
    for relative_dir, path in manifests:
        raw = _read_limited(path)
        if raw is None:
            continue
        preset = _parse_manifest(raw, path.parent, relative_dir)
        if preset is None:
            continue
        if preset.id in seen_ids:
            continue
        seen_ids.add(preset.id)
        presets.append(preset)

    overrides = _load_state_overrides(mods_root) if has_mods else {}
    explicit_on: set[str] = set()
    for preset in presets:
        if preset.id in overrides:
            preset.enabled = overrides[preset.id]
            if overrides[preset.id]:
                explicit_on.add(preset.id)
    _enforce_radio_groups(presets, explicit_on)
    return presets


def save_preset_state(mods_root: Path, presets: Sequence[PresetInfo]) -> Path:
    """Atomically write ``mods/.vise_presets.json`` and return its path.

    The payload is compact JSON with sorted preset ids, byte-for-byte in the
    shape produced by ``PresetRegistry::save_state``:
    ``{"schema":"vise.xml_preset_state.v1","enabled":{...}}``.
    """
    mods_root = Path(mods_root)
    if mods_root.exists() and not mods_root.is_dir():
        raise PresetError(f"Mods root is not a directory: '{mods_root}'")
    try:
        mods_root.mkdir(parents=True, exist_ok=True)
    except OSError as exc:
        raise PresetError(f"Cannot create mods directory '{mods_root}': {exc}") from exc

    enabled: dict[str, bool] = {}
    for preset in presets:
        enabled[preset.id] = bool(preset.enabled)
    payload = {
        "schema": PRESET_STATE_SCHEMA,
        "enabled": {key: enabled[key] for key in sorted(enabled)},
    }
    body = json.dumps(payload, separators=(",", ":"), ensure_ascii=False)
    destination = mods_root / PRESET_STATE_NAME
    temporary = mods_root / PRESET_STATE_TMP_NAME
    try:
        with open(temporary, "w", encoding="utf-8", newline="") as handle:
            handle.write(body)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(temporary, destination)
    except OSError as exc:
        try:
            temporary.unlink(missing_ok=True)
        except OSError:
            pass
        raise PresetError(
            f"Failed to write preset state '{destination}': {exc}"
        ) from exc
    return destination


def set_preset_enabled(
    mods_root: Path,
    preset_id: str,
    enabled: bool,
    packages_root: Optional[Path] = None,
) -> list[PresetInfo]:
    """Enable/disable one preset, persist state and return the refreshed list.

    Enabling a grouped preset turns off every other preset in the same group.
    Raises :class:`PresetError` when ``preset_id`` does not exist.
    """
    mods_root = Path(mods_root)
    presets = scan_presets(mods_root, packages_root=packages_root)
    target: Optional[PresetInfo] = None
    for preset in presets:
        if preset.id == preset_id:
            target = preset
            break
    if target is None:
        raise PresetError(f"Unknown preset id: '{preset_id}'")
    target.enabled = bool(enabled)
    if enabled and target.group:
        for preset in presets:
            if preset is not target and preset.group == target.group:
                preset.enabled = False
    save_preset_state(mods_root, presets)
    return scan_presets(mods_root, packages_root=packages_root)


# ---------------------------------------------------------------------------
# vise.xml_patch.v1 parsing / validation (mirrors tools/vpatch_check.py)
# ---------------------------------------------------------------------------


def _trim_ws(text: str) -> str:
    return text.strip(" \t\r\n")


def _parse_u64(text: str, base: int) -> Optional[int]:
    if not text or base not in (10, 16):
        return None
    value = 0
    limit = (1 << 64) - 1
    for ch in text:
        if "0" <= ch <= "9":
            digit = ord(ch) - ord("0")
        elif "a" <= ch <= "f":
            digit = ord(ch) - ord("a") + 10
        elif "A" <= ch <= "F":
            digit = ord(ch) - ord("A") + 10
        else:
            return None
        if digit >= base:
            return None
        if value > (limit - digit) // base:
            return None
        value = value * base + digit
    return value


def _parse_mask(text: str) -> Optional[int]:
    trimmed = _trim_ws(text)
    if not trimmed:
        return None
    if len(trimmed) >= 2 and trimmed[0] == "0" and trimmed[1] in "xX":
        return _parse_u64(trimmed[2:], 16)
    return _parse_u64(trimmed, 10)


def _mount_char(ch: str) -> bool:
    return (
        ("a" <= ch <= "z")
        or ("A" <= ch <= "Z")
        or ("0" <= ch <= "9")
        or ch in "_.-"
    )


def _normalize_vfs_path(raw: str) -> Optional[str]:
    """Canonical ``<mount>:/<subpath>`` key, or None when the path is illegal."""
    if not isinstance(raw, str) or not raw:
        return None
    try:
        size = len(raw.encode("utf-8"))
    except UnicodeEncodeError:
        return None
    if size > 1024:
        return None
    colon = raw.find(":")
    if colon <= 0 or colon > 64:
        return None
    mount = raw[:colon]
    if mount in (".", ".."):
        return None
    for ch in mount:
        if not _mount_char(ch):
            return None
    rest = raw[colon + 1 :]
    while rest and rest[0] in "/\\":
        rest = rest[1:]
    if not rest:
        return None
    parts: list[str] = []
    index = 0
    length = len(rest)
    while index < length:
        while index < length and rest[index] in "/\\":
            index += 1
        if index >= length:
            break
        start = index
        while index < length and rest[index] not in "/\\":
            code = ord(rest[index])
            if code < 0x20 or code == 0x7F or rest[index] == ":":
                return None
            index += 1
        segment = rest[start:index]
        if segment == ".":
            continue
        if segment == "..":
            return None
        parts.append(_ascii_lower(segment))
    if not parts:
        return None
    return _ascii_lower(mount) + ":/" + "/".join(parts)


def _valid_selector_path(path: str) -> bool:
    """True when ``split_path`` in tools/vpatch_check.py accepts ``path``."""
    if not isinstance(path, str) or not path:
        return False
    try:
        if len(path.encode("utf-8")) > 4096:
            return False
    except UnicodeEncodeError:
        return False
    segments = 0
    index = 0
    length = len(path)
    while index < length:
        if path[index] == "/":
            return False
        start = index
        while index < length and path[index] not in "/[":
            index += 1
        tag = path[start:index]
        if not tag or len(tag) > 1024:
            return False
        if index < length and path[index] == "[":
            end = path.find("]", index + 1)
            if end < 0:
                return False
            body = path[index + 1 : end]
            index = end + 1
            if not body:
                return False
            if all("0" <= ch <= "9" for ch in body):
                if len(body) > 1 and body[0] == "0":
                    return False
                if _parse_u64(body, 10) is None:
                    return False
            elif body.startswith("text()="):
                pass
            elif body[0] == "@":
                if body.find("=") <= 1:
                    return False
            else:
                if body.find("=") <= 0:
                    return False
        segments += 1
        if index == length:
            break
        if path[index] != "/":
            return False
        index += 1
        if index >= length:
            return False
    return 1 <= segments <= MAX_XML_DEPTH


class _XmlFragmentValidator:
    """Well-formedness validator matching ``tools/vpatch_check.py``'s XML parser.

    Only validation is needed (fragments are never applied), but the checked
    rules match the reference parser: BOM/NUL rejection, entities, tag and
    attribute names, duplicate attributes, attribute count, nesting depth,
    node count and unterminated constructs.
    """

    _NAMED_ENTITIES = {
        "amp": "&",
        "lt": "<",
        "gt": ">",
        "quot": '"',
        "apos": "'",
    }

    def __init__(self, text: str) -> None:
        self.text = text
        self.index = 0
        self.nodes = 0
        self.top_level: list[tuple[str, str]] = []
        self._self_closing = False
        self._pending_name = ""

    def _bump(self) -> bool:
        self.nodes += 1
        return self.nodes <= MAX_XML_NODES

    def _starts(self, prefix: str) -> bool:
        return self.text.startswith(prefix, self.index)

    def _skip_ws(self) -> None:
        while self.index < len(self.text) and self.text[self.index] in " \t\r\n":
            self.index += 1

    def _read_name(self) -> Optional[str]:
        if self.index >= len(self.text):
            return None
        ch = self.text[self.index]
        code = ord(ch)
        if not (
            ("A" <= ch <= "Z")
            or ("a" <= ch <= "z")
            or ch in "_:"
            or code >= 0x80
        ):
            return None
        start = self.index
        self.index += 1
        while self.index < len(self.text):
            cur = self.text[self.index]
            cur_code = ord(cur)
            if not (
                ("A" <= cur <= "Z")
                or ("a" <= cur <= "z")
                or ("0" <= cur <= "9")
                or cur in "_:.-"
                or cur_code >= 0x80
            ):
                break
            self.index += 1
        if self.index - start > 1024:
            return None
        return self.text[start : self.index]

    def _read_entity(self) -> Optional[str]:
        semi = self.text.find(";", self.index)
        if semi < 0 or semi - self.index > 16:
            return None
        body = self.text[self.index : semi]
        self.index = semi + 1
        if body in self._NAMED_ENTITIES:
            return self._NAMED_ENTITIES[body]
        if not body or body[0] != "#":
            return None
        if len(body) >= 2 and body[1] in "xX":
            code = _parse_u64(body[2:], 16)
        else:
            code = _parse_u64(body[1:], 10)
        if code is None:
            return None
        if code == 0 or code > 0x10FFFF or 0xD800 <= code <= 0xDFFF:
            return None
        return chr(code)

    def _read_decoded(self, terminator: str) -> tuple[str, bool]:
        chars: list[str] = []
        while self.index < len(self.text):
            ch = self.text[self.index]
            if ch == terminator:
                return "".join(chars), True
            if ch == "<":
                return "", False
            if ch == "&":
                self.index += 1
                decoded = self._read_entity()
                if decoded is None:
                    return "", False
                chars.append(decoded)
                continue
            chars.append(ch)
            self.index += 1
        if terminator == "<":
            return "".join(chars), True
        return "", False

    def _parse_start_tag(self) -> bool:
        if self.index >= len(self.text) or self.text[self.index] != "<":
            return False
        self.index += 1
        name = self._read_name()
        if name is None:
            return False
        self._pending_name = name
        attrs: list[str] = []
        while self.index < len(self.text):
            self._skip_ws()
            if self.index >= len(self.text):
                return False
            ch = self.text[self.index]
            if ch == ">":
                self.index += 1
                self._self_closing = False
                return True
            if ch == "/":
                self.index += 1
                if self.index >= len(self.text) or self.text[self.index] != ">":
                    return False
                self.index += 1
                self._self_closing = True
                return True
            if len(attrs) >= MAX_ATTRS:
                return False
            attr_name = self._read_name()
            if attr_name is None or attr_name in attrs:
                return False
            attrs.append(attr_name)
            self._skip_ws()
            if self.index >= len(self.text) or self.text[self.index] != "=":
                return False
            self.index += 1
            self._skip_ws()
            if self.index >= len(self.text) or self.text[self.index] not in "\"'":
                return False
            quote = self.text[self.index]
            self.index += 1
            _decoded, ok = self._read_decoded(quote)
            if not ok:
                return False
            if self.index >= len(self.text) or self.text[self.index] != quote:
                return False
            self.index += 1
        return False

    def parse(self) -> bool:
        """Parse the whole fragment; True when well-formed."""
        text = self.text
        if text.startswith("\ufeff") or "\0" in text:
            return False
        stack: list[str] = []
        self.top_level = []
        while self.index < len(text):
            if text[self.index] != "<":
                decoded, ok = self._read_decoded("<")
                if not ok:
                    return False
                if decoded:
                    if not self._bump():
                        return False
                    if not stack:
                        self.top_level.append(("text", decoded))
                continue
            if self._starts("<!--"):
                self.index += 4
                end = text.find("-->", self.index)
                if end < 0:
                    return False
                self.index = end + 3
                if not self._bump():
                    return False
                if not stack:
                    self.top_level.append(("comment", ""))
                continue
            if self._starts("<![CDATA["):
                self.index += 9
                end = text.find("]]>", self.index)
                if end < 0:
                    return False
                self.index = end + 3
                if not self._bump():
                    return False
                if not stack:
                    self.top_level.append(("cdata", ""))
                continue
            if self._starts("<?"):
                self.index += 2
                end = text.find("?>", self.index)
                if end < 0:
                    return False
                self.index = end + 2
                if not self._bump():
                    return False
                if not stack:
                    self.top_level.append(("pi", ""))
                continue
            if self._starts("</"):
                self.index += 2
                name = self._read_name()
                if name is None:
                    return False
                self._skip_ws()
                if self.index >= len(text) or text[self.index] != ">":
                    return False
                self.index += 1
                if not stack or stack[-1] != name:
                    return False
                stack.pop()
                if not stack:
                    self.top_level.append(("element", ""))
                continue
            if self._starts("<!"):
                end = text.find(">", self.index)
                if end < 0:
                    return False
                self.index = end + 1
                if not self._bump():
                    return False
                if not stack:
                    self.top_level.append(("misc", ""))
                continue
            if not self._parse_start_tag():
                return False
            if not self._bump():
                return False
            if self._self_closing:
                if not stack:
                    self.top_level.append(("element", ""))
                continue
            if len(stack) >= MAX_XML_DEPTH:
                return False
            stack.append(self._pending_name)
        return not stack


def _valid_xml_fragment(fragment: str) -> bool:
    """Validate a fragment like ``extract_element`` in tools/vpatch_check.py."""
    if not isinstance(fragment, str):
        return False
    if _byte_len(fragment) > MAX_DOCUMENT_BYTES:
        return False
    validator = _XmlFragmentValidator(fragment)
    if not validator.parse():
        return False
    found = False
    for kind, content in validator.top_level:
        if kind == "text" and _trim_ws(content) == "":
            continue
        if kind != "element" or found:
            return False
        found = True
    return found


@dataclass(slots=True)
class _PatchOp:
    op: str
    path: str
    attr: str = ""
    has_attr: bool = False
    value: str = ""
    has_value: bool = False
    xml: str = ""
    has_xml: bool = False
    mask: str = ""
    has_mask: bool = False
    match_child: str = ""
    factor: float = 1.0
    has_factor: bool = False
    delta: float = 0.0
    has_delta: bool = False
    min_value: float = 0.0
    has_min: bool = False
    max_value: float = 0.0
    has_max: bool = False


@dataclass(slots=True)
class _PatchDocument:
    mod: str
    priority: int
    target: str
    source_path: str
    ops: list[_PatchOp]


def _check_patch_json_tree(value: Any, depth: int) -> bool:
    """Match ``_walk_containers`` in tools/vpatch_check.py (depth and finite numbers)."""
    if isinstance(value, dict):
        if depth >= MAX_JSON_DEPTH:
            return False
        return all(_check_patch_json_tree(child, depth + 1) for child in value.values())
    if isinstance(value, list):
        if depth >= MAX_JSON_DEPTH:
            return False
        return all(_check_patch_json_tree(child, depth + 1) for child in value)
    if isinstance(value, float) and not math.isfinite(value):
        return False
    return True


def _parse_op(obj: Any) -> Optional[_PatchOp]:
    """Validate one op like ``_fill_op`` in tools/vpatch_check.py."""
    if not isinstance(obj, dict):
        return None
    errors = False
    for key in _STRING_OP_FIELDS:
        if key in obj and not isinstance(obj[key], str):
            errors = True

    numbers: dict[str, tuple[Optional[float], bool]] = {}
    for key in _NUMBER_OP_FIELDS:
        if key not in obj:
            numbers[key] = (None, False)
            continue
        value = obj[key]
        if isinstance(value, bool) or not isinstance(value, (int, float)):
            errors = True
            numbers[key] = (None, False)
            continue
        try:
            number = float(value)
        except (OverflowError, ValueError):
            errors = True
            numbers[key] = (None, False)
            continue
        if not math.isfinite(number):
            errors = True
            numbers[key] = (None, False)
            continue
        numbers[key] = (number, True)

    op_name = obj.get("op")
    if not isinstance(op_name, str):
        errors = True
        op_name = None
    path = obj.get("path")
    if not isinstance(path, str):
        errors = True
        path = None
    if op_name is not None and op_name not in PATCH_OPS:
        errors = True
    if path is not None and not _valid_selector_path(path):
        errors = True
    if errors or op_name is None or path is None:
        return None

    op = _PatchOp(op=op_name, path=path)
    if "attr" in obj and isinstance(obj["attr"], str):
        op.has_attr = True
        op.attr = obj["attr"]
    if "value" in obj and isinstance(obj["value"], str):
        op.has_value = True
        op.value = obj["value"]
    if "xml" in obj and isinstance(obj["xml"], str):
        op.has_xml = True
        op.xml = obj["xml"]
    if "mask" in obj and isinstance(obj["mask"], str):
        op.has_mask = True
        op.mask = obj["mask"]
    if "match_child" in obj and isinstance(obj["match_child"], str):
        op.match_child = obj["match_child"]
    for key, attr_name, flag in (
        ("factor", "factor", "has_factor"),
        ("delta", "delta", "has_delta"),
        ("min", "min_value", "has_min"),
        ("max", "max_value", "has_max"),
    ):
        number, present = numbers[key]
        if present and number is not None:
            setattr(op, attr_name, number)
            setattr(op, flag, True)

    if op_name == "set_attr":
        if not op.has_attr or not op.attr or not op.has_value:
            return None
    elif op_name == "scale_attr":
        if not op.attr or not op.has_factor:
            return None
    elif op_name == "add_attr":
        if not op.attr or not op.has_delta:
            return None
    elif op_name == "set_text":
        if not op.has_value:
            return None
    elif op_name in ("bitset_set", "bitset_clear"):
        if not op.has_mask or _parse_mask(op.mask) is None:
            return None
    elif op_name == "append_child":
        if not op.has_xml or not _valid_xml_fragment(op.xml):
            return None
    elif op_name == "upsert_item":
        if not op.match_child or not op.has_xml or not _valid_xml_fragment(op.xml):
            return None

    if op.has_min and op.has_max and op.min_value > op.max_value:
        return None
    return op


def _parse_patch_document(source: str, obj: Any) -> Optional[_PatchDocument]:
    """Validate a parsed patch object like ``parse_patch_text``."""
    if not isinstance(source, str):
        return None
    if "\0" in source or _byte_len(source) > 4096:
        return None
    if not isinstance(obj, dict):
        return None
    if not _check_patch_json_tree(obj, 0):
        return None

    schema = obj.get("schema")
    if not isinstance(schema, str) or schema != XML_PATCH_SCHEMA:
        return None

    mod = obj.get("mod")
    if not isinstance(mod, str) or not mod or _byte_len(mod) > 256:
        return None

    target_raw = obj.get("target")
    if not isinstance(target_raw, str):
        return None
    target = _normalize_vfs_path(target_raw)
    if target is None:
        return None

    priority = 0
    if "priority" in obj:
        raw_priority = obj["priority"]
        if isinstance(raw_priority, bool) or not isinstance(raw_priority, int):
            return None
        if raw_priority < INT_MIN or raw_priority > INT_MAX:
            return None
        priority = raw_priority

    ops_value = obj.get("ops")
    if not isinstance(ops_value, list) or len(ops_value) > MAX_OPS:
        return None
    ops: list[_PatchOp] = []
    for item in ops_value:
        op = _parse_op(item)
        if op is None:
            return None
        ops.append(op)

    return _PatchDocument(
        mod=mod,
        priority=priority,
        target=target,
        source_path=source,
        ops=ops,
    )


def _load_patch_file(path: Path) -> Optional[dict[str, Any]]:
    """Read and JSON-decode one .vpatch.json file like vpatch_check's loader."""
    try:
        data = path.read_bytes()
    except OSError:
        return None
    if len(data) > MAX_DOCUMENT_BYTES:
        return None
    if data.startswith(b"\xef"):
        return None
    if b"\x00" in data:
        return None
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError:
        return None
    if text.startswith("\ufeff"):
        return None
    if _byte_len(text) > MAX_DOCUMENT_BYTES:
        return None

    def _reject_constant(name: str) -> Any:
        raise ValueError(f"non-finite number {name}")

    try:
        root = json.loads(text, parse_constant=_reject_constant)
    except (ValueError, RecursionError):
        return None
    if not isinstance(root, dict):
        return None
    return root


# ---------------------------------------------------------------------------
# Conflict detection (exact port of tools/vpatch_check.py find_conflicts)
# ---------------------------------------------------------------------------


@dataclass(slots=True)
class _BitTouch:
    mod: str
    source: str
    sets: int = 0
    clears: int = 0
    set_parts: list[tuple[int, str]] = field(default_factory=list)
    clear_parts: list[tuple[int, str]] = field(default_factory=list)


def _note_destructive(
    conflicts: list[PresetConflict],
    writers: dict[tuple[str, str], tuple[str, str]],
    target: str,
    path: str,
    field_name: str,
    mod: str,
    source: str,
    detail: str,
) -> None:
    key = (path, field_name)
    earlier = writers.get(key)
    if earlier is not None and earlier[0] != mod:
        conflicts.append(
            PresetConflict(
                target=target,
                path=path,
                field=field_name,
                mod_a=earlier[0],
                mod_b=mod,
                detail=detail,
                source_a=earlier[1],
                source_b=source,
            )
        )
    writers[key] = (mod, source)


def _note_bits(
    conflicts: list[PresetConflict],
    touches_map: dict[tuple[str, str], list[_BitTouch]],
    target: str,
    path: str,
    field_name: str,
    mod: str,
    source: str,
    setting: bool,
    mask: int,
) -> None:
    key = (path, field_name)
    touches = touches_map.setdefault(key, [])
    for touch in touches:
        if touch.mod == mod:
            continue
        overlap = (mask & touch.clears) if setting else (mask & touch.sets)
        if overlap:
            parts = touch.clear_parts if setting else touch.set_parts
            source_a = touch.source
            for part_mask, part_source in parts:
                if part_mask & overlap:
                    source_a = part_source
                    break
            conflicts.append(
                PresetConflict(
                    target=target,
                    path=path,
                    field=field_name,
                    mod_a=touch.mod,
                    mod_b=mod,
                    detail="bitset overlap",
                    source_a=source_a,
                    source_b=source,
                )
            )
    for touch in touches:
        if touch.mod == mod:
            if setting:
                touch.sets |= mask
                touch.set_parts.append((mask, source))
            else:
                touch.clears |= mask
                touch.clear_parts.append((mask, source))
            return
    created = _BitTouch(mod=mod, source=source)
    if setting:
        created.sets = mask
        created.set_parts.append((mask, source))
    else:
        created.clears = mask
        created.clear_parts.append((mask, source))
    touches.append(created)


def _find_conflicts(docs: list[_PatchDocument]) -> list[PresetConflict]:
    """Port of ``find_conflicts`` in tools/vpatch_check.py."""
    grouped: dict[str, list[_PatchDocument]] = {}
    for doc in docs:
        grouped.setdefault(doc.target, []).append(doc)
    conflicts: list[PresetConflict] = []
    for target in sorted(grouped):
        writers: dict[tuple[str, str], tuple[str, str]] = {}
        bits: dict[tuple[str, str], list[_BitTouch]] = {}
        ordered = sorted(
            grouped[target],
            key=lambda doc: (doc.priority, doc.mod, doc.source_path),
        )
        for doc in ordered:
            for op in doc.ops:
                if op.op == "set_attr":
                    _note_destructive(
                        conflicts,
                        writers,
                        target,
                        op.path,
                        "@" + op.attr,
                        doc.mod,
                        doc.source_path,
                        "set_attr",
                    )
                elif op.op == "set_text":
                    _note_destructive(
                        conflicts,
                        writers,
                        target,
                        op.path,
                        "#text",
                        doc.mod,
                        doc.source_path,
                        "set_text",
                    )
                elif op.op == "remove_node":
                    _note_destructive(
                        conflicts,
                        writers,
                        target,
                        op.path,
                        "#node",
                        doc.mod,
                        doc.source_path,
                        "remove_node",
                    )
                elif op.op in ("bitset_set", "bitset_clear"):
                    field_name = "@" + op.attr if op.has_attr and op.attr else "#text"
                    mask = _parse_mask(op.mask)
                    if mask is None:
                        continue
                    _note_bits(
                        conflicts,
                        bits,
                        target,
                        op.path,
                        field_name,
                        doc.mod,
                        doc.source_path,
                        op.op == "bitset_set",
                        mask,
                    )
    return conflicts


def patch_conflicts(
    documents: Sequence[tuple[str, dict[str, Any]]],
) -> list[PresetConflict]:
    """Report destructive multi-mod overlaps for parsed ``.vpatch.json`` documents.

    Each item is ``(source_path, parsed_json_object)``. Documents are validated
    like ``vise.xml_patch.v1`` and invalid ones are skipped silently, matching
    how ``tools/vpatch_check.py conflicts`` ignores unreadable/invalid files.
    Results are ordered exactly like ``find_conflicts``: targets sorted, then
    documents by ``(priority, mod, source_path)``, then ops in document order.
    """
    parsed: list[_PatchDocument] = []
    for source, payload in documents:
        if not isinstance(source, str):
            source = str(source)
        doc = _parse_patch_document(source, payload)
        if doc is not None:
            parsed.append(doc)
    return _find_conflicts(parsed)


def _normalize_rel(rel: str) -> str:
    """``xml_preset_registry.hpp detail::normalize_rel``."""
    out = rel.replace("\\", "/")
    while out.startswith("/"):
        out = out[1:]
    if out.startswith("./"):
        out = out[2:]
    return out


def _rel_has_dotdot_or_control(rel: str) -> bool:
    """``xml_preset_registry.hpp detail::rel_has_dotdot_or_control``."""
    if not rel or _contains_control(rel):
        return True
    for segment in rel.split("/"):
        if segment in ("", ".", ".."):
            return True
    return False


def _is_patch_enabled(rel_path: str, presets: Sequence[PresetInfo]) -> bool:
    """Replicate ``PresetRegistry::is_patch_file_enabled`` for one patch path."""
    normalized = _normalize_rel(rel_path)
    if _rel_has_dotdot_or_control(normalized):
        return False
    owned = False
    enabled = False
    for preset in presets:
        for file_name in preset.patches:
            full = preset.relative_dir
            if full:
                full += "/"
            full += file_name
            if full == normalized:
                owned = True
                if preset.enabled:
                    enabled = True
    if not owned:
        return True
    return enabled


def detect_patch_conflicts(
    mods_root: Path,
    *,
    enabled_only: bool = False,
    packages_root: Optional[Path] = None,
) -> list[PresetConflict]:
    """Scan ``mods_root`` (and optional active packages) for ``.vpatch.json`` conflicts.

    With ``enabled_only=True`` patch files owned by a disabled preset are
    skipped (replicating ``PresetRegistry::is_patch_file_enabled``); standalone
    patches always stay active. Active package patches use the
    ``@pkg/<id>/patches/...`` relative prefix matching C++ ``XmlPatchStore``.
    """
    mods_root = Path(mods_root)
    has_mods = not _is_link(mods_root) and mods_root.is_dir()
    pkg_patch_dirs = _iter_active_package_patch_dirs(packages_root)
    if not has_mods and not pkg_patch_dirs:
        return []

    found_entries: list[tuple[str, Path]] = []
    if has_mods:
        for dirpath, dirnames, filenames in os.walk(mods_root, followlinks=False):
            dirnames.sort()
            for name in sorted(filenames):
                if name.endswith(".vpatch.json"):
                    full = Path(dirpath) / name
                    try:
                        relative = full.relative_to(mods_root).as_posix()
                    except ValueError:
                        relative = full.as_posix()
                    found_entries.append((relative, full))

    for pkg_id, patches_dir in pkg_patch_dirs:
        for dirpath, dirnames, filenames in os.walk(patches_dir, followlinks=False):
            cur = Path(dirpath)
            dirnames[:] = sorted(
                d for d in dirnames if not d.startswith(".") and not _is_link(cur / d)
            )
            for name in sorted(filenames):
                if not name.endswith(".vpatch.json"):
                    continue
                full = cur / name
                if _is_link(full):
                    continue
                rel_inside = full.relative_to(patches_dir).as_posix()
                found_entries.append((f"@pkg/{pkg_id}/patches/{rel_inside}", full))

    if not found_entries:
        return []

    presets: list[PresetInfo] = (
        scan_presets(mods_root, packages_root=packages_root) if enabled_only else []
    )
    documents: list[tuple[str, dict[str, Any]]] = []
    for relative, path in found_entries:
        if enabled_only and not _is_patch_enabled(relative, presets):
            continue
        payload = _load_patch_file(path)
        if payload is None:
            continue
        documents.append((relative, payload))
    return patch_conflicts(documents)
