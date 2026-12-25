from __future__ import annotations

import hashlib
import io
import json
import os
import urllib.error
import zipfile
from pathlib import Path
from typing import Any

import pytest

from vise_manager import updater
from vise_manager.models import (
    InstalledBundle,
    ReleaseInfo,
    RunnerInstall,
    UpdateError,
)
from vise_manager.runners import inspect_install
from vise_manager.updater import (
    GITHUB_API_URL,
    WINDOWS_ASSET_RE,
    fetch_latest_release,
    perform_update,
    plan_update,
)


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------


def make_install(runner: Path, install_id: str = "custom-test") -> RunnerInstall:
    return RunnerInstall(
        id=install_id,
        launcher="Custom",
        label="Custom Runner",
        runner_dir=runner,
        runner_exe=runner / "larp.exe",
        detected_by="custom",
        source_path=runner,
        is_custom=True,
    )


def make_release(version: str = "0.9.9") -> ReleaseInfo:
    return ReleaseInfo(
        tag=f"v{version}",
        version=version,
        name=f"VISE {version}",
        html_url=f"https://github.com/letilav0/VISE/releases/tag/v{version}",
        published_at="2026-01-02T03:04:05Z",
        notes="## Notes\n- Fixes",
        asset_name=f"VISE-Runner-Bundle-{version}-windows-x64.zip",
        asset_url=f"https://example.invalid/VISE-Runner-Bundle-{version}-windows-x64.zip",
        asset_size=123,
        prerelease=False,
    )


def build_bundle_zip(
    version: str = "0.9.9",
    *,
    files: dict[str, bytes | str] | None = None,
    manifest_override: dict[str, Any] | None = None,
    top_dir: str | None = None,
    include_sums: bool = True,
    checksum_overrides: dict[str, str] | None = None,
    extra_sums: dict[str, str] | None = None,
    omit: set[str] | None = None,
) -> bytes:
    manifest: dict[str, Any] = {
        "schema": "vise.bundle_manifest.v1",
        "version": version,
        "platform": "windows-x64",
        "target_build": "1.0.2.1",
        "abi": "1.7",
        "features": ["packages"],
        "entry_proxy": "xinput1_4.dll",
        "core_library": "vise_core.dll",
        "bundled_plugins": [
            "plugins/hello.asi",
            "plugins/vise-menu.asi",
            "plugins/vise-luau.asi",
        ],
        "preserved_user_files": [
            "vise.ini",
            "plugins/vise-menu-settings.json",
            "plugins/vise-mnk.ini",
        ],
    }
    if manifest_override:
        manifest.update(manifest_override)

    payload: dict[str, bytes] = {
        "vise-bundle.json": (json.dumps(manifest, indent=2) + "\n").encode("utf-8"),
        "xinput1_4.dll": b"MZ new proxy",
        "vise_core.dll": b"MZ new core",
        "profiles/1.0.2.1.json": b'{"schema":"vise.profile.v1"}\n',
        "profiles/natives.1.0.2.1.json": b'{"schema":"vise.native_map.v1"}\n',
        "plugins/hello.asi": b"asi:new hello",
        "plugins/vise-menu.asi": b"asi:new menu",
        "plugins/vise-luau.asi": b"asi:new luau",
        "README.md": b"# VISE\n",
        "tools/vpatch_check.py": b"print('ok')\n",
    }
    for rel, content in (files or {}).items():
        payload[rel] = content.encode("utf-8") if isinstance(content, str) else content
    for rel in (omit or set()):
        payload.pop(rel, None)

    if top_dir is None:
        top_dir = f"VISE-Runner-Bundle-{version}-windows-x64"
    prefix = f"{top_dir}/" if top_dir else ""

    buffer = io.BytesIO()
    with zipfile.ZipFile(buffer, "w", zipfile.ZIP_DEFLATED) as archive:
        for rel in sorted(payload):
            archive.writestr(prefix + rel, payload[rel])
        if include_sums:
            lines: list[str] = []
            for rel in sorted(payload):
                digest = hashlib.sha256(payload[rel]).hexdigest()
                if checksum_overrides and rel in checksum_overrides:
                    digest = checksum_overrides[rel]
                lines.append(f"{digest}  {rel}")
            for rel, digest in (extra_sums or {}).items():
                lines.append(f"{digest}  {rel}")
            archive.writestr(prefix + "SHA256SUMS.txt", ("\n".join(lines) + "\n").encode("utf-8"))
    return buffer.getvalue()


def zip_with_extra_entry(
    base_zip: bytes,
    name: str,
    data: bytes = b"evil",
    *,
    symlink: bool = False,
) -> bytes:
    buffer = io.BytesIO()
    with zipfile.ZipFile(io.BytesIO(base_zip), "r") as source, zipfile.ZipFile(
        buffer, "w", zipfile.ZIP_DEFLATED
    ) as destination:
        for info in source.infolist():
            destination.writestr(info, source.read(info.filename))
        info = zipfile.ZipInfo(name)
        if symlink:
            info.create_system = 3
            info.external_attr = 0o120777 << 16
        destination.writestr(info, data)
    return buffer.getvalue()


def snapshot_tree(root: Path) -> dict[str, bytes | None]:
    snapshot: dict[str, bytes | None] = {}
    for path in sorted(root.rglob("*")):
        rel = path.relative_to(root).as_posix()
        if path.is_dir():
            snapshot[rel + "/"] = None
        else:
            snapshot[rel] = path.read_bytes()
    return snapshot


class FakeResponse:
    def __init__(self, body: bytes | str, headers: dict[str, str] | None = None):
        self._body = body
        self.headers = headers or {}

    def read(self):
        return self._body

    def __enter__(self):
        return self

    def __exit__(self, *exc_info):
        return False


class FakeOpener:
    def __init__(self, *responses: bytes | str | FakeResponse | Exception):
        self.responses = iter(responses)
        self.requests: list[tuple[Any, Any]] = []

    def open(self, request, timeout=None):
        self.requests.append((request, timeout))
        response = next(self.responses)
        if isinstance(response, Exception):
            raise response
        if isinstance(response, FakeResponse):
            return response
        return FakeResponse(response)


def release_json(version: str = "0.9.9", assets: list[dict[str, Any]] | None = None, **overrides: Any) -> bytes:
    data: dict[str, Any] = {
        "tag_name": f"v{version}",
        "name": f"VISE {version}",
        "html_url": f"https://github.com/letilav0/VISE/releases/tag/v{version}",
        "published_at": "2026-01-02T03:04:05Z",
        "body": "## Notes\n- Fixes",
        "prerelease": False,
        "assets": assets
        if assets is not None
        else [
            {
                "name": f"VISE-Linux-Runner-Bundle-{version}-linux-x64.tar.gz",
                "browser_download_url": "https://example.invalid/linux.tar.gz",
                "size": 12,
            },
            {
                "name": f"VISE-Runner-Bundle-{version}-windows-x64.zip",
                "browser_download_url": "https://example.invalid/win.zip",
                "size": 34,
            },
        ],
    }
    data.update(overrides)
    return json.dumps(data).encode("utf-8")


def mirror_release_json(hub_url: str, archive: bytes, sums: bytes) -> bytes:
    path = f"{hub_url}/api/v1/releases/v0.9.9"
    return release_json(
        html_url=f"{hub_url}/releases/v0.9.9",
        draft=False,
        assets=[
            {
                "name": name,
                "browser_download_url": f"{path}/{name}",
                "size": len(payload),
                "sha256": hashlib.sha256(payload).hexdigest(),
                "content_type": content_type,
            }
            for name, payload, content_type in (
                (make_release().asset_name, archive, "application/zip"),
                ("SHA256SUMS.txt", sums, "text/plain; charset=utf-8"),
            )
        ],
    )


def github_http_error(status: int) -> urllib.error.HTTPError:
    return urllib.error.HTTPError(GITHUB_API_URL, status, "unavailable", None, None)


# ---------------------------------------------------------------------------
# fetch_latest_release
# ---------------------------------------------------------------------------


def test_fetch_latest_release_selects_windows_asset() -> None:
    opener = FakeOpener(release_json("0.9.10"))
    release = fetch_latest_release(timeout=5.0, opener=opener)

    assert release.tag == "v0.9.10"
    assert release.version == "0.9.10"
    assert release.name == "VISE 0.9.10"
    assert release.html_url == "https://github.com/letilav0/VISE/releases/tag/v0.9.10"
    assert release.published_at == "2026-01-02T03:04:05Z"
    assert release.notes.startswith("## Notes")
    assert release.asset_name == "VISE-Runner-Bundle-0.9.10-windows-x64.zip"
    assert release.asset_url == "https://example.invalid/win.zip"
    assert release.asset_size == 34
    assert release.prerelease is False
    assert release.source == "github"
    assert len(opener.requests) == 1

    request, timeout = opener.requests[0]
    assert request.full_url == GITHUB_API_URL
    assert request.get_header("Accept") == "application/vnd.github+json"
    assert "VISE-Manager" in request.get_header("User-agent")
    assert timeout == 5.0


def test_windows_asset_regex() -> None:
    assert WINDOWS_ASSET_RE.match("VISE-Runner-Bundle-0.9.10-windows-x64.zip")
    assert WINDOWS_ASSET_RE.match("VISE-Runner-Bundle-0.9.9-windows-x64.zip")
    assert WINDOWS_ASSET_RE.match("VISE-Runner-Bundle-1-windows-x64.zip") is None
    assert WINDOWS_ASSET_RE.match("VISE-Runner-Bundle-0.9.9-windows-x86.zip") is None
    assert WINDOWS_ASSET_RE.match("VISE-Runner-Bundle-0.9.9-linux-x64.tar.gz") is None
    assert WINDOWS_ASSET_RE.match("VISE-Linux-Runner-Bundle-0.9.9-windows-x64.zip") is None


def test_fetch_latest_release_no_windows_asset() -> None:
    opener = FakeOpener(
        release_json(
            "0.9.9",
            assets=[
                {
                    "name": "VISE-Linux-Runner-Bundle-0.9.9-linux-x64.tar.gz",
                    "browser_download_url": "https://example.invalid/linux.tar.gz",
                },
                {
                    "name": "VISE-Runner-Bundle-0.9.9-windows-x86.zip",
                    "browser_download_url": "https://example.invalid/win32.zip",
                },
            ],
        )
    )
    with pytest.raises(UpdateError, match="Windows x64 bundle asset"):
        fetch_latest_release(opener=opener)
    assert len(opener.requests) == 1


@pytest.mark.parametrize(
    "body",
    [
        b"not json",
        b"[]",
        json.dumps({"assets": []}).encode("utf-8"),
        json.dumps({"tag_name": "v", "assets": []}).encode("utf-8"),
        json.dumps({"tag_name": "v0.9.9", "assets": "nope"}).encode("utf-8"),
        json.dumps(
            {
                "tag_name": "v0.9.9",
                "assets": [{"name": "VISE-Runner-Bundle-0.9.9-windows-x64.zip"}],
            }
        ).encode("utf-8"),
        b"\xff\xfe\x00",
    ],
)
def test_fetch_latest_release_rejects_bad_payloads(body: bytes) -> None:
    opener = FakeOpener(body)
    with pytest.raises(UpdateError):
        fetch_latest_release(opener=opener)
    assert len(opener.requests) == 1


@pytest.mark.parametrize("failure", [403, 404, 451, 500, 503, urllib.error.URLError("offline"), TimeoutError()])
def test_fetch_latest_release_falls_back_to_configured_hub(failure) -> None:
    hub_url = "http://127.0.0.1:8073"
    archive = b"archive"
    sums = b"checksums"
    opener = FakeOpener(
        github_http_error(failure) if isinstance(failure, int) else failure,
        mirror_release_json(hub_url, archive, sums),
    )
    log: list[str] = []

    release = fetch_latest_release(timeout=4.0, opener=opener, hub_url=hub_url + "/", on_fallback=log.append)

    assert release.source == "mirror"
    assert release.tag == "v0.9.9"
    assert release.asset_size == len(archive)
    assert release.sha256 == hashlib.sha256(archive).hexdigest()
    assert release.checksums_sha256 == hashlib.sha256(sums).hexdigest()
    assert [(req.full_url, timeout) for req, timeout in opener.requests] == [
        (GITHUB_API_URL, 4.0), (hub_url + "/api/v1/releases/latest", 4.0),
    ]
    assert opener.requests[1][0].get_header("Accept") == "application/json"
    assert opener.requests[1][0].get_header("User-agent") == updater.USER_AGENT
    assert log[0].startswith("GitHub unavailable (") and log[0].endswith(f"using {hub_url}")


@pytest.mark.parametrize("status", [400, 401, 422, 429])
def test_fetch_latest_release_does_not_fall_back_for_other_http_errors(status) -> None:
    opener = FakeOpener(github_http_error(status))
    with pytest.raises(UpdateError, match=f"HTTP {status}"):
        fetch_latest_release(opener=opener)
    assert len(opener.requests) == 1


def test_fetch_latest_release_reports_both_lookup_failures() -> None:
    opener = FakeOpener(github_http_error(404), urllib.error.URLError("mirror offline"))
    with pytest.raises(UpdateError, match="GitHub release lookup failed: HTTP 404.*mirror lookup failed:.*mirror offline"):
        fetch_latest_release(opener=opener)


@pytest.mark.parametrize("hub_override", [None, "https://mirror.example/"])
def test_fetch_latest_release_uses_environment_or_default(monkeypatch, hub_override) -> None:
    if hub_override is None:
        monkeypatch.delenv("VISE_HUB_URL", raising=False)
    else:
        monkeypatch.setenv("VISE_HUB_URL", hub_override)
    hub_url = hub_override.rstrip("/") if hub_override else "https://vise.website"
    opener = FakeOpener(github_http_error(404), mirror_release_json(hub_url, b"zip", b"sums"))

    assert fetch_latest_release(opener=opener).mirror_url == hub_url
    assert opener.requests[1][0].full_url == hub_url + "/api/v1/releases/latest"


@pytest.mark.parametrize("hub_override", [None, "https://override.example/"])
def test_bridge_resolves_hub_for_both_release_checks(tmp_path, monkeypatch, hub_override) -> None:
    from vise_manager.bridge import ManagerBridge
    from vise_manager.settings import ManagerSettings

    configured_hub = "https://configured.example"
    expected_hub = hub_override.rstrip("/") if hub_override else configured_hub
    mirror_payload = mirror_release_json(expected_hub, b"zip", b"sums")
    opener = FakeOpener(github_http_error(404), mirror_payload, github_http_error(451), mirror_payload)
    monkeypatch.setattr(updater.urllib.request, "urlopen", opener.open)
    bridge = ManagerBridge(
        settings=ManagerSettings(hub_url=configured_hub),
        persist_settings=False,
        work_dir=tmp_path,
        env={"VISE_HUB_URL": hub_override} if hub_override else {},
        detect_fn=lambda _env: [],
    )

    result = bridge.check_updates(synchronous=True)

    assert [req.full_url for req, _ in opener.requests] == [
        GITHUB_API_URL, expected_hub + "/api/v1/releases/latest",
        GITHUB_API_URL, expected_hub + "/api/v1/releases/latest",
    ]
    assert f"GitHub unavailable (HTTP 404 unavailable); using {expected_hub}" in [
        entry["message"] for entry in result["state"]["activity"]
    ]


def test_fetch_latest_release_default_urlopen_is_offline_injectable(monkeypatch) -> None:
    captured: dict[str, Any] = {}

    class Response:
        def __enter__(self):
            return self

        def __exit__(self, *exc_info):
            return False

        def read(self):
            return release_json("0.9.9")

    def fake_urlopen(request, timeout=None):
        captured["url"] = request.full_url
        captured["accept"] = request.get_header("Accept")
        captured["timeout"] = timeout
        return Response()

    monkeypatch.setattr(updater.urllib.request, "urlopen", fake_urlopen)
    release = fetch_latest_release(timeout=1.5)
    assert release.version == "0.9.9"
    assert captured["url"] == GITHUB_API_URL
    assert captured["accept"] == "application/vnd.github+json"
    assert captured["timeout"] == 1.5


# ---------------------------------------------------------------------------
# plan_update
# ---------------------------------------------------------------------------


def test_plan_update_version_compare_numeric(tmp_path: Path) -> None:
    runner = tmp_path / "runner"
    runner.mkdir()
    install = make_install(runner)

    def bundle(version: str, **overrides: Any) -> InstalledBundle:
        data: dict[str, Any] = {
            "version": version,
            "abi": "1.7",
            "target_build": "1.0.2.1",
            "platform": "windows-x64",
        }
        data.update(overrides)
        return InstalledBundle(**data)

    # 0.9.10 > 0.9.8 (numeric, not lexicographic)
    plan = plan_update(install, bundle("0.9.8"), make_release("0.9.10"))
    assert plan.needs_update is True
    assert plan.install_id == "custom-test"
    assert plan.runner_dir == runner
    assert plan.current_version == "0.9.8"
    assert plan.latest_version == "0.9.10"
    assert "0.9.8" in plan.reason and "0.9.10" in plan.reason

    # Installed is newer than release -> no downgrade.
    plan = plan_update(install, bundle("0.9.10"), make_release("0.9.8"))
    assert plan.needs_update is False
    assert "newer" in plan.reason.lower()

    # Equal versions -> up to date.
    plan = plan_update(install, bundle("0.9.9"), make_release("0.9.9"))
    assert plan.needs_update is False
    assert "up to date" in plan.reason.lower()

    # Equivalent padded versions compare equal.
    plan = plan_update(install, bundle("0.9"), make_release("0.9.0"))
    assert plan.needs_update is False

    # Missing manifest -> needs update.
    plan = plan_update(install, None, make_release("0.9.9"))
    assert plan.needs_update is True
    assert plan.current_version is None
    assert "manifest" in plan.reason.lower()

    # Unparseable installed version -> needs update.
    plan = plan_update(install, bundle("banana"), make_release("0.9.9"))
    assert plan.needs_update is True
    assert "banana" in plan.reason

    # Incomplete/differing ABI/build metadata -> needs update even on same version.
    plan = plan_update(install, bundle("0.9.9", abi=None), make_release("0.9.9"))
    assert plan.needs_update is True
    assert "abi" in plan.reason.lower()
    plan = plan_update(install, bundle("0.9.9", target_build=None), make_release("0.9.9"))
    assert plan.needs_update is True
    plan = plan_update(install, bundle("0.9.9", platform="linux-x64"), make_release("0.9.9"))
    assert plan.needs_update is True

    # Invalid release version is a plan error.
    with pytest.raises(UpdateError):
        plan_update(install, bundle("0.9.8"), make_release("not-a-version"))


# ---------------------------------------------------------------------------
# perform_update
# ---------------------------------------------------------------------------


def test_perform_update_success_preserves_user_files(tmp_path: Path, make_runner) -> None:
    runner = make_runner("runner", version="0.9.8")
    (runner / "mods" / "stream").mkdir(parents=True)
    (runner / "mods" / "stream" / "override.rpf").write_bytes(b"user rpf")
    (runner / "mods" / "README.txt").write_text("mods readme", encoding="utf-8")
    (runner / "packages" / "my_mod").mkdir(parents=True)
    (runner / "packages" / "my_mod" / "vise.mod.json").write_text(
        '{"schema":"vise.mod.v1"}', encoding="utf-8"
    )
    (runner / "scripts" / "user.luau").write_text("print('user')\n", encoding="utf-8")
    (runner / "plugins" / "custom.asi").write_bytes(b"third party")
    (runner / "plugins" / "vise-menu-settings.json").write_text('{"user":true}', encoding="utf-8")
    (runner / "plugins" / "vise-mnk.ini").write_text("[mnk]\n", encoding="utf-8")
    (runner / "saves").mkdir()
    (runner / "saves" / "slot1.sav").write_bytes(b"save")
    (runner / "data").mkdir()
    (runner / "data" / "cache.bin").write_bytes(b"data")
    (runner / "config.toml").write_text("x = 1\n", encoding="utf-8")

    original_ini = (runner / "vise.ini").read_bytes()
    original_script = (runner / "scripts" / "example.luau").read_bytes()
    original_custom = (runner / "plugins" / "custom.asi").read_bytes()
    original_sdl = (runner / "SDL3.dll").read_bytes()
    original_exe = (runner / "larp.exe").read_bytes()

    install = make_install(runner)
    release = make_release("0.9.9")
    plan = plan_update(install, inspect_install(runner), release)
    assert plan.needs_update is True

    archive = build_bundle_zip(
        "0.9.9",
        files={
            "vise.ini": "OVERWRITE INI\n",
            "mods/stream/override.rpf": b"overwrite",
            "mods/injected.txt": "nope",
            "packages/my_mod/vise.mod.json": '{"overwrite":true}',
            "scripts/example.luau": "print('overwrite')\n",
            "scripts/new.luau": "print('new')\n",
            "plugins/custom.asi": b"overwrite custom",
            "plugins/vise-menu-settings.json": "{}",
            "plugins/vise-mnk.ini": "bad",
            "saves/slot1.sav": b"bad",
            "data/cache.bin": b"bad",
            "config.toml": "bad",
            "SDL3.dll": b"bad",
            "larp.exe": b"bad",
            "extra/unknown.txt": "skip",
        },
    )
    messages: list[str] = []
    result = perform_update(
        plan,
        work_dir=tmp_path / "work",
        fetch_bytes=lambda rel: archive,
        progress=messages.append,
    )

    assert result.ok is True
    assert result.updated is True
    assert result.error is None
    assert result.from_version == "0.9.8"
    assert result.to_version == "0.9.9"
    assert result.downloaded_asset == (
        tmp_path / "work" / "downloads" / "VISE-Runner-Bundle-0.9.9-windows-x64.zip"
    )
    assert result.downloaded_asset.read_bytes() == archive
    assert result.backup_dir is not None
    assert result.backup_dir.parent == tmp_path / "work" / "backups"
    assert result.backup_dir.name.endswith("-custom-test")

    # Backup contains every replaced existing file.
    assert (result.backup_dir / "xinput1_4.dll").read_bytes() == b"MZ proxy"
    assert (result.backup_dir / "vise_core.dll").read_bytes() == b"MZ core"
    assert (result.backup_dir / "vise-bundle.json").is_file()
    assert (result.backup_dir / "plugins" / "hello.asi").read_bytes() == b"asi:hello.asi"

    # Runtime files updated.
    assert (runner / "xinput1_4.dll").read_bytes() == b"MZ new proxy"
    assert (runner / "vise_core.dll").read_bytes() == b"MZ new core"
    assert json.loads((runner / "vise-bundle.json").read_text(encoding="utf-8"))["version"] == "0.9.9"
    assert (runner / "profiles" / "1.0.2.1.json").is_file()
    assert (runner / "plugins" / "hello.asi").read_bytes() == b"asi:new hello"
    assert (runner / "plugins" / "vise-menu.asi").read_bytes() == b"asi:new menu"
    assert (runner / "plugins" / "vise-luau.asi").read_bytes() == b"asi:new luau"
    assert (runner / "README.md").read_bytes() == b"# VISE\n"
    assert (runner / "tools" / "vpatch_check.py").is_file()
    assert (runner / "SHA256SUMS.txt").is_file()
    assert (runner / "scripts" / "new.luau").read_text(encoding="utf-8") == "print('new')\n"

    # User files preserved byte-for-byte.
    assert (runner / "vise.ini").read_bytes() == original_ini
    assert (runner / "scripts" / "example.luau").read_bytes() == original_script
    assert (runner / "scripts" / "user.luau").read_text(encoding="utf-8") == "print('user')\n"
    assert (runner / "plugins" / "custom.asi").read_bytes() == original_custom
    assert (runner / "mods" / "stream" / "override.rpf").read_bytes() == b"user rpf"
    assert not (runner / "mods" / "injected.txt").exists()
    assert (runner / "packages" / "my_mod" / "vise.mod.json").read_text(encoding="utf-8") == (
        '{"schema":"vise.mod.v1"}'
    )
    assert (runner / "plugins" / "vise-menu-settings.json").read_text(encoding="utf-8") == (
        '{"user":true}'
    )
    assert (runner / "plugins" / "vise-mnk.ini").read_text(encoding="utf-8") == "[mnk]\n"
    assert (runner / "saves" / "slot1.sav").read_bytes() == b"save"
    assert (runner / "data" / "cache.bin").read_bytes() == b"data"
    assert (runner / "config.toml").read_text(encoding="utf-8") == "x = 1\n"
    assert (runner / "SDL3.dll").read_bytes() == original_sdl
    assert (runner / "larp.exe").read_bytes() == original_exe
    assert not (runner / "extra" / "unknown.txt").exists()

    # file lists and progress log
    for expected in (
        "xinput1_4.dll",
        "vise_core.dll",
        "vise-bundle.json",
        "profiles/1.0.2.1.json",
        "plugins/hello.asi",
        "README.md",
        "tools/vpatch_check.py",
        "SHA256SUMS.txt",
        "scripts/new.luau",
    ):
        assert expected in result.files_written
    assert "xinput1_4.dll.off" not in result.files_written
    assert result.files_written[-1] == "vise-bundle.json"

    for expected in (
        "vise.ini",
        "scripts/example.luau",
        "plugins/custom.asi",
        "mods/stream/override.rpf",
        "packages/my_mod/vise.mod.json",
        "plugins/vise-menu-settings.json",
        "plugins/vise-mnk.ini",
        "SDL3.dll",
        "larp.exe",
        "config.toml",
    ):
        assert expected in result.files_preserved

    assert messages
    assert messages == result.log
    assert any("Update complete" in message for message in messages)


def test_perform_update_disabled_proxy_stays_disabled(tmp_path: Path, make_runner) -> None:
    runner = make_runner("runner", version="0.9.8", enabled=False)
    assert not (runner / "xinput1_4.dll").exists()
    assert (runner / "xinput1_4.dll.off").read_bytes() == b"MZ proxy"

    plan = plan_update(make_install(runner), inspect_install(runner), make_release("0.9.9"))
    archive = build_bundle_zip("0.9.9")
    result = perform_update(
        plan,
        work_dir=tmp_path / "work",
        fetch_bytes=lambda rel: archive,
    )

    assert result.ok is True
    assert result.updated is True
    assert not (runner / "xinput1_4.dll").exists()
    assert (runner / "xinput1_4.dll.off").read_bytes() == b"MZ new proxy"
    assert "xinput1_4.dll.off" in result.files_written
    assert "xinput1_4.dll" not in result.files_written
    assert result.backup_dir is not None
    assert (result.backup_dir / "xinput1_4.dll.off").read_bytes() == b"MZ proxy"


def test_perform_update_sha_mismatch_rejected_and_runner_untouched(
    tmp_path: Path, make_runner
) -> None:
    runner = make_runner("runner", version="0.9.8")
    before = snapshot_tree(runner)
    plan = plan_update(make_install(runner), inspect_install(runner), make_release("0.9.9"))

    archive = build_bundle_zip("0.9.9", checksum_overrides={"xinput1_4.dll": "0" * 64})
    result = perform_update(plan, work_dir=tmp_path / "work", fetch_bytes=lambda rel: archive)

    assert result.ok is False
    assert result.updated is False
    assert result.error is not None
    assert "SHA-256 mismatch" in result.error
    assert "xinput1_4.dll" in result.error
    assert snapshot_tree(runner) == before
    assert result.backup_dir is None
    assert not (tmp_path / "work" / "backups").exists()


def test_perform_update_missing_checksummed_file_and_missing_sums(
    tmp_path: Path, make_runner
) -> None:
    runner = make_runner("runner", version="0.9.8")
    before = snapshot_tree(runner)
    plan = plan_update(make_install(runner), inspect_install(runner), make_release("0.9.9"))

    missing_file = build_bundle_zip(
        "0.9.9", extra_sums={"scripts/ghost.luau": "a" * 64}
    )
    result = perform_update(
        plan, work_dir=tmp_path / "work1", fetch_bytes=lambda rel: missing_file
    )
    assert result.ok is False
    assert "missing file" in (result.error or "").lower()
    assert "scripts/ghost.luau" in (result.error or "")
    assert snapshot_tree(runner) == before

    no_sums = build_bundle_zip("0.9.9", include_sums=False)
    result = perform_update(plan, work_dir=tmp_path / "work2", fetch_bytes=lambda rel: no_sums)
    assert result.ok is False
    assert "SHA256SUMS.txt" in (result.error or "")
    assert snapshot_tree(runner) == before

    malformed_sums = build_bundle_zip(
        "0.9.9",
        top_dir="VISE-Runner-Bundle-0.9.9-windows-x64",
    )
    # Replace SHA256SUMS with a malformed line while keeping the archive valid.
    buffer = io.BytesIO()
    with zipfile.ZipFile(io.BytesIO(malformed_sums), "r") as source, zipfile.ZipFile(
        buffer, "w", zipfile.ZIP_DEFLATED
    ) as destination:
        for info in source.infolist():
            data = source.read(info.filename)
            if info.filename.endswith("SHA256SUMS.txt"):
                data = b"not-a-checksum-line\n"
            destination.writestr(info, data)
    result = perform_update(
        plan, work_dir=tmp_path / "work3", fetch_bytes=lambda rel: buffer.getvalue()
    )
    assert result.ok is False
    assert "malformed" in (result.error or "").lower()
    assert snapshot_tree(runner) == before


@pytest.mark.parametrize(
    "entry_name",
    [
        "../evil.txt",
        "../../evil.txt",
        "sub/../../evil.txt",
        "ok/../../../evil.txt",
        "/evil.txt",
        "C:/evil.txt",
        "C:evil.txt",
        r"..\evil.txt",
        "sub/C:/evil.txt",
    ],
)
def test_perform_update_rejects_zip_traversal_and_absolute_paths(
    tmp_path: Path, make_runner, entry_name: str
) -> None:
    runner = make_runner("runner", version="0.9.8")
    before = snapshot_tree(runner)
    plan = plan_update(make_install(runner), inspect_install(runner), make_release("0.9.9"))
    archive = zip_with_extra_entry(build_bundle_zip("0.9.9"), entry_name)

    result = perform_update(
        plan, work_dir=tmp_path / "work", fetch_bytes=lambda rel: archive
    )

    assert result.ok is False
    assert result.updated is False
    assert result.error is not None
    assert "unsafe archive entry" in result.error
    assert snapshot_tree(runner) == before
    assert not (tmp_path / "evil.txt").exists()
    assert not (runner.parent / "evil.txt").exists()


def test_perform_update_rejects_symlink_entry(tmp_path: Path, make_runner) -> None:
    runner = make_runner("runner", version="0.9.8")
    before = snapshot_tree(runner)
    plan = plan_update(make_install(runner), inspect_install(runner), make_release("0.9.9"))
    archive = zip_with_extra_entry(
        build_bundle_zip("0.9.9"),
        "VISE-Runner-Bundle-0.9.9-windows-x64/link",
        b"target",
        symlink=True,
    )

    result = perform_update(
        plan, work_dir=tmp_path / "work", fetch_bytes=lambda rel: archive
    )

    assert result.ok is False
    assert "symlink" in (result.error or "").lower()
    assert snapshot_tree(runner) == before


@pytest.mark.parametrize(
    "archive",
    [
        build_bundle_zip("0.9.9", manifest_override={"schema": "wrong"}),
        build_bundle_zip("0.9.9", omit={"vise-bundle.json"}),
        build_bundle_zip("0.9.9", files={"vise-bundle.json": b"{"}),
        build_bundle_zip("0.9.9", files={"vise-bundle.json": b"[]"}),
    ],
    ids=["bad-schema", "missing", "invalid-json", "not-object"],
)
def test_perform_update_rejects_bad_or_missing_manifest(
    tmp_path: Path, make_runner, archive: bytes
) -> None:
    runner = make_runner("runner", version="0.9.8")
    before = snapshot_tree(runner)
    plan = plan_update(make_install(runner), inspect_install(runner), make_release("0.9.9"))

    result = perform_update(
        plan, work_dir=tmp_path / "work", fetch_bytes=lambda rel: archive
    )

    assert result.ok is False
    error = (result.error or "").lower()
    assert "vise-bundle.json" in error or "manifest" in error or "schema" in error
    assert snapshot_tree(runner) == before


def test_perform_update_bad_zip_and_fetch_errors_return_result(
    tmp_path: Path, make_runner
) -> None:
    runner = make_runner("runner", version="0.9.8")
    before = snapshot_tree(runner)
    plan = plan_update(make_install(runner), inspect_install(runner), make_release("0.9.9"))

    result = perform_update(
        plan, work_dir=tmp_path / "w1", fetch_bytes=lambda rel: b"not a zip"
    )
    assert result.ok is False
    assert "zip" in (result.error or "").lower()
    assert snapshot_tree(runner) == before

    result = perform_update(
        plan, work_dir=tmp_path / "w2", fetch_bytes=lambda rel: "text"
    )
    assert result.ok is False
    assert "bytes" in (result.error or "").lower()
    assert snapshot_tree(runner) == before

    def boom(rel: ReleaseInfo) -> bytes:
        raise RuntimeError("network down")

    result = perform_update(plan, work_dir=tmp_path / "w3", fetch_bytes=boom)
    assert result.ok is False
    assert result.error == "network down"
    assert snapshot_tree(runner) == before

    def update_boom(rel: ReleaseInfo) -> bytes:
        raise UpdateError("fetch failed")

    result = perform_update(plan, work_dir=tmp_path / "w4", fetch_bytes=update_boom)
    assert result.ok is False
    assert result.error == "fetch failed"
    assert snapshot_tree(runner) == before

    missing_runner = make_install(tmp_path / "missing")
    missing_plan = plan_update(missing_runner, None, make_release("0.9.9"))
    result = perform_update(
        missing_plan,
        work_dir=tmp_path / "w5",
        fetch_bytes=lambda rel: build_bundle_zip("0.9.9"),
    )
    assert result.ok is False
    assert "does not exist" in (result.error or "").lower()
    assert "Update failed" in result.log[-1]


def test_perform_update_rolls_back_on_replace_failure(
    tmp_path: Path, make_runner, monkeypatch
) -> None:
    runner = make_runner("runner", version="0.9.8")
    before = snapshot_tree(runner)
    plan = plan_update(make_install(runner), inspect_install(runner), make_release("0.9.9"))
    archive = build_bundle_zip("0.9.9")
    real_replace = os.replace

    def flaky_replace(src, dst):
        if Path(dst).name == "vise-bundle.json":
            raise OSError("simulated disk failure")
        return real_replace(src, dst)

    monkeypatch.setattr(updater.os, "replace", flaky_replace)
    result = perform_update(
        plan, work_dir=tmp_path / "work", fetch_bytes=lambda rel: archive
    )

    assert result.ok is False
    assert result.updated is False
    assert "simulated disk failure" in (result.error or "")
    assert snapshot_tree(runner) == before
    assert result.files_written == []
    assert result.backup_dir is not None
    assert (result.backup_dir / "xinput1_4.dll").is_file()
    assert not list(runner.rglob("*.vise-new-*"))


def test_perform_update_rollback_removes_new_files_and_dirs(
    tmp_path: Path, make_runner, monkeypatch
) -> None:
    runner = make_runner("runner", version="0.9.8")
    before = snapshot_tree(runner)
    plan = plan_update(make_install(runner), inspect_install(runner), make_release("0.9.9"))
    archive = build_bundle_zip(
        "0.9.9", files={"newdir/newfile.txt": b"new content"}
    )
    real_replace = os.replace
    calls = {"count": 0}

    def flaky_replace(src, dst):
        calls["count"] += 1
        if calls["count"] == 2:
            raise OSError("boom on second replace")
        return real_replace(src, dst)

    monkeypatch.setattr(updater.os, "replace", flaky_replace)
    result = perform_update(
        plan, work_dir=tmp_path / "work", fetch_bytes=lambda rel: archive
    )

    assert result.ok is False
    assert "boom on second replace" in (result.error or "")
    assert snapshot_tree(runner) == before
    assert not (runner / "newdir").exists()
    assert result.files_written == []


def test_perform_update_keeps_disabled_bundled_plugin_disabled(
    tmp_path: Path, make_runner
) -> None:
    runner = make_runner("runner", version="0.9.8")
    disabled_dir = runner / "plugins" / ".disabled"
    disabled_dir.mkdir(parents=True, exist_ok=True)
    (runner / "plugins" / "hello.asi").rename(disabled_dir / "hello.asi")

    before_plugin = (disabled_dir / "hello.asi").read_bytes()
    plan = plan_update(make_install(runner), inspect_install(runner), make_release("0.9.9"))
    result = perform_update(
        plan, work_dir=tmp_path / "work", fetch_bytes=lambda rel: build_bundle_zip("0.9.9")
    )

    assert result.ok is True
    assert not (runner / "plugins" / "hello.asi").exists()
    assert (disabled_dir / "hello.asi").read_bytes() == b"asi:new hello"
    assert (disabled_dir / "hello.asi").read_bytes() != before_plugin
    assert "plugins/.disabled/hello.asi" in result.files_written
    assert "plugins/hello.asi" not in result.files_written


def test_perform_update_uses_old_and_new_manifest_lists(
    tmp_path: Path, make_runner
) -> None:
    runner = make_runner("runner", version="0.9.8")
    (runner / "custom_settings.json").write_text("user", encoding="utf-8")
    plan = plan_update(make_install(runner), inspect_install(runner), make_release("0.9.9"))
    archive = build_bundle_zip(
        "0.9.9",
        manifest_override={
            "bundled_plugins": ["plugins/hello.asi", "plugins/vise-vfs.asi"],
            "preserved_user_files": ["vise.ini", "custom_settings.json"],
        },
        files={
            "plugins/vise-vfs.asi": b"vfs",
            "custom_settings.json": "overwrite",
        },
    )

    result = perform_update(
        plan, work_dir=tmp_path / "work", fetch_bytes=lambda rel: archive
    )

    assert result.ok is True
    # New bundled plugin is installed.
    assert (runner / "plugins" / "vise-vfs.asi").read_bytes() == b"vfs"
    # Plugin bundled in the old manifest still updates even though new manifest drops it.
    assert (runner / "plugins" / "vise-menu.asi").read_bytes() == b"asi:new menu"
    # New manifest's preserved_user_files entry is preserved.
    assert (runner / "custom_settings.json").read_text(encoding="utf-8") == "user"


@pytest.mark.parametrize("top_dir", ["", "VISE-Runner-Bundle-0.9.9-windows-x64"])
def test_perform_update_accepts_root_and_single_top_level_archives(
    tmp_path: Path, make_runner, top_dir: str
) -> None:
    runner = make_runner("runner", version="0.9.8")
    plan = plan_update(make_install(runner), inspect_install(runner), make_release("0.9.9"))
    archive = build_bundle_zip("0.9.9", top_dir=top_dir)

    result = perform_update(
        plan, work_dir=tmp_path / "work", fetch_bytes=lambda rel: archive
    )

    assert result.ok is True
    assert (runner / "xinput1_4.dll").read_bytes() == b"MZ new proxy"
    assert (runner / "vise-bundle.json").is_file()


def test_perform_update_default_download_is_offline_injectable(
    tmp_path: Path, make_runner, monkeypatch
) -> None:
    runner = make_runner("runner", version="0.9.8")
    release = make_release("0.9.9")
    release.asset_url = f"https://github.com/letilav0/VISE/releases/download/v0.9.9/{release.asset_name}"
    plan = plan_update(make_install(runner), inspect_install(runner), release)
    archive = build_bundle_zip("0.9.9")
    opener = FakeOpener(archive)
    monkeypatch.setattr(updater.urllib.request, "build_opener", lambda _handler: opener)
    result = perform_update(plan, work_dir=tmp_path / "work")

    assert result.ok is True
    request, timeout = opener.requests[0]
    assert request.full_url == plan.release.asset_url
    assert timeout == updater.DOWNLOAD_TIMEOUT
    assert result.downloaded_asset is not None
    assert result.downloaded_asset.read_bytes() == archive


@pytest.mark.parametrize(
    ("case", "error"),
    [
        ("matching", None),
        ("metadata-only", None),
        ("header-only", None),
        ("zip-body", "SHA-256 mismatch for VISE-Runner-Bundle"),
        ("zip-header", "SHA-256 mismatch for VISE-Runner-Bundle"),
        ("checksum-body", "SHA-256 mismatch for SHA256SUMS.txt"),
        ("sums-line", "in SHA256SUMS.txt"),
        ("missing-digest", "Mirror asset missing sha256"),
        ("missing-sums", "Mirror release is missing SHA256SUMS.txt"),
        ("asset-url", "outside its allowed source"),
        ("checksums-url", "outside its allowed source"),
    ],
)
def test_perform_update_verifies_mirror_download(tmp_path, make_runner, monkeypatch, case, error) -> None:
    hub_url = "http://127.0.0.1:8073"
    runner = make_runner("runner", version="0.9.8")
    before = snapshot_tree(runner)
    archive = build_bundle_zip()
    zip_digest = hashlib.sha256(archive).hexdigest()
    sums_digest = "0" * 64 if case == "sums-line" else zip_digest
    sums = f"{sums_digest}  {make_release().asset_name}\n".encode()
    metadata = json.loads(mirror_release_json(hub_url, archive, sums))
    asset, checksums = metadata["assets"]
    zip_headers = {"X-Release-SHA256": asset["sha256"]}
    sums_headers = {"X-Release-SHA256": checksums["sha256"]}

    if case in ("header-only", "missing-digest"):
        del asset["sha256"]
        del checksums["sha256"]
    if case in ("metadata-only", "missing-digest"):
        zip_headers.clear()
        sums_headers.clear()
    if case == "zip-header":
        zip_headers["X-Release-SHA256"] = "0" * 64
    if case == "missing-sums":
        metadata["assets"].remove(checksums)
    if case == "asset-url":
        asset["browser_download_url"] = "https://other.example/api/v1/releases/archive.zip"
    if case == "checksums-url":
        checksums["browser_download_url"] = f"{hub_url}/other/SHA256SUMS.txt"

    lookup = FakeOpener(github_http_error(404), json.dumps(metadata))
    release = fetch_latest_release(opener=lookup, hub_url=hub_url)
    downloads = FakeOpener(
        FakeResponse(archive + b"changed" if case == "zip-body" else archive, zip_headers),
        FakeResponse(sums + b"changed" if case == "checksum-body" else sums, sums_headers),
    )
    monkeypatch.setattr(updater.urllib.request, "build_opener", lambda _handler: downloads)
    plan = plan_update(make_install(runner), inspect_install(runner), release)
    work_dir = tmp_path / "work"

    result = perform_update(plan, work_dir=work_dir)

    if error is None:
        assert result.ok, result.error
        assert (runner / "xinput1_4.dll").read_bytes() == b"MZ new proxy"
        assert [req.full_url for req, _ in downloads.requests] == [release.asset_url, release.checksums_url]
    else:
        assert not result.ok and error in result.error
        assert result.downloaded_asset is None
        assert not list(work_dir.rglob("*"))
        assert snapshot_tree(runner) == before
        if case in ("asset-url", "checksums-url", "missing-sums"):
            assert not downloads.requests


def test_perform_update_checks_outer_github_sums_when_present(tmp_path, make_runner) -> None:
    release = make_release()
    payload = release_json(assets=[
        {"name": release.asset_name, "browser_download_url": release.asset_url},
        {"name": "SHA256SUMS.txt", "browser_download_url": "https://example.invalid/SHA256SUMS.txt"},
    ])
    release = fetch_latest_release(opener=FakeOpener(payload))
    runner = make_runner("runner", version="0.9.8")
    plan = plan_update(make_install(runner), inspect_install(runner), release)

    result = perform_update(
        plan,
        work_dir=tmp_path / "work",
        fetch_bytes=lambda _: build_bundle_zip(),
        fetch_checksums=lambda _: f"{'0' * 64}  {release.asset_name}\n".encode(),
    )

    assert not result.ok and "in SHA256SUMS.txt" in result.error
    assert result.downloaded_asset is None


@pytest.mark.parametrize(
    ("mirror_url", "target", "allowed"),
    [
        ("", "https://release-assets.githubusercontent.com/file", True),
        ("", "https://github.com/another/repo/releases/download/v1.0/file", False),
        ("https://vise.website", "https://vise.website/api/v1/releases/v1.0/file", True),
        ("https://vise.website", "https://other.example/api/v1/releases/v1.0/file", False),
        ("https://vise.website", "https://vise.website:8443/api/v1/releases/v1.0/file", False),
        ("https://vise.website", "https://vise.website:0/api/v1/releases/v1.0/file", False),
        ("https://vise.website", "https://user@vise.website/api/v1/releases/v1.0/file", False),
        ("https://vise.website", "file:///api/v1/releases/v1.0/file", False),
    ],
)
def test_release_redirects_are_limited_to_asset_sources(mirror_url, target, allowed) -> None:
    handler = updater._ReleaseRedirectHandler(mirror_url)
    request = updater.urllib.request.Request(GITHUB_API_URL)

    if allowed:
        assert handler.redirect_request(request, None, 302, "Found", {}, target).full_url == target
    else:
        with pytest.raises(UpdateError, match="release URL|Release URL"):
            handler.redirect_request(request, None, 302, "Found", {}, target)


def test_perform_update_reports_progress_on_validation_failure(
    tmp_path: Path, make_runner
) -> None:
    runner = make_runner("runner", version="0.9.8")
    plan = plan_update(make_install(runner), inspect_install(runner), make_release("0.9.9"))
    messages: list[str] = []
    archive = build_bundle_zip("0.9.9", checksum_overrides={"xinput1_4.dll": "0" * 64})

    result = perform_update(
        plan,
        work_dir=tmp_path / "work",
        fetch_bytes=lambda rel: archive,
        progress=messages.append,
    )

    assert result.ok is False
    assert messages
    assert any("failed" in message.lower() for message in messages)
    assert any("SHA-256 mismatch" in message for message in result.log)


def test_perform_update_updates_vicehook_locales_stdlib_and_fresh_install_uninstall(
    tmp_path: Path,
) -> None:
    from vise_manager.updater import PRE_VISE_PROXY_BACKUP_NAME, uninstall_vise

    runner = tmp_path / "darner-native"
    runner.mkdir()
    (runner / "darner.exe").write_bytes(b"MZ runner")
    (runner / "darner_native.dll").write_bytes(b"MZ native")
    (runner / "xinput1_4.dll").write_bytes(b"MZ orig-xinput")
    (runner / "plugins").mkdir()
    (runner / "plugins" / "my_third_party.asi").write_bytes(b"custom")
    (runner / "scripts" / "lib").mkdir(parents=True)
    (runner / "scripts" / "lib" / "game_ui.luau").write_text("-- old stdlib\n", encoding="utf-8")
    (runner / "scripts" / "my_mod.luau").write_text("-- user script\n", encoding="utf-8")

    install = make_install(runner)
    release = make_release("1.0.0")
    plan = plan_update(install, inspect_install(runner), release)
    assert plan.needs_update is True

    archive = build_bundle_zip(
        "1.0.0",
        files={
            "ViceHook.dll": b"MZ new-vicehook",
            "vise.ini": "[vise]\ntick_hz = 60\n",
            "plugins/locales/zh-CN.json": '{"hello":"你好"}',
            "scripts/lib/game_ui.luau": "-- new stdlib 1.0.0\n",
            "scripts/my_mod.luau": "-- bundle should not overwrite user script\n",
            "docs/compat-layer.md": "# Compat\n",
            "licenses/VISE.txt": "MIT\n",
        },
        manifest_override={
            "schema": "vise.bundle_manifest.v1",
            "version": "1.0.0",
            "abi": "1.1",
            "target_build": "1.0.2.1",
            "platform": "windows-x64",
            "compat_libraries": ["ViceHook.dll"],
            "bundled_plugins": ["plugins/vise-menu.asi", "plugins/vise-luau.asi"],
            "preserved_user_files": ["vise.ini", "plugins/vise-menu-settings.json", "plugins/vise-mnk.ini"],
        },
    )

    # Running-process guard refuses update while runner is active.
    blocked = perform_update(
        plan,
        work_dir=tmp_path / "work",
        fetch_bytes=lambda _rel: archive,
        running_processes_fn=lambda _dir: ["darner.exe"],
    )
    assert blocked.ok is False
    assert blocked.error is not None and "darner.exe" in blocked.error
    assert (runner / "xinput1_4.dll").read_bytes() == b"MZ orig-xinput"

    # Fresh install seeds vise.ini + ViceHook.ini, backs up original xinput1_4.dll,
    # and updates ViceHook.dll, locales, and scripts/lib/** while preserving user scripts.
    result = perform_update(
        plan,
        work_dir=tmp_path / "work",
        fetch_bytes=lambda _rel: archive,
        running_processes_fn=lambda _dir: [],
    )
    assert result.ok is True, result.error
    assert (runner / PRE_VISE_PROXY_BACKUP_NAME).read_bytes() == b"MZ orig-xinput"
    assert (runner / "ViceHook.dll").read_bytes() == b"MZ new-vicehook"
    assert (runner / "ViceHook.ini").is_file()
    assert "reload_key=145" in (runner / "ViceHook.ini").read_text(encoding="utf-8")
    assert (runner / "vise.ini").read_text(encoding="utf-8") == "[vise]\ntick_hz = 60\n"
    assert (runner / "plugins" / "locales" / "zh-CN.json").is_file()
    assert (runner / "scripts" / "lib" / "game_ui.luau").read_text(encoding="utf-8") == "-- new stdlib 1.0.0\n"
    assert (runner / "scripts" / "my_mod.luau").read_text(encoding="utf-8") == "-- user script\n"

    # Uninstall refuses while running, then cleanly restores original xinput1_4.dll and keeps user files.
    un_blocked = uninstall_vise(runner, running_processes_fn=lambda _dir: ["darner.exe"])
    assert un_blocked.ok is False

    un = uninstall_vise(runner, running_processes_fn=lambda _dir: [])
    assert un.ok is True, un.error
    assert un.restored_proxy is True
    assert (runner / "xinput1_4.dll").read_bytes() == b"MZ orig-xinput"
    assert not (runner / "vise_core.dll").exists()
    assert not (runner / "ViceHook.dll").exists()
    assert (runner / "vise.ini").is_file()
    assert (runner / "plugins" / "my_third_party.asi").read_bytes() == b"custom"
    assert (runner / "scripts" / "my_mod.luau").is_file()


def test_perform_update_migrates_existing_mods_parks_conflicts_and_preserves_models(
    tmp_path: Path,
) -> None:
    runner = tmp_path / "vodka-with-existing"
    (runner / "mods" / "Kerosene").mkdir(parents=True)
    (runner / "mods" / "stream" / "peds").mkdir(parents=True)
    (runner / "mods" / "textures").mkdir(parents=True)
    (runner / "mods" / "BogdyMenu").mkdir(parents=True)
    (runner / "vodka.exe").write_bytes(b"MZ vodka")
    # Existing mods/*.asi + data folder, BogdyMenu conflict, plus existing 3D models & textures
    (runner / "mods" / "Kerosene.asi").write_bytes(b"MZ kerosene")
    (runner / "mods" / "Kerosene" / "settings.ini").write_text("menu_key=auto\n", encoding="utf-8")
    (runner / "mods" / "BogdyMenu.asi").write_bytes(b"MZ bogdy")
    (runner / "mods" / "ViceHook.dll").write_bytes(b"MZ external-vh")
    (runner / "mods" / "BogdyMenu" / "cfg.json").write_text("{}", encoding="utf-8")
    (runner / "mods" / ".victory-launcher-bogdy-menu.txt").write_text("enabled\n", encoding="utf-8")
    (runner / "mods" / "stream" / "peds" / "custom_lucia.zdr").write_bytes(b"RSC8MODEL")
    (runner / "mods" / "stream" / "custom_car.zft").write_bytes(b"RSC8VEH")
    (runner / "mods" / "textures" / "hq_asphalt.dgtex").write_bytes(b"DGTEXHQ")

    install = make_install(runner)
    release = make_release("1.0.0")
    plan = plan_update(install, inspect_install(runner), release)
    archive = build_bundle_zip(
        "1.0.0",
        files={
            "ViceHook.dll": b"MZ vise-vh",
            "vise.ini": "[vise]\ntick_hz = 60\n",
        },
        manifest_override={
            "schema": "vise.bundle_manifest.v1",
            "version": "1.0.0",
            "abi": "1.1",
            "target_build": "1.0.2.1",
            "platform": "windows-x64",
            "compat_libraries": ["ViceHook.dll"],
            "bundled_plugins": ["plugins/vise-menu.asi", "plugins/vise-luau.asi"],
            "preserved_user_files": ["vise.ini"],
        },
    )

    result = perform_update(
        plan,
        work_dir=tmp_path / "work",
        fetch_bytes=lambda _rel: archive,
        running_processes_fn=lambda _dir: [],
    )
    assert result.ok is True, result.error
    # Kerosene.asi + companion folder migrated cleanly to plugins/
    assert (runner / "plugins" / "Kerosene.asi").read_bytes() == b"MZ kerosene"
    assert (runner / "plugins" / "Kerosene" / "settings.ini").read_text(encoding="utf-8") == "menu_key=auto\n"
    assert not (runner / "mods" / "Kerosene.asi").exists()
    assert any("Kerosene.asi" in item for item in result.migrated_mods)
    # Conflicting Bogdy payload parked safely in mods_disabled_external/ (never deleted!)
    assert (runner / "mods_disabled_external" / "BogdyMenu.asi").read_bytes() == b"MZ bogdy"
    assert (runner / "mods_disabled_external" / "ViceHook.dll").read_bytes() == b"MZ external-vh"
    assert (runner / "mods_disabled_external" / "BogdyMenu" / "cfg.json").is_file()
    assert not (runner / "mods" / "BogdyMenu.asi").exists()
    assert not (runner / "mods" / "ViceHook.dll").exists()
    assert result.parked_conflicts
    # Existing 3D models & textures preserved byte-for-byte and inventoried
    assert (runner / "mods" / "stream" / "peds" / "custom_lucia.zdr").read_bytes() == b"RSC8MODEL"
    assert (runner / "mods" / "stream" / "custom_car.zft").read_bytes() == b"RSC8VEH"
    assert (runner / "mods" / "textures" / "hq_asphalt.dgtex").read_bytes() == b"DGTEXHQ"
    assert result.existing_summary["models"] == 2
    assert result.existing_summary["textures"] == 1
    assert result.existing_summary["user_plugins"] == 1


def test_perform_update_rolls_back_migrated_mods_on_write_failure(
    tmp_path: Path, monkeypatch
) -> None:
    runner = tmp_path / "rollback-mods"
    (runner / "mods").mkdir(parents=True)
    (runner / "vodka.exe").write_bytes(b"MZ")
    (runner / "mods" / "MyTrainer.asi").write_bytes(b"MZ trainer")
    (runner / "mods" / "ViceHook.dll").write_bytes(b"MZ ext-vh")

    install = make_install(runner)
    release = make_release("1.0.0")
    plan = plan_update(install, inspect_install(runner), release)
    archive = build_bundle_zip("1.0.0", files={"ViceHook.dll": b"MZ vise-vh"})

    real_replace = os.replace

    def boom(src, dst):
        if Path(dst).name.lower() == "vise_core.dll":
            raise OSError("simulated disk error")
        return real_replace(src, dst)

    monkeypatch.setattr(os, "replace", boom)
    res = perform_update(
        plan,
        work_dir=tmp_path / "work",
        fetch_bytes=lambda _rel: archive,
        running_processes_fn=lambda _dir: [],
    )
    assert res.ok is False
    # Migrated & parked mods restored cleanly to mods/
    assert (runner / "mods" / "MyTrainer.asi").read_bytes() == b"MZ trainer"
    assert (runner / "mods" / "ViceHook.dll").read_bytes() == b"MZ ext-vh"
    assert not (runner / "plugins" / "MyTrainer.asi").exists()


def test_perform_update_patches_existing_vicehook_ini_missing_reload_key(tmp_path: Path) -> None:
    runner = tmp_path / "vh-ini-patch"
    runner.mkdir()
    (runner / "vodka.exe").write_bytes(b"MZ")
    (runner / "ViceHook.dll").write_bytes(b"MZ vise-vh")
    (runner / "ViceHook.ini").write_bytes(b"[keys]\r\nconsole_key=192\r\n")

    install = make_install(runner)
    release = make_release("1.0.0")
    plan = plan_update(install, inspect_install(runner), release)
    archive = build_bundle_zip("1.0.0", files={"ViceHook.dll": b"MZ vise-vh"})
    res = perform_update(
        plan,
        work_dir=tmp_path / "work",
        fetch_bytes=lambda _rel: archive,
        running_processes_fn=lambda _dir: [],
    )
    assert res.ok is True, res.error
    vh_text = (runner / "ViceHook.ini").read_text(encoding="utf-8")
    assert "reload_key=145" in vh_text
    assert "console_key=192" in vh_text

    # Explicit custom reload_key is preserved verbatim on subsequent updates.
    custom = b"[keys]\r\nreload_key=120\r\n"
    (runner / "ViceHook.ini").write_bytes(custom)
    res2 = perform_update(
        plan,
        work_dir=tmp_path / "work2",
        fetch_bytes=lambda _rel: archive,
        running_processes_fn=lambda _dir: [],
    )
    assert res2.ok is True, res2.error
    assert (runner / "ViceHook.ini").read_bytes() == custom


def test_coroq_and_kelvaroq_refuse_xinput_proxy_updates(tmp_path: Path) -> None:
    from vise_manager.updater import uninstall_vise

    coroq_dir = tmp_path / "Program Files" / "Coroq"
    coroq_dir.mkdir(parents=True)
    (coroq_dir / "Coroq.exe").write_bytes(b"MZ coroq")
    (coroq_dir / "coroq-cli.exe").write_bytes(b"MZ coroq-cli")
    (coroq_dir / "coroq_simd.dll").write_bytes(b"MZ simd")
    coroq_before = snapshot_tree(coroq_dir)

    coroq_install = RunnerInstall(
        id="coroq-test",
        launcher="Coroq",
        label="Coroq",
        runner_dir=coroq_dir,
        detected_by="custom",
        source_path=coroq_dir,
        is_custom=True,
    )
    release = make_release("1.0.0")
    plan = plan_update(coroq_install, inspect_install(coroq_dir), release)
    assert plan.needs_update is False
    assert "Coroq" in plan.reason
    assert "coroq_on_title_mapped" in plan.reason
    assert "xinput1_4.dll" in plan.reason

    fetched = {"called": False}

    def should_not_fetch(_rel: ReleaseInfo) -> bytes:
        fetched["called"] = True
        return build_bundle_zip("1.0.0")

    res = perform_update(
        plan,
        work_dir=tmp_path / "work-coroq",
        fetch_bytes=should_not_fetch,
        running_processes_fn=lambda _dir: [],
    )
    assert res.ok is False
    assert res.updated is False
    assert fetched["called"] is False
    assert res.error is not None
    assert "Coroq" in res.error
    assert "coroq_on_title_mapped" in res.error
    assert "vise_kelvaroq_hook.dll" in res.error
    assert not (coroq_dir / "xinput1_4.dll").exists()
    assert snapshot_tree(coroq_dir) == coroq_before

    # %LOCALAPPDATA%\Coroq user-data directory is also refused.
    local_coroq = tmp_path / "Local" / "Coroq"
    (local_coroq / "mods").mkdir(parents=True)
    local_before = snapshot_tree(local_coroq)
    local_plan = plan_update(make_install(local_coroq), None, release)
    assert local_plan.needs_update is False
    assert "Coroq" in local_plan.reason
    local_res = perform_update(
        local_plan,
        work_dir=tmp_path / "work-local",
        fetch_bytes=should_not_fetch,
        running_processes_fn=lambda _dir: [],
    )
    assert local_res.ok is False
    assert fetched["called"] is False
    assert snapshot_tree(local_coroq) == local_before

    # Extracted vise_kelvaroq_hook.dll bundle directory is also protected on update & uninstall.
    hook_dir = tmp_path / "vise-kelvaroq"
    hook_dir.mkdir()
    (hook_dir / "vise_kelvaroq_hook.dll").write_bytes(b"MZ hook")
    (hook_dir / "vise_core.dll").write_bytes(b"MZ core")
    hook_before = snapshot_tree(hook_dir)
    hook_plan = plan_update(make_install(hook_dir), None, release)
    assert hook_plan.needs_update is False
    assert "vise_kelvaroq_hook.dll" in hook_plan.reason
    hook_res = perform_update(
        hook_plan,
        work_dir=tmp_path / "work-hook",
        fetch_bytes=should_not_fetch,
        running_processes_fn=lambda _dir: [],
    )
    assert hook_res.ok is False
    assert fetched["called"] is False
    assert snapshot_tree(hook_dir) == hook_before

    un = uninstall_vise(hook_dir, running_processes_fn=lambda _dir: [])
    assert un.ok is False
    assert un.error is not None and "vise_kelvaroq_hook.dll" in un.error
    assert snapshot_tree(hook_dir) == hook_before
