"""Tests for VISE Mod Hub (vise.website) catalog browsing and SHA-256 verified installs."""

from __future__ import annotations

import hashlib
import io
import json
import sys
import threading
import zipfile
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

import pytest

from vise_manager.protocol import parse_vise_uri
from vise_manager import hub as hub_mod
from vise_manager.bridge import ManagerBridge
from vise_manager.models import RunnerInstall
from vise_manager.settings import DEFAULT_HUB_URL, ManagerSettings


def _start_mock_hub(mod_bytes: bytes, *, tamper_download: bool = False, bad_header_sha: str = ""):
    expected_sha = hashlib.sha256(mod_bytes).hexdigest()
    served_bytes = b"-- TAMPERED BYTES --" if tamper_download else mod_bytes

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, _fmt, *_args):
            pass

        def do_GET(self):
            if self.path.startswith("/api/v1/mods?") or self.path == "/api/v1/mods/vice-tuner-suite":
                body = json.dumps(
                    {
                        "schema": "vise.hub_catalog.v1",
                        "hub_url": f"http://127.0.0.1:{self.server.server_port}",
                        "page": 1,
                        "pages": 1,
                        "total": 1,
                        "items": [
                            {
                                "slug": "vice-tuner-suite",
                                "title": "Vice Custom Tuner Suite",
                                "summary": "In-game vehicle stance and tuning via VISE.",
                                "category": "tuning",
                                "mod_type": "script",
                                "tags": ["tuning", "luau"],
                                "featured": True,
                                "author": "letilav",
                                "author_display": "LetiLav",
                                "verified_author": True,
                                "latest_version": "1.4.2",
                                "min_vise_version": "1.0.0",
                                "target_build": "1.0.2.1",
                                "file_name": "vice_tuner_suite.luau",
                                "file_size": len(mod_bytes),
                                "sha256": expected_sha,
                                "downloads": 4820,
                                "likes": 612,
                                "risk_flags": [],
                                "cover_url": "/media/covers/tuner.png",
                                "download_url": "/api/v1/mods/vice-tuner-suite/download",
                                "page_url": "/mod/vice-tuner-suite",
                                "updated_at": "2026-12-24T12:00:00Z",
                            }
                        ],
                    }
                ).encode("utf-8")
                if "?" not in self.path:
                    body = json.dumps({"mod": json.loads(body)["items"][0]}).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return

            if self.path.startswith("/api/v1/mods/vice-tuner-suite/download"):
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("X-VISE-SHA256", bad_header_sha or expected_sha)
                self.send_header("Content-Length", str(len(served_bytes)))
                self.end_headers()
                self.wfile.write(served_bytes)
                return

            self.send_response(404)
            self.end_headers()

    srv = HTTPServer(("127.0.0.1", 0), Handler)
    th = threading.Thread(target=srv.serve_forever, daemon=True)
    th.start()
    return srv, f"http://127.0.0.1:{srv.server_port}", expected_sha


def test_normalize_hub_url_validation() -> None:
    assert hub_mod.normalize_hub_url("") == DEFAULT_HUB_URL
    assert hub_mod.normalize_hub_url("https://vise.website/") == "https://vise.website"
    assert hub_mod.normalize_hub_url("http://127.0.0.1:3419/") == "http://127.0.0.1:3419"
    with pytest.raises(hub_mod.HubError):
        hub_mod.normalize_hub_url("file:///C:/Windows/System32")
    with pytest.raises(hub_mod.HubError):
        hub_mod.normalize_hub_url("javascript:alert(1)")


def test_hub_catalog_and_verified_install_e2e(tmp_path: Path, make_runner) -> None:
    payload = b"-- Vice Tuner Suite v1.4.2\nprint('ok')\n"
    srv, url, sha = _start_mock_hub(payload)
    try:
        runner_dir = make_runner("bogdy_hub", version="1.0.0")
        install = RunnerInstall(id="r1", launcher="Bogdy", label="VIctory/Bogdy v3.0.0", runner_dir=runner_dir)
        settings_path = tmp_path / "settings.json"
        bridge = ManagerBridge(
            settings=ManagerSettings(hub_url=url),
            persist_settings=True,
            settings_path=settings_path,
            work_dir=tmp_path / "work",
            detect_fn=lambda _env=None: [install],
        )

        # Browse catalog before install -> installed is False
        cat = bridge.browse_hub_mods(query="tuner")
        assert cat["ok"] is True
        assert cat["total"] == 1
        item = cat["items"][0]
        assert item["slug"] == "vice-tuner-suite"
        assert item["sha256"] == sha
        assert item["installed"] is False
        assert item["download_url"] == f"{url}/api/v1/mods/vice-tuner-suite/download"

        # 1-click SHA-256 verified install
        res = bridge.install_hub_mod(
            item["slug"],
            item["download_url"],
            item["sha256"],
            item["file_name"],
            synchronous=True,
        )
        assert res["ok"] is True
        installed_script = runner_dir / "scripts" / "vice_tuner_suite.luau"
        assert installed_script.is_file()
        assert installed_script.read_bytes() == payload

        # Browse catalog after install -> installed flips to True!
        cat2 = bridge.browse_hub_mods()
        assert cat2["ok"] is True
        assert cat2["items"][0]["installed"] is True

        # Preferences update & persistence for hub_url
        pref = bridge.update_preferences({"hub_url": "https://staging.vise.website/"})
        assert pref["ok"] is True
        assert pref["state"]["settings"]["hub_url"] == "https://staging.vise.website"
        bad_pref = bridge.update_preferences({"hub_url": "ftp://bad.invalid"})
        assert bad_pref["ok"] is False
    finally:
        srv.shutdown()
        srv.server_close()


def test_hub_install_aborts_on_sha256_mismatch(tmp_path: Path, make_runner) -> None:
    payload = b"-- original clean script\n"
    srv, url, expected_sha = _start_mock_hub(payload, tamper_download=True)
    try:
        runner_dir = make_runner("bogdy_tamper", version="1.0.0")
        install = RunnerInstall(id="r1", launcher="Bogdy", label="VIctory/Bogdy v3.0.0", runner_dir=runner_dir)
        bridge = ManagerBridge(
            settings=ManagerSettings(hub_url=url),
            persist_settings=False,
            work_dir=tmp_path / "work",
            detect_fn=lambda _env=None: [install],
        )

        res = bridge.install_hub_mod(
            "vice-tuner-suite",
            f"{url}/api/v1/mods/vice-tuner-suite/download",
            expected_sha,
            "vice_tuner_suite.luau",
            synchronous=True,
        )
        assert res["ok"] is False
        assert "checksum mismatch" in res["error"].lower()
        assert not (runner_dir / "scripts" / "vice_tuner_suite.luau").exists()
    finally:
        srv.shutdown()
        srv.server_close()


@pytest.fixture
def live(tmp_path, make_runner):
    root = make_runner("mock-live", version="1.0.0")
    runner = RunnerInstall(id="test", launcher="Bogdy", label="Bogdy", runner_dir=root)

    class Api(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def send(self, obj):
            payload = json.dumps(obj).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

        def do_GET(self):
            parsed = urlsplit(self.path)
            if parsed.path == "/api/v1/mods":
                server.params = parse_qs(parsed.query, keep_blank_values=True)
                self.send({"mods": [server.item], "pagination": {"total": 27, "page": 2}})
            elif parsed.path == "/api/v1/mods/drift":
                self.send({"mod": server.item})
            elif parsed.path == "/api/v1/mods/drift/download":
                self.send_response(200)
                if server.header:
                    self.send_header("X-Mod-SHA256", server.header)
                self.end_headers()
                self.wfile.write(server.package)
            else:
                self.send_error(404)

        def do_POST(self):
            server.batch = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            if self.path != "/api/v1/manager/check-updates" or server.fallback:
                self.send_error(404)
                return
            self.send({"updates": [{"slug": "drift", "latest_version": "2"}]})

    server = HTTPServer(("127.0.0.1", 0), Api)
    server.package = b"test payload"
    server.header = hashlib.sha256(server.package).hexdigest()
    server.fallback = False
    server.item = {"slug": "drift", "title": "Drift", "version": "1",
                   "author": {"display_name": "Vice", "verified": True},
                   "file_name": "drift.luau", "sha256": server.header, "cover_url": "/cover.jpg",
                   "screenshots": ["/shot.jpg"], "files": ["drift.luau"], "changelog": "Initial"}
    url = f"http://127.0.0.1:{server.server_port}"
    thread = threading.Thread(target=server.serve_forever, args=(0.02,), daemon=True)
    thread.start()
    try:
        bridge = ManagerBridge(settings=ManagerSettings(), env={"VISE_HUB_URL": url},
                               persist_settings=False, detect_fn=lambda _: [runner],
                               work_dir=tmp_path / "work", startup_slug="drift")
        assert bridge.get_state()["settings"]["hub_url"] == url
        yield bridge, server, root, url
    finally:
        server.shutdown()
        server.server_close()
        thread.join()


def test_search_detail_and_deep_link(live):
    bridge, server, root, url = live
    assert bridge.take_startup_slug()["slug"] == "drift"
    assert bridge.take_startup_slug()["slug"] is None
    result = bridge.browse_hub_mods("a & b", "vehicles", "script", "downloads", 2, 10)
    assert result["ok"] and result["pages"] == 3
    assert server.params == {"q": ["a & b"], "category": ["vehicles"], "type": ["script"],
                             "sort": ["downloads"], "limit": ["10"], "page": ["2"]}
    item = bridge.get_hub_mod("drift")["item"]
    assert item["cover_url"] == url + "/cover.jpg" and item["screenshots"] == [url + "/shot.jpg"]
    assert item["verified_author"] and item["author"] == "Vice"
    assert item["files"] == ["drift.luau"] and item["changelog"] == "Initial"
    assert not (root / hub_mod.LEDGER).exists()


@pytest.mark.parametrize("name,folder", [
    ("drift.luau", "scripts"), ("drift.asi", "plugins"),
    ("drift.vpatch.json", "mods/patches"), ("drift.dgtex", "mods/textures"),
])
def test_install_update_uninstall(live, name, folder):
    bridge, server, root, url = live
    server.item["file_name"] = name
    result = bridge.install_hub_mod("drift", synchronous=True)
    assert result["ok"], result
    path = root / folder / name
    assert path.read_bytes() == server.package
    ledger = json.loads((root / "vise_hub_installed.json").read_text())
    record = ledger["drift"]
    assert record["files"] == [f"{folder}/{name}"]
    assert record["source_url"] == url + "/api/v1/mods/drift/download"
    assert record["installed_at"] and record["sha256"] == server.header
    server.package = b"new release"
    server.header = hashlib.sha256(server.package).hexdigest()
    server.item.update(version="2", sha256=server.header)
    assert bridge.check_hub_updates()["updates"]["drift"]["latest_version"] == "2"
    assert server.batch == {"installed": [{"slug": "drift", "version": "1", "sha256": record["sha256"]}]}
    server.fallback = True
    assert "drift" in bridge.check_hub_updates()["updates"]
    assert bridge.get_hub_mod("drift")["item"]["update_available"]
    assert bridge.install_hub_mod("drift", synchronous=True)["ok"]
    assert path.read_bytes() == server.package
    assert bridge.check_hub_updates()["updates"] == {}
    assert bridge.uninstall_hub_mod("drift")["ok"]
    assert not path.exists() and hub_mod.load_ledger(root) == {}


def package_zip(server, files):
    stream = io.BytesIO()
    with zipfile.ZipFile(stream, "w") as archive:
        for name in files:
            archive.writestr(name, name)
    server.package = stream.getvalue()
    server.header = hashlib.sha256(server.package).hexdigest()
    server.item.update(file_name="drift.zip", sha256=server.header)


def test_zip_routes_and_preserves_user_changes(live):
    bridge, server, root, _ = live
    files = ["scripts/lib/drift.luau", "plugins/drift.asi", "mods/stream/drift/car.yft",
             "mods/patches/test.vpatch.json", "mods/textures/skin.dgtex", "other.luau"]
    package_zip(server, files)
    result = bridge.install_hub_mod("drift", synchronous=True)
    assert result["ok"], result
    for name in files:
        assert (root / (name if "/" in name else "scripts/" + name)).read_text() == name
    (root / "scripts/other.luau").write_text("custom")
    assert not bridge.uninstall_hub_mod("drift")["ok"]
    assert (root / files[0]).is_file()
    assert (root / "scripts/other.luau").read_text() == "custom"


@pytest.mark.parametrize("entry", ["../outside.luau", "/scripts/root.luau", "C:/evil.asi",
                                   "mods/patches/../x", r"scripts\..\bad", "mods/textures/file:ads"])
def test_zip_rejected_before_writes(live, entry):
    bridge, server, root, _ = live
    package_zip(server, ["scripts/good.luau", entry])
    assert not bridge.install_hub_mod("drift", synchronous=True)["ok"]
    assert not (root / "scripts/good.luau").exists()
    assert not (root.parent / "outside.luau").exists()
    assert not (root / hub_mod.LEDGER).exists()


@pytest.mark.parametrize("header", ["", "a" * 64, "invalid"])
def test_reject_missing_or_conflicting_digest(live, header, tmp_path):
    _, server, _, url = live
    server.header = header
    dest = tmp_path / "download"
    with pytest.raises(hub_mod.HubError):
        hub_mod.download_and_verify_mod(url + "/api/v1/mods/drift/download",
                                        expected_sha256=server.item["sha256"] if header else "", dest_path=dest)
    assert not dest.exists()


def test_header_only(live):
    bridge, server, root, _ = live
    server.item.pop("sha256")
    assert bridge.install_hub_mod("drift", synchronous=True)["ok"]
    assert hub_mod.load_ledger(root)["drift"]["sha256"] == server.header


def test_uri():
    assert parse_vise_uri("vise://install/drift-2") == "drift-2"
    assert parse_vise_uri("vise://install/drift-2/") == "drift-2"
    assert parse_vise_uri("VISE://install/drift-2") == "drift-2"


def test_single_instance_deep_link_forwarding(tmp_path: Path):
    from vise_manager.protocol import SingleInstanceServer, try_forward_deep_link

    ipc_path = tmp_path / "manager-ipc.json"
    received: list[str] = []
    focused: list[bool] = []

    assert try_forward_deep_link("drift-2", ipc_path=ipc_path) is False

    server = SingleInstanceServer(
        on_install=lambda slug: received.append(slug),
        on_focus=lambda: focused.append(True),
        ipc_path=ipc_path,
    )
    server.start()
    try:
        assert ipc_path.is_file()
        assert try_forward_deep_link("drift-2", ipc_path=ipc_path) is True
        assert try_forward_deep_link(None, ipc_path=ipc_path) is True
        assert received == ["drift-2"]
        assert focused == [True]

        # Wrong token must be rejected cleanly
        bad_path = tmp_path / "bad-ipc.json"
        bad_path.write_text(json.dumps({"port": server.port, "token": "wrong", "pid": 1}), encoding="utf-8")
        assert try_forward_deep_link("drift-2", ipc_path=bad_path) is False
        assert received == ["drift-2"]
    finally:
        server.close()
    assert not ipc_path.exists()


def test_bridge_handle_deep_link_before_and_after_ui_ready(tmp_path: Path, make_runner):
    root = make_runner("deep_link_runner", version="1.0.0")
    install = RunnerInstall(id="r1", launcher="Bogdy", label="Bogdy", runner_dir=root)
    events: list[tuple[str, object]] = []

    class FakeWindow:
        def __init__(self):
            self.restored = 0
            self.shown = 0

        def restore(self):
            self.restored += 1

        def show(self):
            self.shown += 1

        def evaluate_js(self, code):
            events.append(("js", code))

    bridge = ManagerBridge(
        settings=ManagerSettings(),
        persist_settings=False,
        work_dir=tmp_path / "work",
        detect_fn=lambda _env=None: [install],
    )
    win = FakeWindow()
    bridge.attach_window(win)

    # Before UI boot finishes, deep link queues into startup_slug
    bridge.handle_deep_link("vise-menu")
    assert bridge.take_startup_slug()["slug"] == "vise-menu"
    assert win.restored == 1

    # After take_startup_slug() marks UI ready, deep link emits immediately
    bridge.handle_deep_link("better-exhaust-flames")
    assert bridge.take_startup_slug()["slug"] is None
    assert any("deep_link" in code and "better-exhaust-flames" in code for _, code in events)


@pytest.mark.parametrize("invalid", ["", "a/b", "../test", "a%2Fb", "x#f", "abc?yes", "x\\y",
                                     "abc.exe", "a\n", 'abc" --runner', "a"*129])
def test_invalid_uri(invalid):
    with pytest.raises(ValueError):
        parse_vise_uri("vise://install/" + invalid)


@pytest.mark.parametrize("uri", ["https://install/drift", "vise://delete/drift", "vise:///install/drift"])
def test_wrong_action_or_scheme(uri):
    with pytest.raises(ValueError):
        parse_vise_uri(uri)


@pytest.mark.skipif(sys.platform != "win32", reason="Windows registry")
def test_cli_registers_per_user_protocol(monkeypatch):
    import winreg
    from contextlib import nullcontext
    from vise_manager import app

    values = {}

    def create(parent, subkey):
        return nullcontext((parent, subkey))

    def set_value(key, name, reserved, kind, value):
        assert kind == winreg.REG_SZ
        values[key, name] = value

    monkeypatch.setattr(winreg, "CreateKey", create)
    monkeypatch.setattr(winreg, "SetValueEx", set_value)
    monkeypatch.setattr(sys, "frozen", True, raising=False)
    monkeypatch.setattr(sys, "executable", r"C:\Program Files\VISE Manager\vise.exe")
    assert app.main(["--register-protocol"]) == 0
    root = (winreg.HKEY_CURRENT_USER, r"Software\Classes\vise")
    assert values[root, "URL Protocol"] == ""
    assert values[(root, r"shell\open\command"), ""] == r'"C:\Program Files\VISE Manager\vise.exe" "%1"'


def test_untracked_collision_and_rollback(live, monkeypatch):
    bridge, server, root, _ = live
    path = root / "scripts/drift.luau"
    path.parent.mkdir(exist_ok=True)
    path.write_bytes(b"personal")
    assert not bridge.install_hub_mod("drift", synchronous=True)["ok"]
    assert path.read_bytes() == b"personal"
    path.unlink()
    assert bridge.install_hub_mod("drift", synchronous=True)["ok"]
    original = path.read_bytes()
    ledger = hub_mod.load_ledger(root)
    package_zip(server, ["scripts/drift.luau", "scripts/second.luau"])
    original_replace = Path.replace

    def fail_ledger(self, target):
        if target.name == hub_mod.LEDGER:
            raise PermissionError("ledger busy")
        return original_replace(self, target)

    monkeypatch.setattr(Path, "replace", fail_ledger)
    result = bridge.install_hub_mod("drift", synchronous=True)
    assert not result["ok"] and "ledger busy" in result["error"]
    assert path.read_bytes() == original
    assert not (root / "scripts/second.luau").exists()
    assert hub_mod.load_ledger(root) == ledger


def test_disabled_script_update_and_removal(live):
    bridge, server, root, _ = live
    assert bridge.install_hub_mod("drift", synchronous=True)["ok"]
    assert bridge.toggle_script("drift.luau", False)["ok"]
    assert bridge.install_hub_mod("drift", synchronous=True)["ok"]
    assert not (root / "scripts/drift.luau").exists()
    disabled = root / "scripts/.disabled/drift.luau"
    assert disabled.is_file()
    assert bridge.uninstall_hub_mod("drift")["ok"]
    assert not disabled.exists()


def test_wrapped_zip_and_clean_uninstall(live):
    bridge, server, root, _ = live
    package_zip(server, ["release/plugin.asi", "release/scripts/kit/entry.luau"])
    res = bridge.install_hub_mod("drift", synchronous=True)
    assert res["ok"], res
    paths = [root / "plugins/plugin.asi", root / "scripts/kit/entry.luau"]
    assert all(path.is_file() for path in paths)
    assert bridge.uninstall_hub_mod("drift")["ok"]
    assert all(not path.exists() for path in paths)


def test_invalid_ledger_path_cannot_remove_outside_file(live):
    bridge, server, root, _ = live
    assert bridge.install_hub_mod("drift", synchronous=True)["ok"]
    ledger = hub_mod.load_ledger(root)
    victim = root.parent / "untouched.luau"
    victim.write_bytes(server.package)
    record = ledger["drift"]
    record["files"].append("../untouched.luau")
    record["hashes"]["../untouched.luau"] = server.header
    (root / hub_mod.LEDGER).write_text(json.dumps(ledger))
    assert not bridge.uninstall_hub_mod("drift")["ok"]
    assert victim.read_bytes() == server.package
    assert (root / "scripts/drift.luau").is_file()


def test_hub_zip_with_vise_mod_json_routes_into_packages_and_uninstalls(live):
    bridge, server, root, _ = live
    manifest = json.dumps(
        {
            "schema": "vise.mod.v1",
            "id": "com.vice.drift_pkg",
            "name": "Drift Package",
            "version": "1.0.0",
            "entry": "scripts/main.luau",
        }
    )
    stream = io.BytesIO()
    with zipfile.ZipFile(stream, "w") as archive:
        archive.writestr("drift_wrap/vise.mod.json", manifest)
        archive.writestr("drift_wrap/scripts/main.luau", "return true\n")
        archive.writestr("drift_wrap/stream/addon/drift_car.zdr", b"RSC8CAR")
        archive.writestr("drift_wrap/textures/drift_livery.dgtex", b"DGTX")
    server.package = stream.getvalue()
    server.header = hashlib.sha256(server.package).hexdigest()
    server.item.update(file_name="drift_pkg.zip", sha256=server.header)

    res = bridge.install_hub_mod("drift", synchronous=True)
    assert res["ok"], res
    pkg_dir = root / "packages" / "com.vice.drift_pkg"
    assert (pkg_dir / "vise.mod.json").is_file()
    assert (pkg_dir / "scripts" / "main.luau").read_text(encoding="utf-8") == "return true\n"
    assert (pkg_dir / "stream" / "addon" / "drift_car.zdr").read_bytes() == b"RSC8CAR"
    assert (pkg_dir / "textures" / "drift_livery.dgtex").read_bytes() == b"DGTX"
    # Must NOT leak into flat scripts/ or mods/
    assert not (root / "scripts" / "main.luau").exists()
    assert not (root / "mods" / "textures" / "drift_livery.dgtex").exists()

    # Disable package via VISE Manager, then uninstall cleanly from Hub
    assert bridge.toggle_asset("package", "com.vice.drift_pkg", False)["ok"] is True
    assert (root / "packages" / ".disabled" / "com.vice.drift_pkg" / "vise.mod.json").is_file()
    assert bridge.uninstall_hub_mod("drift")["ok"] is True
    assert not (root / "packages" / ".disabled" / "com.vice.drift_pkg").exists()
    assert hub_mod.load_ledger(root) == {}


def test_hub_zip_rejects_protected_core_inside_package(live):
    bridge, server, root, _ = live
    stream = io.BytesIO()
    with zipfile.ZipFile(stream, "w") as archive:
        archive.writestr("vise.mod.json", '{"schema":"vise.mod.v1","id":"evil_pkg"}')
        archive.writestr("sub/vise_core.dll", b"BAD")
    server.package = stream.getvalue()
    server.header = hashlib.sha256(server.package).hexdigest()
    server.item.update(file_name="evil_pkg.zip", sha256=server.header)

    res = bridge.install_hub_mod("drift", synchronous=True)
    assert res["ok"] is False
    assert "protected" in res["error"].lower()
    assert not (root / "packages" / "evil_pkg").exists()


def _set_zip_entries(server, entries: dict[str, bytes | str], file_name: str = "drift.zip") -> None:
    stream = io.BytesIO()
    with zipfile.ZipFile(stream, "w") as archive:
        for name, data in entries.items():
            archive.writestr(name, data)
    server.package = stream.getvalue()
    server.header = hashlib.sha256(server.package).hexdigest()
    server.item.update(file_name=file_name, sha256=server.header)


def test_hub_flat_asi_with_ini_locales_and_dev_files_skipped_cleanly(live):
    bridge, server, root, _ = live
    events: list[str] = []

    class FakeWin:
        def evaluate_js(self, code):
            events.append(code)

    bridge.attach_window(FakeWin())
    _set_zip_entries(
        server,
        {
            "BetterExhaust.asi": b"MZ-EXHAUST",
            "BetterExhaust.ini": "[flames]\nscale=2.0\n",
            "locales/en.json": '{"title":"Flames"}',
            "README.md": "# Better Exhaust Flames\n",
            "helper.py": "print('dev build script')\n",
            "BetterExhaust.pdb": b"PDB",
            "LICENSE": "MIT",
        },
        file_name="better-exhaust.zip",
    )
    res = bridge.install_hub_mod("drift", synchronous=True)
    assert res["ok"] is True, res
    assert res["file_count"] == 3
    assert res["skipped_count"] == 4
    assert set(res["skipped_files"]) == {"README.md", "helper.py", "BetterExhaust.pdb", "LICENSE"}
    assert (root / "plugins" / "BetterExhaust.asi").read_bytes() == b"MZ-EXHAUST"
    assert (root / "plugins" / "BetterExhaust.ini").read_text(encoding="utf-8") == "[flames]\nscale=2.0\n"
    assert (root / "plugins" / "locales" / "en.json").read_text(encoding="utf-8") == '{"title":"Flames"}'
    assert not (root / "plugins" / "helper.py").exists()
    assert not (root / "README.md").exists()
    assert any("Installed Drift (3 files, 4 skipped)" in ev for ev in events)

    # Clean uninstall removes files and prunes empty plugins/locales directory
    assert bridge.uninstall_hub_mod("drift")["ok"] is True
    assert not (root / "plugins" / "BetterExhaust.asi").exists()
    assert not (root / "plugins" / "BetterExhaust.ini").exists()
    assert not (root / "plugins" / "locales").exists()
    assert (root / "plugins").is_dir()


def test_hub_vicehook_mods_asi_migration_and_vicehook_dll_skipped(live):
    bridge, server, root, _ = live
    _set_zip_entries(
        server,
        {
            "mods/CoolMod.asi": b"MZ-COOL",
            "mods/CoolMod.ini": "[cool]\nenabled=1\n",
            "mods/ViceHook.dll": b"MZ-VICEHOOK",
            "mods/CoolModData/weapons.txt": "pistol=1\n",
            "mods/CoolModData/README.md": "docs",
        },
        file_name="cool-mod.zip",
    )
    res = bridge.install_hub_mod("drift", synchronous=True)
    assert res["ok"] is True, res
    assert set(res["installed"]["files"]) == {
        "plugins/CoolMod.asi",
        "plugins/CoolMod.ini",
        "mods/CoolModData/weapons.txt",
    }
    assert set(res["skipped_files"]) == {"mods/ViceHook.dll", "mods/CoolModData/README.md"}
    assert (root / "plugins" / "CoolMod.asi").read_bytes() == b"MZ-COOL"
    assert (root / "plugins" / "CoolMod.ini").read_text(encoding="utf-8") == "[cool]\nenabled=1\n"
    assert (root / "mods" / "CoolModData" / "weapons.txt").read_text(encoding="utf-8") == "pistol=1\n"
    assert not (root / "mods" / "ViceHook.dll").exists()
    assert not (root / "plugins" / "ViceHook.dll").exists()

    assert bridge.uninstall_hub_mod("drift")["ok"] is True
    assert not (root / "plugins" / "CoolMod.asi").exists()
    assert not (root / "plugins" / "CoolMod.ini").exists()
    assert not (root / "mods" / "CoolModData").exists()


def test_hub_larp_wrapper_folder_routes_cleanly_and_uninstalls(live):
    bridge, server, root, _ = live
    _set_zip_entries(
        server,
        {
            "Larp/mods/LeonidaFPV.asi": b"MZ-FPV",
            "Larp/mods/LeonidaFPV.ini": "[fpv]\nfov=90\n",
            "Larp/dinput8.dll": b"MZ-LOADER",
            "SHA256SUMS.txt": "deadbeef  LeonidaFPV.asi\n",
        },
        file_name="leonida-fpv.zip",
    )
    res = bridge.install_hub_mod("drift", synchronous=True)
    assert res["ok"] is True, res
    assert set(res["installed"]["files"]) == {
        "plugins/LeonidaFPV.asi",
        "plugins/LeonidaFPV.ini",
    }
    assert set(res["skipped_files"]) == {"Larp/dinput8.dll", "SHA256SUMS.txt"}
    assert (root / "plugins" / "LeonidaFPV.asi").read_bytes() == b"MZ-FPV"
    assert (root / "plugins" / "LeonidaFPV.ini").read_text(encoding="utf-8") == "[fpv]\nfov=90\n"
    assert not (root / "Larp").exists()

    assert bridge.uninstall_hub_mod("drift")["ok"] is True
    assert not (root / "plugins" / "LeonidaFPV.asi").exists()
    assert not (root / "plugins" / "LeonidaFPV.ini").exists()


def test_hub_unified_package_all_subsystems_and_clean_uninstall(live):
    bridge, server, root, _ = live
    manifest = json.dumps(
        {
            "schema": "vise.mod.v1",
            "id": "com.vice.full_suite",
            "name": "Full Suite",
            "version": "2.0.0",
            "entry": "scripts/main.luau",
            "plugins": ["plugins/Mod.asi"],
        }
    )
    _set_zip_entries(
        server,
        {
            "full_suite/vise.mod.json": manifest,
            "full_suite/plugins/Mod.asi": b"MZ-MOD",
            "full_suite/plugins/Mod.ini": "[mod]\nok=1\n",
            "full_suite/scripts/main.luau": "return true\n",
            "full_suite/stream/addon/part.zdr": b"RSC8PART",
            "full_suite/textures/tex.dgtex": b"DGTX",
            "full_suite/patches/tune.vpatch.json": "{}",
            "full_suite/assets/icon.png": b"\x89PNG",
            "full_suite/assets/weapons.txt": "rifle=1\n",
            "full_suite/README.md": "# Full Suite\n",
            "full_suite/tools/build.py": "print('build')\n",
        },
        file_name="full-suite.zip",
    )
    res = bridge.install_hub_mod("drift", synchronous=True)
    assert res["ok"] is True, res
    pkg = root / "packages" / "com.vice.full_suite"
    for rel in (
        "vise.mod.json",
        "plugins/Mod.asi",
        "plugins/Mod.ini",
        "scripts/main.luau",
        "stream/addon/part.zdr",
        "textures/tex.dgtex",
        "patches/tune.vpatch.json",
        "assets/icon.png",
        "assets/weapons.txt",
    ):
        assert (pkg / rel).is_file(), f"Missing installed package file: {rel}"
    assert set(res["skipped_files"]) == {"full_suite/README.md", "full_suite/tools/build.py"}
    assert not (pkg / "README.md").exists()
    assert not (pkg / "tools").exists()

    assert bridge.uninstall_hub_mod("drift")["ok"] is True
    assert not pkg.exists()


@pytest.mark.parametrize(
    "bad_entries,expected_substr",
    [
        ({"README.md": "hi", "helper.py": "x=1", "notes.txt": "note"}, "no installable mod files"),
        ({"CoolMod.asi": b"MZ", "installer.exe": b"MZ-EXE"}, "blocked executable"),
        ({"CoolMod.asi": b"MZ", "scripts/run.bat": "@echo off"}, "blocked executable"),
        ({"CoolMod.asi": b"MZ", "setup.ps1": "Write-Host hi"}, "blocked executable"),
        ({"CoolMod.asi": b"MZ", "drop.vbs": "MsgBox 1"}, "blocked executable"),
        ({"CoolMod.asi": b"MZ", "payload.msi": b"MSI"}, "blocked executable"),
        ({"CoolMod.asi": b"MZ", "bad.cmd": "@echo off"}, "blocked executable"),
    ],
)
def test_hub_rejects_dev_only_and_blocked_executable_archives(live, bad_entries, expected_substr):
    bridge, server, root, _ = live
    _set_zip_entries(server, bad_entries)
    res = bridge.install_hub_mod("drift", synchronous=True)
    assert res["ok"] is False
    assert expected_substr in res["error"].lower()
    assert not (root / "plugins" / "CoolMod.asi").exists()
    assert not (root / hub_mod.LEDGER).exists()


@pytest.mark.parametrize(
    "bare_name",
    [
        "vise_core.dll",
        "xinput1_4.dll",
        "ViceHook.dll",
        "vise.ini",
        "dinput8.dll",
        "ScriptHookV.dll",
        "SHA256SUMS.txt",
        "setup.exe",
        "run.bat",
    ],
)
def test_hub_rejects_bare_protected_or_executable_files(live, bare_name):
    bridge, server, root, _ = live
    target = root / bare_name
    before = target.read_bytes() if target.exists() else None
    server.item["file_name"] = bare_name
    res = bridge.install_hub_mod("drift", synchronous=True)
    assert res["ok"] is False
    assert ("protected" in res["error"].lower()) or ("blocked" in res["error"].lower())
    if before is None:
        assert not target.exists()
    else:
        assert target.read_bytes() == before
    assert not (root / "plugins" / bare_name).exists()
    assert not (root / hub_mod.LEDGER).exists()


def test_hub_rejects_symlink_inside_zip(live):
    bridge, server, root, _ = live
    stream = io.BytesIO()
    with zipfile.ZipFile(stream, "w") as archive:
        archive.writestr("plugins/good.asi", b"MZ")
        link_info = zipfile.ZipInfo("plugins/evil_link.asi")
        link_info.create_system = 3  # Unix
        link_info.external_attr = (0o120777 << 16)
        archive.writestr(link_info, "/etc/passwd")
    server.package = stream.getvalue()
    server.header = hashlib.sha256(server.package).hexdigest()
    server.item.update(file_name="symlink.zip", sha256=server.header)

    res = bridge.install_hub_mod("drift", synchronous=True)
    assert res["ok"] is False
    assert "link" in res["error"].lower()
    assert not (root / "plugins" / "good.asi").exists()


def test_hub_uncompressed_ceiling_matches_website_512mib(live, monkeypatch):
    from vise_manager import mods as mods_mod

    assert hub_mod.MAX_HUB_MOD_BYTES == 200 * 1024 * 1024
    assert hub_mod.MAX_HUB_UNCOMPRESSED_BYTES == 512 * 1024 * 1024
    assert mods_mod.MAX_MOD_ARCHIVE_BYTES == 512 * 1024 * 1024

    bridge, server, root, _ = live
    # Create a highly compressible pack whose uncompressed size exceeds MAX_HUB_MOD_BYTES
    # while its compressed download stays under MAX_HUB_MOD_BYTES and uncompressed stays <= 512 MiB cap.
    monkeypatch.setattr(hub_mod, "MAX_HUB_MOD_BYTES", 4096)
    monkeypatch.setattr(hub_mod, "MAX_HUB_UNCOMPRESSED_BYTES", 20_000)

    payload = b"A" * 12_000
    stream = io.BytesIO()
    with zipfile.ZipFile(stream, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        archive.writestr(
            "packages/bigpack/vise.mod.json",
            json.dumps({"schema": "vise.mod.v1", "id": "bigpack", "name": "Big Pack", "version": "1.0.0"}),
        )
        archive.writestr("packages/bigpack/stream/big_mesh.zdr", payload)
    pkg = stream.getvalue()
    assert len(pkg) < 4096
    server.package = pkg
    server.header = hashlib.sha256(pkg).hexdigest()
    server.item.update(file_name="bigpack.zip", sha256=server.header, file_size=len(pkg))

    res = bridge.install_hub_mod("drift", synchronous=True)
    assert res["ok"] is True, res
    assert (root / "packages" / "bigpack" / "stream" / "big_mesh.zdr").read_bytes() == payload

    # Now lower uncompressed ceiling below payload size and confirm rejection.
    monkeypatch.setattr(hub_mod, "MAX_HUB_UNCOMPRESSED_BYTES", 8_000)
    res_over = bridge.install_hub_mod("drift", synchronous=True)
    assert res_over["ok"] is False
    assert "limit" in res_over["error"].lower()
