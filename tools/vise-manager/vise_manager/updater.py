"""VISE release lookup and atomic bundle updates.

Implements Contract 1 from ``ARCHITECTURE.md`` using only the Python standard
library. Network access is injectable (``opener`` / ``fetch_bytes``) so the whole
update pipeline can be exercised offline.
"""

from __future__ import annotations

import fnmatch
import hashlib
import json
import os
import re
import shutil
import stat
import urllib.error
import urllib.parse
import urllib.request
import uuid
import zipfile
from dataclasses import dataclass
from datetime import datetime, timezone
from http.client import HTTPException
from pathlib import Path
from typing import Any, Callable, Mapping, Sequence, TypeVar

from .hub import normalize_hub_url
from .mods import summarize_existing_mods
from .models import (
    ACCEPTED_BUNDLE_MANIFEST_SCHEMAS,
    APP_VERSION,
    BUNDLE_MANIFEST_SCHEMA,
    InstalledBundle,
    ReleaseInfo,
    RunnerInstall,
    UpdateError,
    UpdatePlan,
    UpdateResult,
)
from .runners import (
    MANIFEST_FILE_NAME,
    PROXY_DISABLED_NAME,
    PROXY_ENABLED_NAME,
    detect_script_hook_host,
    find_runner_exe,
    inspect_install,
    script_hook_guidance,
)

GITHUB_API_URL = "https://api.github.com/repos/letilav0/VISE/releases/latest"
WINDOWS_ASSET_RE = re.compile(r"^VISE-Runner-Bundle-(\d+(?:\.\d+){1,3})-windows-x64\.zip$")

USER_AGENT = f"VISE-Manager/{APP_VERSION}"
DOWNLOAD_TIMEOUT = 30.0
SHA256SUMS_NAME = "SHA256SUMS.txt"
_RELEASE_API_PATH = "/api/v1/releases/"
_SHA256_RE = re.compile(r"[0-9a-fA-F]{64}")
_Release = TypeVar("_Release")

_VERSION_RE = re.compile(r"^\d+(?:\.\d+)*$")
_DRIVE_PREFIX_RE = re.compile(r"^[A-Za-z]:")
_CHECKSUM_LINE_RE = re.compile(r"^([0-9a-fA-F]{64})[ \t]+\*?(.+?)\s*$")
_UNSAFE_COMPONENT_RE = re.compile(r"[^A-Za-z0-9._-]+")

_ALLOWED_ROOT_FILES = frozenset(
    {
        "xinput1_4.dll",
        "xinput1_4.dll.off",
        "vise_core.dll",
        "vicehook.dll",
        "vise-bundle.json",
        "sha256sums.txt",
    }
)

PRE_VISE_PROXY_BACKUP_NAME = "xinput1_4.dll.pre-vise.bak"
_DEFAULT_VICEHOOK_INI = "[keys]\r\nreload_key=145\r\n"


def _ensure_vicehook_ini_reload_key(raw: bytes) -> bytes | None:
    """Return updated ViceHook.ini bytes with reload_key=145 under [keys], or None if already set."""
    text = raw.decode("utf-8", errors="replace")
    newline = "\r\n" if "\r\n" in text else "\n"
    lines = text.splitlines()
    in_keys = False
    keys_header_idx: int | None = None
    for idx, line in enumerate(lines):
        stripped = line.strip()
        if stripped.startswith("[") and stripped.endswith("]"):
            section = stripped[1:-1].strip().lower()
            in_keys = section == "keys"
            if in_keys and keys_header_idx is None:
                keys_header_idx = idx
            continue
        if in_keys and re.match(r"^\s*reload_key\s*=", line, flags=re.IGNORECASE):
            return None
    if keys_header_idx is not None:
        out_lines = list(lines[: keys_header_idx + 1]) + ["reload_key=145"] + list(lines[keys_header_idx + 1 :])
    else:
        out_lines = list(lines)
        if out_lines and out_lines[-1].strip():
            out_lines.append("")
        out_lines.extend(["[keys]", "reload_key=145"])
    return (newline.join(out_lines) + newline).encode("utf-8")
_BOGDY_LAUNCHER_MARKER = ".victory-launcher-bogdy-menu.txt"
_EXTERNAL_DISABLED_DIR = "mods_disabled_external"
_RESERVED_MODS_DATA_DIRS = frozenset(
    {
        "stream",
        "textures",
        "patches",
        "common",
        "platform",
        "g",
        "update",
        "x64",
        "data",
        "bogdymenu",
        ".disabled",
        ".vise_cache",
    }
)


@dataclass(slots=True)
class RunnerReleaseInfo(ReleaseInfo):
    sha256: str = ""
    checksums_url: str = ""
    checksums_sha256: str = ""
    mirror_url: str = ""

    @property
    def source(self) -> str:
        return "mirror" if self.mirror_url else "github"


def find_running_runner_processes(runner_dir: Path) -> list[str]:
    """Return executable names of running processes launched from ``runner_dir``.

    Uses Win32 Toolhelp + QueryFullProcessImageNameW on Windows (no subprocesses,
    zero external dependencies). Returns an empty list on non-Windows or on any
    system inspection error.
    """
    if os.name != "nt":
        return []
    try:
        import ctypes
        from ctypes import wintypes

        target = os.path.normcase(str(Path(runner_dir).resolve())).rstrip("\\/")
        if not target:
            return []
        target_prefix = target + os.sep

        TH32CS_SNAPPROCESS = 0x00000002
        PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
        INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value

        class PROCESSENTRY32W(ctypes.Structure):
            _fields_ = [
                ("dwSize", wintypes.DWORD),
                ("cntUsage", wintypes.DWORD),
                ("th32ProcessID", wintypes.DWORD),
                ("th32DefaultHeapID", ctypes.c_void_p),
                ("th32ModuleID", wintypes.DWORD),
                ("cntThreads", wintypes.DWORD),
                ("th32ParentProcessID", wintypes.DWORD),
                ("pcPriClassBase", wintypes.LONG),
                ("dwFlags", wintypes.DWORD),
                ("szExeFile", wintypes.WCHAR * 260),
            ]

        k32 = ctypes.windll.kernel32
        snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
        if not snap or snap == INVALID_HANDLE_VALUE:
            return []
        found: list[str] = []
        seen: set[str] = set()
        try:
            entry = PROCESSENTRY32W()
            entry.dwSize = ctypes.sizeof(PROCESSENTRY32W)
            if not k32.Process32FirstW(snap, ctypes.byref(entry)):
                return []
            while True:
                pid = int(entry.th32ProcessID)
                if pid > 4 and pid != os.getpid():
                    proc = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
                    if proc:
                        try:
                            buf = ctypes.create_unicode_buffer(1024)
                            size = wintypes.DWORD(len(buf))
                            if k32.QueryFullProcessImageNameW(proc, 0, buf, ctypes.byref(size)):
                                proc_path = os.path.normcase(buf.value)
                                if proc_path.startswith(target_prefix):
                                    exe_name = Path(buf.value).name
                                    low = exe_name.lower()
                                    if low not in seen:
                                        seen.add(low)
                                        found.append(exe_name)
                        finally:
                            k32.CloseHandle(proc)
                if not k32.Process32NextW(snap, ctypes.byref(entry)):
                    break
        finally:
            k32.CloseHandle(snap)
        return sorted(found, key=str.lower)
    except Exception:
        return []


# ---------------------------------------------------------------------------
# Version helpers
# ---------------------------------------------------------------------------


def _parse_version(value: str | None) -> tuple[int, ...] | None:
    """Parse a dotted numeric version into a tuple; return ``None`` when invalid."""
    if not isinstance(value, str):
        return None
    text = value.strip()
    if not text:
        return None
    if text[:1] in ("v", "V"):
        text = text[1:]
    if not _VERSION_RE.match(text):
        return None
    try:
        return tuple(int(part) for part in text.split("."))
    except ValueError:
        return None


def _compare_versions(left: tuple[int, ...], right: tuple[int, ...]) -> int:
    """Compare version tuples numerically, padding the shorter one with zeros."""
    width = max(len(left), len(right))
    padded_left = left + (0,) * (width - len(left))
    padded_right = right + (0,) * (width - len(right))
    return (padded_left > padded_right) - (padded_left < padded_right)


# ---------------------------------------------------------------------------
# Release lookup
# ---------------------------------------------------------------------------


def _read_response(response: Any) -> bytes | str:
    """Read a response object, supporting context-manager responses."""
    if hasattr(response, "__enter__"):
        with response as entered:
            return entered.read()
    try:
        return response.read()
    finally:
        close = getattr(response, "close", None)
        if callable(close):
            close()


def _str_field(value: Any) -> str:
    return value if isinstance(value, str) else ""


def _read_release_json(url: str, accept: str, timeout: float, open_url: Callable) -> dict[str, Any]:
    request = urllib.request.Request(
        url,
        headers={"Accept": accept, "User-Agent": USER_AGENT},
        method="GET",
    )
    payload = _read_response(open_url(request, timeout=timeout))
    if isinstance(payload, (bytes, bytearray)):
        try:
            text = bytes(payload).decode("utf-8-sig")
        except UnicodeError as exc:
            raise UpdateError(f"Release response was not valid UTF-8: {exc}") from exc
    elif isinstance(payload, str):
        text = payload.lstrip("\ufeff")
    else:
        raise UpdateError("Release response was empty")

    try:
        data = json.loads(text)
    except (ValueError, RecursionError) as exc:
        raise UpdateError(f"Release response was not valid JSON: {exc}") from exc
    if not isinstance(data, dict):
        raise UpdateError("Release response was not a JSON object")
    return data


def _fetch_release(
    parse: Callable[[dict[str, Any], str], _Release],
    timeout: float,
    opener: Any,
    hub_url: str | None,
    on_fallback: Callable[[str], None] | None,
) -> _Release:
    try:
        open_url = urllib.request.urlopen if opener is None else opener.open
        data = _read_release_json(GITHUB_API_URL, "application/vnd.github+json", timeout, open_url)
    except urllib.error.HTTPError as exc:
        reason = f"HTTP {exc.code} {exc.reason}"
        exc.close()
        if exc.code not in (403, 404, 451) and not 500 <= exc.code <= 599:
            raise UpdateError(f"GitHub release lookup failed: {reason}") from exc
    except urllib.error.URLError as exc:
        reason = str(exc.reason)
    except (OSError, HTTPException) as exc:
        reason = str(exc) or type(exc).__name__
    except Exception as exc:
        raise UpdateError(f"GitHub release lookup failed: {exc}") from exc
    else:
        return parse(data, "")

    try:
        mirror_url = normalize_hub_url(hub_url if hub_url is not None else os.environ.get("VISE_HUB_URL"))
        latest_url = mirror_url + _RELEASE_API_PATH + "latest"
        _validate_release_url(latest_url, mirror_url)
        if on_fallback is not None:
            on_fallback(f"GitHub unavailable ({reason}); using {mirror_url}")
        data = _read_release_json(latest_url, "application/json", timeout, open_url)
        return parse(data, mirror_url)
    except Exception as exc:
        raise UpdateError(f"GitHub release lookup failed: {reason}; mirror lookup failed: {exc}") from exc


def _asset_sha256(asset: Mapping[str, Any], mirror_url: str) -> str:
    if not mirror_url or "sha256" not in asset:
        return ""
    value = asset["sha256"]
    if not isinstance(value, str) or not _SHA256_RE.fullmatch(value):
        raise UpdateError(f"Invalid mirror SHA-256 for {asset.get('name')!r}")
    return value.lower()


def fetch_latest_release(
    timeout: float = 15.0,
    opener: Any = None,
    *,
    hub_url: str | None = None,
    on_fallback: Callable[[str], None] | None = None,
) -> RunnerReleaseInfo:
    """Fetch the latest Windows bundle from GitHub, falling back to the hub on outages."""
    return _fetch_release(_parse_runner_release, timeout, opener, hub_url, on_fallback)


def _parse_runner_release(data: dict[str, Any], mirror_url: str) -> RunnerReleaseInfo:
    tag = data.get("tag_name")
    if not isinstance(tag, str) or not tag.strip():
        raise UpdateError("Release is missing tag_name")
    tag = tag.strip()
    version = tag[1:] if tag[:1] in ("v", "V") else tag
    version = version.strip()
    if not version:
        raise UpdateError("Release tag_name does not contain a version")

    assets = data.get("assets")
    if not isinstance(assets, list):
        raise UpdateError("Release has no assets")
    selected: Mapping[str, Any] | None = None
    checksums: Mapping[str, Any] = {}
    for asset in assets:
        if not isinstance(asset, dict):
            continue
        name = asset.get("name")
        if name == SHA256SUMS_NAME:
            checksums = asset
        elif selected is None and isinstance(name, str) and WINDOWS_ASSET_RE.match(name):
            selected = asset
    if selected is None:
        raise UpdateError(f"No Windows x64 bundle asset found in release {tag}")

    asset_name = _str_field(selected.get("name"))
    asset_url = selected.get("browser_download_url")
    if not isinstance(asset_url, str) or not asset_url.strip():
        raise UpdateError(f"Release asset {asset_name!r} has no browser_download_url")
    raw_size = selected.get("size")
    asset_size = (
        raw_size
        if isinstance(raw_size, int) and not isinstance(raw_size, bool) and raw_size >= 0
        else 0
    )

    checksums_url = _str_field(checksums.get("browser_download_url")).strip()
    if checksums and not checksums_url:
        raise UpdateError(f"{SHA256SUMS_NAME} has no browser_download_url")

    return RunnerReleaseInfo(
        tag=tag,
        version=version,
        name=_str_field(data.get("name")),
        html_url=_str_field(data.get("html_url")),
        published_at=_str_field(data.get("published_at")),
        notes=_str_field(data.get("body")),
        asset_name=asset_name,
        asset_url=asset_url.strip(),
        asset_size=asset_size,
        prerelease=bool(data.get("prerelease", False)),
        checksums_url=checksums_url,
        sha256=_asset_sha256(selected, mirror_url),
        checksums_sha256=_asset_sha256(checksums, mirror_url),
        mirror_url=mirror_url,
    )


# ---------------------------------------------------------------------------
# Update planning
# ---------------------------------------------------------------------------


def plan_update(install: RunnerInstall, bundle: InstalledBundle | None, release: ReleaseInfo) -> UpdatePlan:
    """Compare the installed bundle with the latest release and build an UpdatePlan.

    Versions are compared numerically (so ``0.9.10 > 0.9.8``). A missing manifest,
    an unparseable installed version, a newer release, or differing/incomplete ABI
    or build metadata all request an update. A clearly newer local version is not
    downgraded. Raises :class:`UpdateError` when the release version is invalid.
    """
    latest_v = _parse_version(release.version)
    if latest_v is None:
        raise UpdateError(f"Latest release version is not valid: {release.version!r}")

    current = bundle.version if bundle is not None else None
    script_hook_host = detect_script_hook_host(install.runner_dir)
    if script_hook_host is None and install.launcher.strip().lower() in ("coroq", "kelvaroq"):
        script_hook_host = "Coroq" if install.launcher.strip().lower() == "coroq" else "Kelvaroq"
    if script_hook_host is not None:
        return UpdatePlan(
            install_id=install.id,
            runner_dir=install.runner_dir,
            current_version=current if isinstance(current, str) and current.strip() else None,
            latest_version=release.version,
            needs_update=False,
            release=release,
            reason=script_hook_guidance(script_hook_host),
        )

    current_v = _parse_version(current) if isinstance(current, str) else None
    manifest_missing = bundle is None or not isinstance(current, str) or not current.strip()

    abi_or_build_differs = bundle is not None and (
        not bundle.abi
        or not bundle.target_build
        or (bundle.platform is not None and bundle.platform.lower() != "windows-x64")
    )

    if manifest_missing:
        needs_update = True
        reason = f"VISE is not installed (manifest missing); latest release is {release.version}."
    elif current_v is None:
        needs_update = True
        reason = f"Installed version {current!r} could not be parsed; latest release is {release.version}."
    else:
        comparison = _compare_versions(latest_v, current_v)
        if comparison > 0:
            needs_update = True
            reason = f"Update available: {current} -> {release.version}."
        elif comparison == 0 and abi_or_build_differs:
            needs_update = True
            reason = (
                f"Installed ABI/build metadata is incomplete or differs from a Windows x64 bundle; "
                f"reinstall release {release.version}."
            )
        elif comparison == 0:
            needs_update = False
            reason = f"VISE {current} is up to date."
        else:
            needs_update = False
            reason = f"Installed version {current} is newer than the latest release ({release.version})."

    return UpdatePlan(
        install_id=install.id,
        runner_dir=install.runner_dir,
        current_version=current if isinstance(current, str) and current.strip() else None,
        latest_version=release.version,
        needs_update=needs_update,
        release=release,
        reason=reason,
    )


# ---------------------------------------------------------------------------
# Archive validation
# ---------------------------------------------------------------------------


@dataclass(slots=True)
class _Archive:
    """Validated, in-memory contents of a release zip."""

    files: dict[str, zipfile.ZipInfo]
    contents: dict[str, bytes]
    checksums: list[tuple[str, str]]
    manifest: dict[str, Any]


def _validate_archive_entry_name(name: str) -> tuple[str, ...]:
    """Validate that a zip entry is a safe relative POSIX path; return its parts."""
    if not name:
        raise UpdateError("unsafe archive entry: empty name")
    if "\x00" in name:
        raise UpdateError(f"unsafe archive entry (NUL byte): {name!r}")
    if "\\" in name:
        raise UpdateError(f"unsafe archive entry (backslash): {name!r}")
    if name.startswith("/"):
        raise UpdateError(f"unsafe archive entry (absolute path): {name!r}")
    if _DRIVE_PREFIX_RE.match(name):
        raise UpdateError(f"unsafe archive entry (drive letter): {name!r}")
    parts: list[str] = []
    for part in name.split("/"):
        if part in ("", "."):
            continue
        if part == "..":
            raise UpdateError(f"unsafe archive entry (path traversal): {name!r}")
        if ":" in part:
            raise UpdateError(f"unsafe archive entry (invalid character): {name!r}")
        parts.append(part)
    if not parts:
        raise UpdateError(f"unsafe archive entry (empty path): {name!r}")
    return tuple(parts)


def _is_symlink_entry(info: zipfile.ZipInfo) -> bool:
    """Return True when the zip entry is a Unix symlink."""
    mode = (info.external_attr >> 16) & 0xFFFF
    return stat.S_ISLNK(mode)


def _read_zip_member(archive: zipfile.ZipFile, info: zipfile.ZipInfo) -> bytes:
    try:
        return archive.read(info)
    except Exception as exc:  # zipfile can raise several unrelated exception types
        raise UpdateError(f"failed to read archive entry {info.filename!r}: {exc}") from exc


def _parse_checksums(raw: bytes) -> list[tuple[str, str]]:
    """Parse GNU coreutils style ``<64hex>  <posix path>`` lines."""
    try:
        text = raw.decode("utf-8-sig")
    except UnicodeError as exc:
        raise UpdateError(f"SHA256SUMS.txt is not valid UTF-8: {exc}") from exc
    checksums: list[tuple[str, str]] = []
    for line_no, line in enumerate(text.splitlines(), 1):
        if not line.strip():
            continue
        match = _CHECKSUM_LINE_RE.match(line)
        if not match:
            raise UpdateError(f"malformed SHA256SUMS.txt line {line_no}: {line!r}")
        digest = match.group(1).lower()
        rel = match.group(2).strip()
        if (
            not rel
            or "\\" in rel
            or rel.startswith("/")
            or _DRIVE_PREFIX_RE.match(rel)
            or "\x00" in rel
        ):
            raise UpdateError(f"unsafe path in SHA256SUMS.txt: {rel!r}")
        parts = [part for part in rel.split("/") if part not in ("", ".")]
        if not parts or any(part == ".." or ":" in part for part in parts):
            raise UpdateError(f"unsafe path in SHA256SUMS.txt: {rel!r}")
        checksums.append((digest, "/".join(parts)))
    if not checksums:
        raise UpdateError("SHA256SUMS.txt lists no files")
    return checksums


def _parse_bundle_manifest(raw: bytes) -> dict[str, Any]:
    """Decode and validate the new ``vise-bundle.json`` from the archive."""
    try:
        text = raw.decode("utf-8-sig")
    except UnicodeError as exc:
        raise UpdateError(f"vise-bundle.json is not valid UTF-8: {exc}") from exc
    try:
        data = json.loads(text)
    except (ValueError, RecursionError) as exc:
        raise UpdateError(f"invalid vise-bundle.json: {exc}") from exc
    if not isinstance(data, dict):
        raise UpdateError("invalid vise-bundle.json: expected a JSON object")
    schema = data.get("schema")
    if schema not in ACCEPTED_BUNDLE_MANIFEST_SCHEMAS:
        raise UpdateError(f"unsupported vise-bundle.json schema: {schema!r}")
    return dict(data)


def _strip_bundle_prefix(
    parsed: list[tuple[zipfile.ZipInfo, tuple[str, ...], bool]],
) -> tuple[int, list[tuple[zipfile.ZipInfo, tuple[str, ...]]]]:
    """Determine the single top-level directory (if any) and return file entries."""
    has_root_sums = any(
        not is_dir and parts == (SHA256SUMS_NAME,) for _info, parts, is_dir in parsed
    )
    nested_tops = {
        parts[0]
        for _info, parts, is_dir in parsed
        if not is_dir and len(parts) == 2 and parts[1] == SHA256SUMS_NAME
    }
    if has_root_sums:
        prefix_len = 0
    elif len(nested_tops) == 1:
        top = next(iter(nested_tops))
        for info, parts, is_dir in parsed:
            if not is_dir and parts[0] != top:
                raise UpdateError(
                    f"unsafe archive layout: {info.filename!r} is outside top-level directory {top!r}"
                )
        prefix_len = 1
    elif len(nested_tops) > 1:
        raise UpdateError("archive contains multiple top-level SHA256SUMS.txt files")
    else:
        raise UpdateError("archive does not contain SHA256SUMS.txt")

    files: list[tuple[zipfile.ZipInfo, tuple[str, ...]]] = []
    for info, parts, is_dir in parsed:
        if is_dir:
            continue
        logical = parts[prefix_len:]
        if not logical:
            raise UpdateError(f"unsafe archive entry: {info.filename!r}")
        files.append((info, logical))
    return prefix_len, files


def _inspect_archive(zip_path: Path) -> _Archive:
    """Validate zip safety, parse SHA256SUMS.txt, verify hashes and read the manifest."""
    try:
        archive = zipfile.ZipFile(zip_path, "r")
    except (zipfile.BadZipFile, OSError, ValueError) as exc:
        raise UpdateError(f"downloaded asset is not a valid zip archive: {exc}") from exc

    with archive:
        parsed: list[tuple[zipfile.ZipInfo, tuple[str, ...], bool]] = []
        for info in archive.infolist():
            parts = _validate_archive_entry_name(info.filename)
            if _is_symlink_entry(info):
                raise UpdateError(f"unsafe archive entry (symlink): {info.filename!r}")
            is_dir = info.is_dir() or info.filename.endswith("/")
            parsed.append((info, parts, is_dir))

        _prefix_len, file_entries = _strip_bundle_prefix(parsed)
        files: dict[str, zipfile.ZipInfo] = {}
        seen_names: set[str] = set()
        for info, logical in file_entries:
            rel = "/".join(logical)
            if rel.lower() in seen_names:
                raise UpdateError(f"archive contains duplicate entry: {rel!r}")
            seen_names.add(rel.lower())
            files[rel] = info

        if SHA256SUMS_NAME not in files:
            raise UpdateError("archive does not contain SHA256SUMS.txt")
        sums_raw = _read_zip_member(archive, files[SHA256SUMS_NAME])
        checksums = _parse_checksums(sums_raw)

        contents: dict[str, bytes] = {}
        for digest, rel in checksums:
            info = files.get(rel)
            if info is None:
                raise UpdateError(f"SHA256SUMS.txt lists missing file: {rel}")
            data = _read_zip_member(archive, info)
            contents[rel] = data
            actual = hashlib.sha256(data).hexdigest()
            if actual != digest:
                raise UpdateError(f"SHA-256 mismatch for {rel}")

        manifest_info = files.get(MANIFEST_FILE_NAME)
        if manifest_info is None:
            raise UpdateError(f"archive is missing {MANIFEST_FILE_NAME}")
        if MANIFEST_FILE_NAME not in contents:
            contents[MANIFEST_FILE_NAME] = _read_zip_member(archive, manifest_info)
        manifest = _parse_bundle_manifest(contents[MANIFEST_FILE_NAME])

        # Keep bytes for unlisted entries too (README, SHA256SUMS.txt, ...).
        for rel, info in files.items():
            if rel not in contents:
                contents[rel] = _read_zip_member(archive, info)

    return _Archive(files=files, contents=contents, checksums=checksums, manifest=manifest)


# ---------------------------------------------------------------------------
# Preservation / allowlist rules
# ---------------------------------------------------------------------------


def _string_list(manifest: Mapping[str, Any], key: str) -> list[str]:
    value = manifest.get(key)
    if not isinstance(value, list):
        return []
    result: list[str] = []
    for item in value:
        if isinstance(item, str):
            item = item.strip()
            if item:
                result.append(item)
    return result


def _normalize_rel(value: str) -> str:
    text = value.strip().replace("\\", "/")
    while text.startswith("./"):
        text = text[2:]
    text = text.strip("/")
    if not text:
        return ""
    parts = [part for part in text.split("/") if part not in ("", ".")]
    if not parts or any(part == ".." for part in parts):
        return ""
    return "/".join(parts)


def _bundled_plugin_set(old_manifest: Mapping[str, Any], new_manifest: Mapping[str, Any]) -> set[str]:
    result: set[str] = set()
    for manifest in (old_manifest, new_manifest):
        for item in _string_list(manifest, "bundled_plugins"):
            rel = _normalize_rel(item)
            if not rel:
                continue
            low = rel.lower()
            if low.startswith("plugins/"):
                result.add(low)
            else:
                result.add(f"plugins/{low}")
    return result


def _preserved_paths(old_manifest: Mapping[str, Any], new_manifest: Mapping[str, Any]) -> list[str]:
    result: set[str] = set()
    for manifest in (old_manifest, new_manifest):
        for item in _string_list(manifest, "preserved_user_files"):
            rel = _normalize_rel(item)
            if rel:
                result.add(rel.lower())
    return sorted(result)


def _compat_library_set(old_manifest: Mapping[str, Any], new_manifest: Mapping[str, Any]) -> set[str]:
    result: set[str] = {"vicehook.dll"}
    for manifest in (old_manifest, new_manifest):
        for item in _string_list(manifest, "compat_libraries"):
            rel = _normalize_rel(item)
            if rel and "/" not in rel:
                result.add(rel.lower())
    return result


def _classify_archive_path(
    rel: str,
    *,
    bundled_plugins: set[str],
    preserved_paths: Sequence[str],
    compat_libraries: set[str] | None = None,
) -> str:
    """Classify an archive path as ``preserve``, ``seed_if_missing``, ``script``, ``allow`` or ``skip``."""
    low = rel.lower()
    parts = low.split("/")
    name = parts[-1]

    if low in ("vise.ini", "vicehook.ini"):
        return "seed_if_missing"
    # Official bundle translation packs in plugins/locales/*.json update in place
    # while custom user locale files (not in the bundle) are never touched.
    if len(parts) == 3 and parts[0] == "plugins" and parts[1] == "locales" and name.endswith(".json"):
        return "allow"
    for entry in preserved_paths:
        if low == entry or low.startswith(entry + "/"):
            return "preserve"
        if any(ch in entry for ch in "*?[") and (
            fnmatch.fnmatchcase(low, entry) or fnmatch.fnmatchcase(name, entry)
        ):
            return "preserve"
    if parts[0] in ("mods", "packages", "data", "saves"):
        return "preserve"
    if low in ("plugins/vise-menu-settings.json", "plugins/vise-mnk.ini"):
        return "preserve"
    if low == "sdl3.dll" or name.endswith(".toml") or name.endswith(".exe"):
        return "preserve"
    if parts[0] == "plugins":
        return "allow" if low in bundled_plugins else "preserve"
    if parts[0] == "scripts":
        # Official VISE stdlib modules (scripts/lib/**) must stay in sync with core;
        # user scripts and examples are preserved if already present.
        if len(parts) >= 2 and parts[1] == "lib":
            return "allow"
        return "script"
    if parts[0] in ("profiles", "tools", "docs", "licenses"):
        return "allow"
    if low in _ALLOWED_ROOT_FILES or (compat_libraries and low in compat_libraries):
        return "allow"
    if len(parts) == 1 and parts[0].startswith("readme"):
        return "allow"
    return "skip"


def _walk_relative_files(directory: Path) -> list[str]:
    files: list[str] = []
    if not directory.is_dir():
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


def _collect_existing_preserved(
    runner_dir: Path,
    *,
    bundled_plugins: set[str],
    preserved_paths: Sequence[str],
    runner_exe: Path | None,
) -> set[str]:
    """List existing runner files that must be preserved by an update."""
    result: set[str] = set()
    for rel in ("vise.ini", "plugins/vise-menu-settings.json", "plugins/vise-mnk.ini", "SDL3.dll"):
        try:
            if (runner_dir / rel).is_file():
                result.add(rel)
        except OSError:
            continue
    if runner_exe is not None:
        try:
            result.add(runner_exe.resolve().relative_to(runner_dir.resolve()).as_posix())
        except (OSError, ValueError):
            pass
    for entry in preserved_paths:
        path = runner_dir / entry
        try:
            if path.is_file():
                result.add(entry)
            elif path.is_dir():
                for rel in _walk_relative_files(path):
                    result.add(f"{entry}/{rel}")
        except OSError:
            continue
    for top in ("mods", "packages", "scripts", "data", "saves"):
        directory = runner_dir / top
        try:
            if directory.is_dir():
                for rel in _walk_relative_files(directory):
                    result.add(f"{top}/{rel}")
        except OSError:
            continue
    plugins_dir = runner_dir / "plugins"
    try:
        if plugins_dir.is_dir():
            for rel in _walk_relative_files(plugins_dir):
                logical = f"plugins/{rel}"
                low = logical.lower()
                if low in ("plugins/vise-menu-settings.json", "plugins/vise-mnk.ini"):
                    result.add(logical)
                elif low not in bundled_plugins:
                    result.add(logical)
    except OSError:
        pass
    try:
        for entry in runner_dir.iterdir():
            try:
                if entry.is_file() and entry.name.lower().endswith(".toml"):
                    result.add(entry.name)
            except OSError:
                continue
    except OSError:
        pass
    return result


# ---------------------------------------------------------------------------
# Atomic apply
# ---------------------------------------------------------------------------


def _safe_asset_name(release: ReleaseInfo, latest_version: str) -> str:
    name = release.asset_name.strip() if isinstance(release.asset_name, str) else ""
    if not name or name in (".", "..") or "/" in name or "\\" in name or "\x00" in name:
        return f"VISE-Runner-Bundle-{latest_version}-windows-x64.zip"
    return name


def _make_backup_dir(work_dir: Path, install_id: str) -> Path:
    safe_id = _UNSAFE_COMPONENT_RE.sub("-", install_id or "").strip("-") or "install"
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    base = work_dir / "backups"
    candidate = base / f"{stamp}-{safe_id}"
    counter = 2
    while candidate.exists():
        candidate = base / f"{stamp}-{safe_id}-{counter}"
        counter += 1
    candidate.mkdir(parents=True, exist_ok=False)
    return candidate


def _ensure_dirs(directory: Path, root: Path, created: list[Path]) -> None:
    """Create ``directory`` (and missing parents up to ``root``), tracking new dirs."""
    missing: list[Path] = []
    current = directory
    while True:
        if current.exists():
            break
        missing.append(current)
        if current == root or current.parent == current:
            break
        current = current.parent
    for path in reversed(missing):
        path.mkdir()
        created.append(path)


def _is_reparse_path(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
        is_junction = getattr(os.path, "isjunction", None)
        return bool(is_junction and is_junction(path))
    except OSError:
        return True


def _unique_park_dest(park_root: Path, name: str) -> Path:
    candidate = park_root / name
    if not candidate.exists() and not _is_reparse_path(candidate):
        return candidate
    stamp = datetime.now(timezone.utc).strftime("%Y%m%d-%H%M%S")
    candidate = park_root / f"{name}.{stamp}"
    counter = 2
    while candidate.exists() or _is_reparse_path(candidate):
        candidate = park_root / f"{name}.{stamp}-{counter}"
        counter += 1
    return candidate


def _prepare_existing_mods_for_vise(
    runner_dir: Path,
    *,
    has_vise_vicehook: bool,
    created_dirs: list[Path],
    moved_existing: list[tuple[Path, Path]],
    log: Callable[[str], None],
) -> tuple[list[str], list[str]]:
    """Migrate pre-existing ``mods/*.asi`` into ``plugins/`` and park conflicting files.

    Never deletes any user file. All moves are appended to ``moved_existing`` so
    ``_rollback`` restores them cleanly if the VISE update fails later.
    """
    migrated: list[str] = []
    parked: list[str] = []
    mods_dir = runner_dir / "mods"
    if not mods_dir.is_dir() or _is_reparse_path(mods_dir):
        return migrated, parked

    park_root = runner_dir / _EXTERNAL_DISABLED_DIR
    if park_root.exists() and (_is_reparse_path(park_root) or not park_root.is_dir()):
        return migrated, parked

    def move_tracked(src: Path, dst: Path) -> None:
        if _is_reparse_path(src) or _is_reparse_path(dst):
            return
        _ensure_dirs(dst.parent, runner_dir, created_dirs)
        shutil.move(str(src), str(dst))
        moved_existing.append((src, dst))

    # 1. Park conflicting bundled VIctory-Bogdy Menu payload if present.
    bogdy_asi = mods_dir / "BogdyMenu.asi"
    bogdy_vh = mods_dir / "ViceHook.dll"
    bogdy_marker = mods_dir / _BOGDY_LAUNCHER_MARKER
    has_bogdy_conflict = (
        (bogdy_asi.is_file() and not _is_reparse_path(bogdy_asi)
         and bogdy_vh.is_file() and not _is_reparse_path(bogdy_vh))
        or (bogdy_marker.is_file() and not _is_reparse_path(bogdy_marker))
    )
    if has_bogdy_conflict:
        for name in ("ViceHook.dll", "BogdyMenu.asi", "BogdyMenu", _BOGDY_LAUNCHER_MARKER):
            src = mods_dir / name
            if not src.exists() or _is_reparse_path(src):
                continue
            if name == _BOGDY_LAUNCHER_MARKER and not src.is_file():
                continue
            dst = _unique_park_dest(park_root, name)
            move_tracked(src, dst)
            rel_dst = dst.relative_to(runner_dir).as_posix()
            parked.append(f"mods/{name} -> {rel_dst}")
            log(f"Parked conflicting bundled Bogdy file mods/{name} -> {rel_dst}")
        if parked:
            log('Reminder: toggle OFF "Bogdy Menu" in VIctory-Bogdy Launcher so it does not re-copy mods/ViceHook.dll.')

    # 2. Migrate existing third-party mods/*.asi -> plugins/ (with companion config folders).
    try:
        entries = sorted(mods_dir.iterdir(), key=lambda p: p.name.lower())
    except OSError:
        entries = []

    plugins_dir = runner_dir / "plugins"
    for entry in entries:
        if _is_reparse_path(entry) or not entry.is_file():
            continue
        if entry.suffix.lower() != ".asi":
            continue
        low = entry.name.lower()
        if low == "bogdymenu.asi" or low.startswith("vise-"):
            continue

        dest_asi = plugins_dir / entry.name
        if dest_asi.exists() or _is_reparse_path(dest_asi):
            dst_park = _unique_park_dest(park_root, entry.name)
            move_tracked(entry, dst_park)
            rel_dst = dst_park.relative_to(runner_dir).as_posix()
            parked.append(f"mods/{entry.name} -> {rel_dst}")
            log(f"Kept existing plugins/{entry.name}; parked duplicate mods/{entry.name} -> {rel_dst}")
        else:
            move_tracked(entry, dest_asi)
            migrated.append(f"mods/{entry.name} -> plugins/{entry.name}")
            log(f"Migrated existing mod mods/{entry.name} -> plugins/{entry.name}")

        # Move/merge matching companion folder (e.g. mods/Kerosene/ -> plugins/Kerosene/)
        stem = entry.stem
        if stem.lower() not in _RESERVED_MODS_DATA_DIRS:
            src_data = mods_dir / stem
            if src_data.is_dir() and not _is_reparse_path(src_data):
                dst_data = plugins_dir / stem
                if not dst_data.exists() and not _is_reparse_path(dst_data):
                    move_tracked(src_data, dst_data)
                    migrated.append(f"mods/{stem}/ -> plugins/{stem}/")
                    log(f"Migrated mod data folder mods/{stem}/ -> plugins/{stem}/")
                elif dst_data.is_dir() and not _is_reparse_path(dst_data):
                    merged = 0
                    for current, dir_names, file_names in os.walk(src_data):
                        dir_names[:] = [d for d in sorted(dir_names, key=str.lower) if not _is_reparse_path(Path(current) / d)]
                        for fn in sorted(file_names, key=str.lower):
                            sf = Path(current) / fn
                            if _is_reparse_path(sf) or not sf.is_file():
                                continue
                            rel_part = sf.relative_to(src_data)
                            df = dst_data / rel_part
                            if not df.exists() and not _is_reparse_path(df):
                                move_tracked(sf, df)
                                merged += 1
                    if merged:
                        migrated.append(f"mods/{stem}/ -> plugins/{stem}/ ({merged} file(s))")
                        log(f"Merged {merged} file(s) from mods/{stem}/ into plugins/{stem}/")

    # 3. Park standalone conflicting mods/ViceHook.dll when VISE provides ViceHook.dll bridge.
    standalone_vh = mods_dir / "ViceHook.dll"
    if has_vise_vicehook and standalone_vh.is_file() and not _is_reparse_path(standalone_vh):
        dst_park = _unique_park_dest(park_root, "ViceHook.dll")
        move_tracked(standalone_vh, dst_park)
        rel_dst = dst_park.relative_to(runner_dir).as_posix()
        parked.append(f"mods/ViceHook.dll -> {rel_dst}")
        log(f"Parked standalone mods/ViceHook.dll -> {rel_dst} (VISE's ViceHook.dll bridge serves plugins/)")

    return migrated, parked


def _format_existing_summary(counts: Mapping[str, int]) -> str:
    labels = (
        ("models", "model"),
        ("textures", "texture"),
        ("anims", "animation"),
        ("stream", "stream asset"),
        ("packages", "package"),
        ("overrides", "VFS override"),
        ("patches", "XML patch"),
        ("user_plugins", "user plugin"),
        ("scripts", "script"),
    )
    parts: list[str] = []
    for key, singular in labels:
        val = int(counts.get(key, 0))
        if val > 0:
            plural = f"{singular}s" if not singular.endswith("ch") else f"{singular}es"
            parts.append(f"{val} {singular if val == 1 else plural}")
    return ", ".join(parts)


def _rollback(
    replaced: list[tuple[Path, Path | None]],
    stage_paths: list[Path],
    created_dirs: list[Path],
    log: Callable[[str], None],
    moved_existing: list[tuple[Path, Path]] | None = None,
) -> None:
    """Restore replaced files from backup and remove new files / staged temp files."""
    for dest, backup in reversed(replaced):
        try:
            if backup is not None:
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(backup, dest)
            elif dest.exists() or dest.is_symlink():
                dest.unlink()
        except OSError as exc:
            log(f"Rollback warning: could not restore {dest}: {exc}")
    for stage in list(stage_paths):
        try:
            if stage.exists() or stage.is_symlink():
                stage.unlink()
        except OSError:
            pass
    for src, dest in reversed(moved_existing or []):
        try:
            if (dest.exists() or dest.is_symlink()) and not (src.exists() or src.is_symlink()):
                src.parent.mkdir(parents=True, exist_ok=True)
                shutil.move(str(dest), str(src))
        except OSError as exc:
            log(f"Rollback warning: could not restore moved mod {src}: {exc}")
    for directory in reversed(created_dirs):
        try:
            directory.rmdir()
        except OSError:
            pass


def _validate_release_url(url: str, mirror_url: str) -> None:
    try:
        parsed = urllib.parse.urlsplit(url)
        port = parsed.port
        if port is None:
            port = {"https": 443, "http": 80}.get(parsed.scheme)
    except ValueError as exc:
        raise UpdateError(f"Invalid release URL: {url!r}") from exc

    path = urllib.parse.unquote(parsed.path)
    if (not parsed.hostname or port == 0 or parsed.username is not None or "\\" in url or "\\" in path
            or any(ord(ch) <= 32 or ord(ch) == 127 for ch in url)
            or any(part in (".", "..") for part in path.split("/"))):
        raise UpdateError(f"Invalid release URL: {url!r}")

    if mirror_url:
        hub = urllib.parse.urlsplit(mirror_url)
        hub_port = hub.port or {"https": 443, "http": 80}[hub.scheme]
        prefix = urllib.parse.unquote(hub.path) + _RELEASE_API_PATH
        if ((parsed.scheme, parsed.hostname, port) == (hub.scheme, hub.hostname, hub_port)
                and (parsed.hostname != "vise.website" or port == 443)
                and path.startswith(prefix)):
            return
    elif parsed.scheme == "https" and port == 443:
        if parsed.hostname in ("objects.githubusercontent.com", "release-assets.githubusercontent.com"):
            return
        if parsed.hostname == "github.com" and path.startswith("/letilav0/VISE/releases/download/"):
            return
    raise UpdateError(f"Release URL is outside its allowed source: {url!r}")


class _ReleaseRedirectHandler(urllib.request.HTTPRedirectHandler):
    def __init__(self, mirror_url: str):
        self.mirror_url = mirror_url

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        _validate_release_url(newurl, self.mirror_url)
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def _download_release_file(
    url: str, mirror_url: str, fetch: Callable[[], bytes] | None,
) -> tuple[bytes, str | None]:
    if fetch is not None:
        data, header = fetch(), None
    else:
        request = urllib.request.Request(
            url,
            headers={"User-Agent": USER_AGENT, "Accept": "application/octet-stream"},
            method="GET",
        )
        opener = urllib.request.build_opener(_ReleaseRedirectHandler(mirror_url))
        try:
            with opener.open(request, timeout=DOWNLOAD_TIMEOUT) as response:
                header = response.headers.get("X-Release-SHA256") if mirror_url else None
                data = response.read()
        except Exception as exc:
            raise UpdateError(f"Failed to download release asset {url}: {exc}") from exc
    if not isinstance(data, (bytes, bytearray)) or not data:
        raise UpdateError(f"Release asset {url} must contain nonempty bytes.")
    return bytes(data), header


def _verify_mirror_digest(name: str, actual: str, metadata: str, header: str | None) -> None:
    if not metadata and header is None:
        raise UpdateError(f"Mirror asset missing sha256: {name}")
    for expected in (metadata or None, header):
        if expected is not None:
            if not _SHA256_RE.fullmatch(expected):
                raise UpdateError(f"Invalid mirror SHA-256 for {name}")
            if actual != expected.lower():
                raise UpdateError(f"SHA-256 mismatch for {name}")


def _verify_asset_digest(asset_name: str, actual: str, checksums_raw: bytes) -> None:
    for expected, path in _parse_checksums(checksums_raw):
        if Path(path).name.lower() == asset_name.lower():
            if actual != expected:
                raise UpdateError(f"SHA-256 mismatch for {asset_name} in {SHA256SUMS_NAME}")
            return
    raise UpdateError(f"{SHA256SUMS_NAME} does not list {asset_name}")


def _download_verified_archive(
    asset_name: str,
    asset_url: str,
    *,
    checksums_url: str = "",
    mirror_url: str = "",
    sha256: str = "",
    checksums_sha256: str = "",
    fetch_asset: Callable[[], bytes] | None = None,
    fetch_checksums: Callable[[str], bytes] | None = None,
) -> bytes:
    if mirror_url and not checksums_url:
        raise UpdateError(f"Mirror release is missing {SHA256SUMS_NAME}.")
    if mirror_url or fetch_asset is None:
        _validate_release_url(asset_url, mirror_url)
    if checksums_url and (mirror_url or fetch_checksums is None):
        _validate_release_url(checksums_url, mirror_url)

    payload, header = _download_release_file(asset_url, mirror_url, fetch_asset)
    if not checksums_url:
        return payload
    digest = hashlib.sha256(payload).hexdigest()
    if mirror_url:
        _verify_mirror_digest(asset_name, digest, sha256, header)

    checksums, header = _download_release_file(
        checksums_url, mirror_url,
        (lambda: fetch_checksums(checksums_url)) if fetch_checksums is not None else None,
    )
    if mirror_url:
        _verify_mirror_digest(
            SHA256SUMS_NAME, hashlib.sha256(checksums).hexdigest(), checksums_sha256, header,
        )
    _verify_asset_digest(asset_name, digest, checksums)
    return payload


def perform_update(
    plan: UpdatePlan,
    *,
    work_dir: Path,
    fetch_bytes: Callable[[ReleaseInfo], bytes] | None = None,
    fetch_checksums: Callable[[str], bytes] | None = None,
    progress: Callable[[str], None] | None = None,
    running_processes_fn: Callable[[Path], list[str]] | None = None,
) -> UpdateResult:
    """Download, verify, back up and atomically apply a VISE release bundle.

    Expected failures never raise: they return ``UpdateResult(ok=False, error=...)``
    and leave the runner directory byte-identical to its previous state.
    """
    result = UpdateResult(from_version=plan.current_version, to_version=plan.latest_version)

    def log(message: str) -> None:
        result.log.append(message)
        if progress is not None:
            try:
                progress(message)
            except Exception:
                pass

    try:
        runner_dir = Path(plan.runner_dir)
        work = Path(work_dir)
        if not runner_dir.is_dir():
            raise UpdateError(f"Runner directory does not exist: {runner_dir}")

        script_hook_host = detect_script_hook_host(runner_dir)
        if script_hook_host is not None:
            raise UpdateError(script_hook_guidance(script_hook_host))

        check_running = running_processes_fn if running_processes_fn is not None else find_running_runner_processes
        running = check_running(runner_dir)
        if running:
            joined = ", ".join(running)
            raise UpdateError(f"Close running runner process ({joined}) before updating VISE.")

        log(f"Preparing update to VISE {plan.latest_version} in {runner_dir}")

        # 1. Verify release checksums before saving the archive under work_dir/downloads/.
        release = plan.release
        details = release if isinstance(release, RunnerReleaseInfo) else None
        payload = _download_verified_archive(
            release.asset_name,
            release.asset_url,
            checksums_url=details.checksums_url if details else "",
            mirror_url=details.mirror_url if details else "",
            sha256=details.sha256 if details else "",
            checksums_sha256=details.checksums_sha256 if details else "",
            fetch_asset=(lambda: fetch_bytes(release)) if fetch_bytes is not None else None,
            fetch_checksums=fetch_checksums,
        )

        downloads_dir = work / "downloads"
        downloads_dir.mkdir(parents=True, exist_ok=True)
        zip_path = downloads_dir / _safe_asset_name(plan.release, plan.latest_version)
        zip_path.write_bytes(payload)
        result.downloaded_asset = zip_path
        log(f"Saved release archive to {zip_path}")

        # 2-3. Validate traversal/symlinks, SHA256SUMS.txt and the new manifest.
        log("Verifying archive entries and SHA256SUMS.txt")
        archive = _inspect_archive(zip_path)

        old_bundle = inspect_install(runner_dir)
        old_manifest: Mapping[str, Any] = (
            old_bundle.manifest if isinstance(old_bundle.manifest, dict) else {}
        )
        bundled_plugins = _bundled_plugin_set(old_manifest, archive.manifest)
        compat_libraries = _compat_library_set(old_manifest, archive.manifest)
        preserved_paths = _preserved_paths(old_manifest, archive.manifest)
        is_fresh_install = (
            not (runner_dir / MANIFEST_FILE_NAME).is_file()
            and not (runner_dir / "vise_core.dll").is_file()
        )

        proxy_disabled = (runner_dir / PROXY_DISABLED_NAME).is_file() and not (
            runner_dir / PROXY_ENABLED_NAME
        ).is_file()
        proxy_target = PROXY_DISABLED_NAME if proxy_disabled else PROXY_ENABLED_NAME
        if proxy_disabled:
            log("VISE proxy is disabled; updating xinput1_4.dll.off in place")

        # 4-5, 8. Decide per-file actions (preserve / update / skip).
        pending: list[tuple[str, bytes]] = []
        preserved: set[str] = _collect_existing_preserved(
            runner_dir,
            bundled_plugins=bundled_plugins,
            preserved_paths=preserved_paths,
            runner_exe=find_runner_exe(runner_dir),
        )
        targets_seen: dict[str, bytes] = {}

        # Preserve a runner's original non-VISE xinput1_4.dll on fresh install.
        if (
            is_fresh_install
            and (runner_dir / PROXY_ENABLED_NAME).is_file()
            and not (runner_dir / PRE_VISE_PROXY_BACKUP_NAME).exists()
        ):
            orig_proxy_bytes = (runner_dir / PROXY_ENABLED_NAME).read_bytes()
            pending.append((PRE_VISE_PROXY_BACKUP_NAME, orig_proxy_bytes))
            targets_seen[PRE_VISE_PROXY_BACKUP_NAME] = orig_proxy_bytes
            log(f"Saving pre-existing {PROXY_ENABLED_NAME} to {PRE_VISE_PROXY_BACKUP_NAME}")

        for rel in sorted(archive.files, key=str.lower):
            content = archive.contents[rel]
            low = rel.lower()
            classification = _classify_archive_path(
                rel,
                bundled_plugins=bundled_plugins,
                preserved_paths=preserved_paths,
                compat_libraries=compat_libraries,
            )
            if classification == "preserve":
                preserved.add(rel)
                log(f"Preserved {rel}")
                continue
            if classification == "seed_if_missing":
                if (runner_dir / rel).exists():
                    preserved.add(rel)
                    log(f"Preserved {rel}")
                    continue
                log(f"Seeding default {rel} on fresh install")
            if classification == "script":
                rest = rel[len("scripts/"):] if low.startswith("scripts/") else rel
                disabled_rel = f"scripts/.disabled/{rest}"
                if (runner_dir / rel).exists() or (runner_dir / disabled_rel).exists():
                    preserved.add(rel)
                    log(f"Preserved user script {rel}")
                    continue
            if classification == "skip":
                log(f"Skipped non-runtime archive entry {rel}")
                continue

            target = rel
            if low == PROXY_ENABLED_NAME:
                target = proxy_target
            elif (
                classification == "allow"
                and low.startswith("plugins/")
                and low in bundled_plugins
            ):
                rest = rel[len("plugins/"):]
                active = runner_dir / rel
                disabled = runner_dir / "plugins" / ".disabled" / rest
                if not active.exists() and disabled.exists():
                    target = f"plugins/.disabled/{rest}"
                    log(f"Keeping {rel} disabled; updating plugins/.disabled/{rest}")

            if target in targets_seen:
                if targets_seen[target] != content:
                    raise UpdateError(f"archive contains conflicting entries for {target}")
                continue
            targets_seen[target] = content

            destination = runner_dir / target
            try:
                if destination.exists() and not destination.is_file():
                    raise UpdateError(f"cannot replace non-file destination: {target}")
                if destination.is_file() and destination.read_bytes() == content:
                    log(f"Unchanged: {target}")
                    continue
            except OSError as exc:
                raise UpdateError(f"cannot inspect destination '{target}': {exc}") from exc
            pending.append((target, content))

        # Ensure installs with ViceHook.dll get a ViceHook.ini with reload_key=145
        # (Scroll Lock) so Insert stays free for VISE Menu, including existing INIs
        # that omit reload_key.
        has_vise_vicehook_target = (
            any(target.lower() == "vicehook.dll" for target, _ in pending)
            or (runner_dir / "ViceHook.dll").is_file()
        )
        if has_vise_vicehook_target and "ViceHook.ini" not in targets_seen:
            vh_ini_path = runner_dir / "ViceHook.ini"
            if not vh_ini_path.exists():
                vh_bytes = _DEFAULT_VICEHOOK_INI.encode("utf-8")
                pending.append(("ViceHook.ini", vh_bytes))
                targets_seen["ViceHook.ini"] = vh_bytes
            elif vh_ini_path.is_file():
                try:
                    updated_vh = _ensure_vicehook_ini_reload_key(vh_ini_path.read_bytes())
                except OSError:
                    updated_vh = None
                if updated_vh is not None:
                    pending.append(("ViceHook.ini", updated_vh))
                    targets_seen["ViceHook.ini"] = updated_vh

        result.files_preserved = sorted(preserved)

        # 6. Back up every existing file that will be replaced.
        pending.sort(key=lambda item: (item[0].lower() == MANIFEST_FILE_NAME, item[0].lower()))
        backup_dir = _make_backup_dir(work, plan.install_id)
        result.backup_dir = backup_dir
        backups: dict[str, Path | None] = {}
        for target, _content in pending:
            destination = runner_dir / target
            if destination.is_file():
                backup_path = backup_dir / target
                backup_path.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(destination, backup_path)
                backups[target] = backup_path
            else:
                backups[target] = None
        log(f"Backed up {sum(1 for value in backups.values() if value is not None)} file(s) to {backup_dir}")

        # Stage next to destination, then os.replace one by one; rollback on any error.
        created_dirs: list[Path] = []
        stage_paths: list[Path] = []
        replaced: list[tuple[Path, Path | None]] = []
        moved_existing: list[tuple[Path, Path]] = []
        has_vise_vicehook = (
            any(target.lower() == "vicehook.dll" for target, _ in pending)
            or (runner_dir / "ViceHook.dll").is_file()
        )
        try:
            migrated_mods, parked_conflicts = _prepare_existing_mods_for_vise(
                runner_dir,
                has_vise_vicehook=has_vise_vicehook,
                created_dirs=created_dirs,
                moved_existing=moved_existing,
                log=log,
            )
            for target, content in pending:
                destination = runner_dir / target
                _ensure_dirs(destination.parent, runner_dir, created_dirs)
                stage_path = destination.parent / f".{destination.name}.vise-new-{uuid.uuid4().hex[:8]}"
                stage_paths.append(stage_path)
                with open(stage_path, "wb") as handle:
                    handle.write(content)
                    handle.flush()
                    os.fsync(handle.fileno())
                os.replace(stage_path, destination)
                stage_paths.remove(stage_path)
                replaced.append((destination, backups.get(target)))
                result.files_written.append(target)
                log(f"Updated {target}")
        except Exception as exc:
            log(f"Write failed ({exc}); rolling back {len(replaced)} file(s)")
            _rollback(replaced, stage_paths, created_dirs, log, moved_existing=moved_existing)
            result.files_written.clear()
            raise UpdateError(str(exc)) from exc

        result.migrated_mods = migrated_mods
        result.parked_conflicts = parked_conflicts
        result.existing_summary = summarize_existing_mods(runner_dir)
        preserved_text = _format_existing_summary(result.existing_summary)
        if preserved_text:
            log(f"Preserved existing mods & assets: {preserved_text}")

        result.ok = True
        result.updated = True
        log(f"Update complete: {plan.current_version or 'not installed'} -> {plan.latest_version}")
        return result

    except Exception as exc:
        message = str(exc) or exc.__class__.__name__
        result.ok = False
        result.updated = False
        result.error = message
        result.log.append(f"Update failed: {message}")
        if progress is not None:
            try:
                progress(f"Update failed: {message}")
            except Exception:
                pass
        return result


@dataclass(slots=True)
class UninstallResult:
    """Outcome of uninstalling VISE runtime files from a runner directory."""

    ok: bool = False
    removed: list[str] = None  # type: ignore[assignment]
    restored_proxy: bool = False
    error: str | None = None
    log: list[str] = None  # type: ignore[assignment]

    def __post_init__(self) -> None:
        if self.removed is None:
            self.removed = []
        if self.log is None:
            self.log = []


def uninstall_vise(
    runner_dir: Path,
    *,
    progress: Callable[[str], None] | None = None,
    running_processes_fn: Callable[[Path], list[str]] | None = None,
) -> UninstallResult:
    """Remove VISE runtime files from ``runner_dir`` while preserving user configs and mods.

    Restores ``xinput1_4.dll.pre-vise.bak`` to ``xinput1_4.dll`` when present.
    Never deletes ``vise.ini``, ``mods/``, ``packages/``, user scripts, or
    third-party plugins.
    """
    result = UninstallResult()

    def log(message: str) -> None:
        result.log.append(message)
        if progress is not None:
            try:
                progress(message)
            except Exception:
                pass

    try:
        directory = Path(runner_dir)
        if not directory.is_dir():
            raise UpdateError(f"Runner directory does not exist: {directory}")

        if (directory / "vise_kelvaroq_hook.dll").is_file():
            raise UpdateError(script_hook_guidance("Kelvaroq / Coroq"))

        check_running = running_processes_fn if running_processes_fn is not None else find_running_runner_processes
        running = check_running(directory)
        if running:
            joined = ", ".join(running)
            raise UpdateError(f"Close running runner process ({joined}) before uninstalling VISE.")

        bundle = inspect_install(directory)
        manifest: Mapping[str, Any] = bundle.manifest if isinstance(bundle.manifest, dict) else {}
        bundled_plugins = _bundled_plugin_set(manifest, {})
        compat_libs = _compat_library_set(manifest, {})

        targets: list[str] = [
            PROXY_ENABLED_NAME,
            PROXY_DISABLED_NAME,
            "vise_core.dll",
            MANIFEST_FILE_NAME,
            SHA256SUMS_NAME,
            "profiles/1.0.2.1.json",
            "profiles/natives.1.0.2.1.json",
        ]
        for lib in sorted(compat_libs):
            targets.append("ViceHook.dll" if lib == "vicehook.dll" else lib)
        for plugin in sorted(bundled_plugins):
            targets.append(plugin)
            if plugin.startswith("plugins/"):
                targets.append(f"plugins/.disabled/{plugin[len('plugins/'):]}")

        # Also catch default VISE built-in plugins even if vise-bundle.json was missing.
        for default_plugin in (
            "plugins/vise-menu.asi",
            "plugins/vise-luau.asi",
            "plugins/vise-vfs.asi",
            "plugins/vise-mnk.asi",
            "plugins/vise-textures.asi",
            "plugins/.disabled/vise-menu.asi",
            "plugins/.disabled/vise-luau.asi",
            "plugins/.disabled/vise-vfs.asi",
            "plugins/.disabled/vise-mnk.asi",
            "plugins/.disabled/vise-textures.asi",
        ):
            if default_plugin not in targets:
                targets.append(default_plugin)

        seen: set[str] = set()
        for rel in targets:
            low = rel.lower()
            if low in seen:
                continue
            seen.add(low)
            path = directory / rel
            if path.is_file() and not path.is_symlink():
                path.unlink()
                result.removed.append(rel)
                log(f"Removed {rel}")

        backup_proxy = directory / PRE_VISE_PROXY_BACKUP_NAME
        if backup_proxy.is_file() and not backup_proxy.is_symlink():
            os.replace(backup_proxy, directory / PROXY_ENABLED_NAME)
            result.restored_proxy = True
            log(f"Restored {PRE_VISE_PROXY_BACKUP_NAME} -> {PROXY_ENABLED_NAME}")

        result.ok = True
        log("VISE uninstalled cleanly (user configs, mods, and scripts preserved).")
        return result
    except Exception as exc:
        result.ok = False
        result.error = str(exc) or exc.__class__.__name__
        log(f"Uninstall failed: {result.error}")
        return result
