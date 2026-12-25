"""Shared data models and error types for VISE Manager.

Owned by the orchestrator. Every module and the UI rely on these shapes, so
do not rename fields or move classes. Backend modules may add helpers inside
their own modules.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Optional

APP_NAME = "VISE Manager"
APP_VERSION = "1.0.0"

BUNDLE_MANIFEST_SCHEMA = "vise.bundle_manifest.v1"
LEGACY_BUNDLE_MANIFEST_SCHEMAS: frozenset[str] = frozenset({"vise.runner_bundle.v1"})
ACCEPTED_BUNDLE_MANIFEST_SCHEMAS: frozenset[str] = frozenset(
    {BUNDLE_MANIFEST_SCHEMA, *LEGACY_BUNDLE_MANIFEST_SCHEMAS}
)
PRESET_MANIFEST_SCHEMA = "vise.xml_preset.v1"
PRESET_STATE_SCHEMA = "vise.xml_preset_state.v1"
XML_PATCH_SCHEMA = "vise.xml_patch.v1"
MOD_PACKAGE_SCHEMA = "vise.mod.v1"
REPORT_BUNDLE_SCHEMA = "vise.report_bundle.v1"


class ViseManagerError(Exception):
    """Base class for expected VISE Manager errors (safe to show in the UI)."""


class RunnerError(ViseManagerError):
    """Runner detection or custom runner validation failed."""


class UpdateError(ViseManagerError):
    """Release lookup or bundle update failed."""


class IniError(ViseManagerError):
    """vise.ini editing failed."""


class ModToggleError(ViseManagerError):
    """Plugin/script/proxy toggle failed."""


class PresetError(ViseManagerError):
    """Preset manifest, state, or patch handling failed."""


class LogTailError(ViseManagerError):
    """Log reading or report bundling failed."""


# ---------------------------------------------------------------------------
# Subagent 1: runners + updater
# ---------------------------------------------------------------------------


@dataclass(slots=True)
class RunnerInstall:
    """One detected runner directory that can host (or hosts) VISE."""

    id: str                      # stable slug, e.g. "bogdy-1.0.2.1", "vodka", "revictory", "custom-<8hex>"
    launcher: str                # "Bogdy" | "VODKA" | "ReVictory" | "Custom"
    label: str                   # friendly display name, e.g. "VIctory/Bogdy 1.0.2.1"
    runner_dir: Path             # folder holding xinput1_4.dll(.off) / vise_core.dll
    launcher_dir: Optional[Path] = None  # launcher/version root when known
    runner_exe: Optional[Path] = None    # best-effort runner executable
    detected_by: str = ""        # "bogdy-versions" | "vodka-config" | "revictory" | "custom"
    source_path: Optional[Path] = None   # config file / folder that matched
    is_custom: bool = False


@dataclass(slots=True)
class InstalledBundle:
    """What is currently installed in one runner directory."""

    version: Optional[str] = None
    abi: Optional[str] = None
    target_build: Optional[str] = None
    platform: Optional[str] = None
    manifest: dict[str, Any] = field(default_factory=dict)
    enabled: bool = False        # True when xinput1_4.dll exists (VISE proxy on)
    has_ini: bool = False
    has_log: bool = False
    plugin_count: int = 0        # active plugins/*.asi
    disabled_plugin_count: int = 0
    script_count: int = 0        # active scripts/*.luau
    disabled_script_count: int = 0
    error: Optional[str] = None  # set when vise-bundle.json is missing/invalid


@dataclass(slots=True)
class ReleaseInfo:
    """Latest stable VISE release resolved from GitHub."""

    tag: str                     # e.g. "v0.9.9"
    version: str                 # normalized, without leading "v": "0.9.9"
    name: str = ""
    html_url: str = ""
    published_at: str = ""
    notes: str = ""              # release body (markdown)
    asset_name: str = ""         # VISE-Runner-Bundle-<ver>-windows-x64.zip
    asset_url: str = ""          # browser_download_url
    asset_size: int = 0
    prerelease: bool = False


@dataclass(slots=True)
class UpdatePlan:
    install_id: str
    runner_dir: Path
    current_version: Optional[str]
    latest_version: str
    needs_update: bool
    release: ReleaseInfo
    reason: str = ""


@dataclass(slots=True)
class UpdateResult:
    ok: bool = False
    updated: bool = False
    from_version: Optional[str] = None
    to_version: Optional[str] = None
    backup_dir: Optional[Path] = None
    downloaded_asset: Optional[Path] = None
    files_written: list[str] = field(default_factory=list)
    files_preserved: list[str] = field(default_factory=list)
    migrated_mods: list[str] = field(default_factory=list)
    parked_conflicts: list[str] = field(default_factory=list)
    existing_summary: dict[str, int] = field(default_factory=dict)
    error: Optional[str] = None
    log: list[str] = field(default_factory=list)


# ---------------------------------------------------------------------------
# Subagent 2: vise.ini, plugins/scripts, XML presets
# ---------------------------------------------------------------------------


@dataclass(slots=True)
class IniEntry:
    """One key = value assignment in vise.ini (parsed, lossless view)."""

    section: str
    key: str
    value: str                   # logical value (quotes stripped, trimmed)
    raw_value: str               # exact value text as it appears (trimmed, quotes kept)
    line_no: int                 # 0-based line index in the document
    raw: str = ""                # original line without line ending
    inline_comment: Optional[str] = None


@dataclass(slots=True)
class PluginItem:
    name: str                    # basename, e.g. "vise-menu.asi"
    path: Path                   # current absolute path
    enabled: bool
    size: int = 0


@dataclass(slots=True)
class ScriptItem:
    name: str                    # basename, e.g. "example.luau"
    path: Path
    enabled: bool
    relative: str = ""           # relative to scripts/ (or scripts/.disabled/)
    size: int = 0
    is_module: bool = False


@dataclass(slots=True)
class AssetItem:
    """One installed model, texture, animation, package, or VFS override asset."""

    name: str                    # display filename or package name
    category: str                # "model" | "texture" | "anim" | "stream" | "package" | "override"
    path: Path                   # current absolute path
    relative: str                # relative POSIX path under its category root
    enabled: bool
    size: int = 0
    detail: str = ""             # location/version badge, e.g. "mods/stream" or "v1.0.0"
    toggleable: bool = True


@dataclass(slots=True)
class PresetInfo:
    """One vise.xml_preset.v1 preset discovered under mods/patches/."""

    id: str
    title: str
    description: str
    group: str
    conflicts_with: list[str]
    default_enabled: bool
    enabled: bool
    preset_dir: Path             # folder containing preset.json
    relative_dir: str            # relative to mods/, POSIX separators
    patches: list[str]           # declared patch filenames in preset order
    missing_patches: list[str] = field(default_factory=list)


@dataclass(slots=True)
class PresetConflict:
    """A multi-mod destructive overlap, matching tools/vpatch_check.py."""

    target: str
    path: str
    field: str
    mod_a: str
    mod_b: str
    detail: str
    source_a: str = ""           # patch file path relative to runner or mods root
    source_b: str = ""


# ---------------------------------------------------------------------------
# Subagent 3: log tail + bug report bundle
# ---------------------------------------------------------------------------


@dataclass(slots=True)
class LogLine:
    number: int                  # 1-based line number in the file
    raw: str                     # full original line without line ending
    level: str                   # "ERROR" | "WARN" | "INFO" | "DEBUG" | "TRACE" | "OTHER"
    plugin: str = ""             # source tag like "vise-vfs" when present, else ""
    message: str = ""            # remaining message text
