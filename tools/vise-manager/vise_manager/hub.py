"""Client for browsing and SHA-256-verified installing mods from vise.website."""

from __future__ import annotations

import hashlib
import json
import math
import os
import re
import shutil
import stat
import tempfile
import threading
import zipfile
import urllib.error
import urllib.parse
import urllib.request
from datetime import datetime, timezone
from pathlib import Path, PureWindowsPath
from typing import Any

from .mods import (
    _PROTECTED_CORE_NAMES,
    _is_valid_package_id,
    _prune_empty_parents,
    _route_single_mod_name,
    _sanitize_package_id,
    _validate_zip_rel,
)
from .models import APP_VERSION, ViseManagerError
from .settings import DEFAULT_HUB_URL

MAX_HUB_MOD_BYTES = 200 * 1024 * 1024  # 200 MiB ceiling
USER_AGENT = f"VISE-Manager/{APP_VERSION}"


class HubError(ViseManagerError):
    """Raised when querying or downloading from the VISE Mod Hub fails."""


def normalize_hub_url(raw: str | None) -> str:
    """Validate and normalize a hub base URL, defaulting to ``https://vise.website``."""
    text = (raw or "").strip().rstrip("/")
    if not text:
        return DEFAULT_HUB_URL
    parsed = urllib.parse.urlparse(text)
    if (parsed.scheme not in ("https", "http") or not parsed.hostname or parsed.username is not None
            or parsed.query or parsed.fragment or "\\" in text):
        raise HubError("Mod Hub URL must start with https:// or http:// and include a host.")
    return f"{parsed.scheme}://{parsed.netloc}{parsed.path}".rstrip("/")


def _is_valid_sha256(value: str) -> bool:
    if len(value) != 64:
        return False
    return all(ch in "0123456789abcdefABCDEF" for ch in value)


def validate_slug(slug: str) -> str:
    if not isinstance(slug, str) or not re.fullmatch(r"[a-z0-9][a-z0-9_-]{0,127}", slug):
        raise HubError("Invalid Hub slug.")
    return slug


def _request(url, timeout=12, body=None):
    req = urllib.request.Request(url, data=json.dumps(body).encode() if body else None,
                                 headers={"Accept": "application/json", "User-Agent": USER_AGENT,
                                          "Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as response:
            return json.loads(response.read(4 * 1024 * 1024))
    except (OSError, ValueError) as exc:
        raise HubError(f"Hub request failed at {url}: {exc}") from exc


def _image(base, value):
    if isinstance(value, dict):
        value = value.get("url") or value.get("src")
    url = urllib.parse.urljoin(base + "/", str(value)) if value else ""
    return url if urllib.parse.urlsplit(url).scheme in ("http", "https") else ""


def _mod(base, raw):
    slug = validate_slug(raw["slug"])
    author = raw.get("author") or ""
    if isinstance(author, dict):
        raw = {**raw, "verified_author": author.get("verified")}
        author = author.get("display_name") or author.get("name")
    release = raw.get("latest_version") or raw.get("latest") or raw.get("version")
    if isinstance(release, dict):
        raw = {**raw, **release, "slug": slug}
        release = release.get("version")
    file = raw.get("file") or raw.get("download") or {}
    if isinstance(file, dict):
        raw = {**file, **raw}
    versions = raw.get("versions") if isinstance(raw.get("versions"), list) else []
    first_ver = versions[0] if versions and isinstance(versions[0], dict) else {}
    name = raw.get("file_name") or raw.get("latest_file_name") or raw.get("filename") or first_ver.get("file_name") or ""
    if not name and isinstance(file, dict):
        name = file.get("name") or ""
    screenshots = raw.get("screenshots") or raw.get("gallery") or raw.get("images") or []
    return {
        **raw, "slug": slug, "title": raw.get("title") or raw.get("name") or slug,
        "author": raw.get("author_display") or raw.get("author_display_name") or author,
        "verified_author": bool(raw.get("verified_author") or raw.get("author_verified") or raw.get("verified")),
        "summary": raw.get("summary") or raw.get("description") or "",
        "latest_version": str(release or ""), "file_name": name,
        "mod_type": raw.get("type") or raw.get("mod_type") or name.split(".")[-1],
        "cover_url": _image(base, raw.get("cover_url") or raw.get("cover_image_url") or raw.get("cover_image") or raw.get("cover")),
        "screenshots": [_image(base, src) for src in screenshots],
        "download_url": f"{base}/api/v1/mods/{slug}/download",
        "sha256": str(raw.get("sha256") or raw.get("latest_sha256") or first_ver.get("sha256") or "").lower(),
        "downloads": int(raw.get("downloads") or raw.get("download_count") or 0),
    }


def fetch_hub_catalog(hub_url=DEFAULT_HUB_URL, *, query="", category="", mod_type="",
                      sort="trending", page=1, limit=24, timeout=12.0):
    base = normalize_hub_url(hub_url)
    limit = min(50, max(1, int(limit)))
    params = {"q": query.strip(), "category": category, "type": mod_type, "sort": sort,
              "limit": limit, "page": max(1, int(page))}
    payload = _request(f"{base}/api/v1/mods?{urllib.parse.urlencode(params)}", timeout)
    if isinstance(payload, list):
        payload = {"items": payload}
    if not isinstance(payload, dict):
        raise HubError("Invalid Hub catalog.")
    entries = payload.get("mods", payload.get("items", payload.get("data")))
    if not isinstance(entries, list):
        raise HubError("Invalid Hub catalog.")
    meta = payload.get("pagination") or payload
    total = int(meta.get("total", len(entries)))
    return {"hub_url": base, "page": int(meta.get("page") or page), "total": total,
            "pages": int(meta.get("pages") or meta.get("total_pages") or max(1, math.ceil(total / limit))),
            "items": [_mod(base, entry) for entry in entries]}


def fetch_hub_mod(hub_url, slug):
    base = normalize_hub_url(hub_url)
    payload = _request(f"{base}/api/v1/mods/{validate_slug(slug)}")
    if not isinstance(payload, dict):
        raise HubError("Invalid Hub detail response.")
    raw = payload.get("mod") or payload.get("data") or payload
    mod = _mod(base, {**payload, **raw})
    if mod["slug"] != slug:
        raise HubError("Hub detail slug mismatch.")
    return mod


def check_updates(hub_url, installed):
    if not installed:
        return {}
    base = normalize_hub_url(hub_url)
    mods = [{k: item[k] for k in ("slug", "version", "sha256")} for item in installed.values()]
    try:
        result = _request(base + "/api/v1/manager/check-updates", body={"installed": mods})
        rows = result.get("updates", result.get("results")) if isinstance(result, dict) else result
        if isinstance(rows, list):
            return {row["slug"]: row for row in rows if row["slug"] in installed
                    and row.get("update_available", row.get("has_update", True))}
    except HubError as exc:
        status = getattr(exc.__cause__, "code", None)
        if status not in (404, 405, 501) and not isinstance(exc.__cause__, ValueError):
            raise
    updates = {}
    for slug, item in installed.items():
        latest = fetch_hub_mod(base, slug)
        if changed(item, latest):
            updates[slug] = latest
    return updates


def changed(item, latest):
    return bool((latest["latest_version"] and latest["latest_version"] != item["version"])
                or (latest["sha256"] and latest["sha256"] != item["sha256"]))


def download_and_verify_mod(
    download_url: str,
    *,
    expected_sha256: str,
    dest_path: Path,
    max_bytes: int = MAX_HUB_MOD_BYTES,
    timeout: float = 60.0,
) -> Path:
    """Download a mod package to ``dest_path`` and verify its SHA-256 strictly."""
    parsed = urllib.parse.urlparse((download_url or "").strip())
    if parsed.scheme not in ("https", "http") or not parsed.netloc:
        raise HubError("Invalid mod download URL (only http/https URLs are permitted).")

    expected = (expected_sha256 or "").strip().lower()
    if expected and not _is_valid_sha256(expected):
        raise HubError("Missing or malformed expected SHA-256 checksum for mod package.")

    dest_path.parent.mkdir(parents=True, exist_ok=True)
    req = urllib.request.Request(
        download_url.strip(),
        headers={"User-Agent": USER_AGENT},
    )
    hasher = hashlib.sha256()
    total = 0

    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            for key in ("X-Mod-SHA256", "X-VISE-SHA256"):
                header = resp.headers.get(key, "").strip().lower()
                if header:
                    if expected and header != expected:
                        raise HubError("Server SHA-256 header mismatch.")
                    expected = header
            if not _is_valid_sha256(expected):
                raise HubError("Missing or malformed SHA-256 checksum.")
            with dest_path.open("wb") as out:
                while True:
                    chunk = resp.read(65536)
                    if not chunk:
                        break
                    total += len(chunk)
                    if total > max_bytes:
                        raise HubError(
                            f"Downloaded mod exceeds maximum size limit ({max_bytes // (1024 * 1024)} MB)."
                        )
                    hasher.update(chunk)
                    out.write(chunk)
    except HubError:
        dest_path.unlink(missing_ok=True)
        raise
    except urllib.error.HTTPError as exc:
        dest_path.unlink(missing_ok=True)
        raise HubError(f"Download failed with HTTP {exc.code}.") from exc
    except urllib.error.URLError as exc:
        dest_path.unlink(missing_ok=True)
        raise HubError(f"Download network error: {exc.reason}") from exc
    except OSError as exc:
        dest_path.unlink(missing_ok=True)
        raise HubError(f"Could not download mod file: {exc}") from exc

    actual = hasher.hexdigest().lower()
    if actual != expected:
        dest_path.unlink(missing_ok=True)
        raise HubError(
            f"SHA-256 checksum mismatch (expected {expected[:12]}..., got {actual[:12]}...). Install aborted."
        )
    return dest_path


LEDGER = "vise_hub_installed.json"
_lock = threading.RLock()


def load_ledger(root: Path) -> dict:
    path = root / LEDGER
    if path.is_symlink():
        raise HubError("Unsafe Hub ledger.")
    if not path.exists():
        return {}
    data = json.loads(path.read_text(encoding="utf8"))
    if not isinstance(data, dict):
        raise HubError("Invalid Hub ledger.")
    for slug, record in data.items():
        if not isinstance(record, dict) or record.get("slug") != validate_slug(slug):
            raise HubError("Invalid Hub record.")
    return data


def _parts(name):
    parts = _validate_zip_rel(name)
    for part in parts:
        reserved = os.path.isreserved(part) if hasattr(os.path, "isreserved") else PureWindowsPath(part).is_reserved()
        if part.endswith((" ", ".")) or reserved or re.search(r'[<>?"*|~]', part):
            raise HubError(f"Unsafe package path: {name}")
    return parts


def _route(name):
    parts = _parts(name)
    if parts[-1].lower() in _PROTECTED_CORE_NAMES:
        raise HubError(f"Protected runtime file is not allowed: {name}")
    if len(parts) == 1:
        target = _route_single_mod_name(name)
        if target:
            return target
    if parts[0] in ("scripts", "plugins") and len(parts) >= 2:
        _route_single_mod_name(parts[-1])
        return Path(*parts)
    if len(parts) >= 3 and parts[:2] in (("mods", "stream"), ("mods", "patches"), ("mods", "textures")):
        return Path(*parts)
    if len(parts) >= 3 and parts[0] == "packages":
        pkg_id = parts[1]
        if pkg_id == ".disabled":
            if len(parts) >= 4 and _is_valid_package_id(parts[2]):
                return Path(*parts)
            raise HubError(f"Unsupported Hub file: {name}")
        if _is_valid_package_id(pkg_id):
            return Path(*parts)
    raise HubError(f"Unsupported Hub file: {name}")


def _target(root, name):
    rel = _route(name)
    if rel.as_posix() != name:
        raise HubError("Invalid ledger path.")
    path = root
    for part in rel.parts:
        path /= part
        if path.is_symlink() or (hasattr(path, "is_junction") and path.is_junction()):
            raise HubError(f"Unsafe linked path: {path}")
    if path.resolve() != root.resolve() / rel:
        raise HubError(f"Unsafe destination: {path}")
    return path


_SAFE_ZIP_SKIP_EXTS = (".txt", ".md")
_SAFE_ZIP_SKIP_NAMES = {"license", "readme", "changelog", "manifest.json"}


def _is_skippable_zip_doc(parts) -> bool:
    if len(parts) != 1:
        return False
    low = parts[0].lower()
    return low in _SAFE_ZIP_SKIP_NAMES or low.endswith(_SAFE_ZIP_SKIP_EXTS)


def _stage(package, filename, stage):
    if len(_parts(filename)) != 1:
        raise HubError("Invalid Hub filename.")
    if not filename.lower().endswith(".zip"):
        target = _route(filename).as_posix()
        return {target: package}
    planned = {}
    staged_count = 0
    with zipfile.ZipFile(package) as archive:
        entries = archive.infolist()
        if len(entries) > 4096 or sum(e.file_size for e in entries) > MAX_HUB_MOD_BYTES:
            raise HubError("Archive exceeds installation limits.")
        files = []
        for entry in entries:
            parts = _parts(entry.orig_filename)
            if any(part.lower() == ".disabled" for part in parts):
                raise HubError("Packages cannot manage disabled files directly.")
            if stat.S_ISLNK(entry.external_attr >> 16):
                raise HubError("Archive links are unsupported.")
            if not entry.is_dir():
                files.append((entry, parts))
        roots = {parts[0] for _, parts in files}
        wrapped = (
            len(roots) == 1
            and roots.isdisjoint({"scripts", "plugins", "mods", "packages"})
            and all(len(parts) > 1 for _, parts in files)
        )
        logical = [
            (entry, parts[1:] if wrapped else parts)
            for entry, parts in files
        ]
        manifest_entry = next(
            (entry for entry, parts in logical if len(parts) == 1 and parts[0].lower() == "vise.mod.json"),
            None,
        )
        if manifest_entry is not None:
            fallback_id = _sanitize_package_id(
                next(iter(roots)) if wrapped else Path(filename).stem,
                replace_sep="-",
                fallback="mod",
            )
            pkg_id = fallback_id
            try:
                meta = json.loads(archive.read(manifest_entry).decode("utf-8-sig"))
                raw_id = meta.get("id") if isinstance(meta, dict) else None
                if isinstance(raw_id, str) and raw_id.strip():
                    pkg_id = _sanitize_package_id(raw_id, fallback=fallback_id)
            except (OSError, ValueError, UnicodeDecodeError):
                pass
            for entry, parts in logical:
                name = _route("/".join(("packages", pkg_id, *parts))).as_posix()
                dest = stage / str(len(planned))
                with archive.open(entry) as source, dest.open("xb") as output:
                    shutil.copyfileobj(source, output)
                planned[name] = dest
                staged_count += 1
        else:
            for entry, parts in logical:
                if _is_skippable_zip_doc(parts):
                    continue
                name = _route("/".join(parts)).as_posix()
                dest = stage / str(len(planned))
                with archive.open(entry) as source, dest.open("xb") as output:
                    shutil.copyfileobj(source, output)
                planned[name] = dest
                staged_count += 1
    if not planned or len({key.casefold() for key in planned}) != staged_count:
        raise HubError("Empty or duplicate archive paths.")
    return planned


def _disabled_counterpart(root: Path, name: str) -> Path | None:
    parts = _parts(name)
    if len(parts) == 2 and parts[0] in ("scripts", "plugins"):
        return _target(root, f"{parts[0]}/.disabled/{parts[1]}")
    if len(parts) >= 3 and parts[0] == "packages" and parts[1] != ".disabled":
        return _target(root, "/".join(("packages", ".disabled", *parts[1:])))
    return None


def _commit(root, ledger, slug, record, planned, stage):
    previous = ledger.pop(slug, {})
    old = {}
    for name in previous.get("files", []):
        path = _target(root, name)
        if not path.exists():
            alt = _disabled_counterpart(root, name)
            if alt is not None and alt.exists():
                path = alt
        if path.exists():
            if not path.is_file() or _digest(path) != previous["hashes"][name]:
                raise HubError(f"Locally modified file: {name}")
            old[name] = path

    targets = {}
    for name, source in planned.items():
        path = _target(root, name)
        alt = _disabled_counterpart(root, name)
        if alt is not None and alt.exists():
            path = alt
        if path.exists() and path not in old.values():
            raise HubError(f"File already exists: {name}")
        targets[path] = source
    if record:
        ledger[slug] = record
    pending = stage / "ledger.json"
    pending.write_text(json.dumps(ledger, indent=2, ensure_ascii=False), encoding="utf8")
    backups = {}
    created = []
    try:
        for path in old.values():
            backup = stage / f"backup-{len(backups)}"
            path.replace(backup)
            backups[path] = backup
        for path, source in targets.items():
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open("xb") as output:
                created.append(path)
                with source.open("rb") as stream:
                    shutil.copyfileobj(stream, output)
        pending.replace(root / LEDGER)
    except Exception:
        for path in created:
            path.unlink(missing_ok=True)
        for path, backup in backups.items():
            backup.replace(path)
        raise
    # Prune empty package subdirectories left behind after an uninstall/update.
    pkg_stop = root / "packages"
    for removed in old.values():
        if removed not in targets:
            try:
                removed.relative_to(pkg_stop)
            except ValueError:
                continue
            _prune_empty_parents(removed.parent, pkg_stop)


def install(root, item, package):
    slug = validate_slug(item["slug"])
    with tempfile.TemporaryDirectory(dir=root) as tmp:
        stage = Path(tmp)
        planned = _stage(package, item["file_name"], stage)
        record = {"slug": slug, "title": item["title"], "version": item["latest_version"],
                  "sha256": _digest(package), "files": list(planned),
                  "hashes": {name: _digest(path) for name, path in planned.items()},
                  "installed_at": datetime.now(timezone.utc).isoformat(), "source_url": item["download_url"]}
        with _lock:
            _commit(root, load_ledger(root), slug, record, planned, stage)
        return record


def _digest(path):
    with path.open("rb") as stream:
        digest = hashlib.sha256()
        for chunk in iter(lambda: stream.read(65536), b""):
            digest.update(chunk)
        return digest.hexdigest()


def uninstall(root, slug):
    with _lock, tempfile.TemporaryDirectory(dir=root) as tmp:
        ledger = load_ledger(root)
        if validate_slug(slug) not in ledger:
            raise HubError("Mod is not installed.")
        _commit(root, ledger, slug, None, {}, Path(tmp))
