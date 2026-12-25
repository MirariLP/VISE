"""Smoke tests for the WebView2 UI assets, CLI entrypoint, and ManagerBridge."""

from __future__ import annotations

import base64
import json
import subprocess
import sys
from pathlib import Path

from vise_manager import app as app_mod
from vise_manager.bridge import (
    ManagerBridge,
    extract_release_highlights,
    render_release_notes_html,
)
from vise_manager.models import APP_NAME, APP_VERSION, ReleaseInfo, RunnerInstall
from vise_manager.self_update import ManagerReleaseInfo
from vise_manager.settings import ManagerSettings


def test_web_assets_exist_and_are_nonempty() -> None:
    root = app_mod.web_root()
    for rel in (
        "index.html",
        "styles.css",
        "app.js",
        "fonts/outfit.woff2",
        "fonts/oswald.woff2",
        "assets/banner.jpg",
    ):
        target = root / rel
        assert target.is_file(), f"Missing bundled web asset: {rel}"
        assert target.stat().st_size > 0
    html = (root / "index.html").read_text(encoding="utf-8")
    assert "page-play" in html
    assert "page-mods" in html
    assert 'data-page="hub"' in html and 'id="page-hub"' in html
    assert 'data-page="presets"' not in html
    assert 'data-filter="patches"' in html.split('id="page-mods"')[1].split('</section>')[0]
    assert 'id="preset-groups"' in html and 'id="conflict-toggle"' in html
    assert "page-config" in html
    assert "page-logs" in html
    assert '<header class="topbar pywebview-drag-region">' in html
    js = (root / "app.js").read_text(encoding="utf-8")
    assert "getGamepads" in js
    assert "gamepadconnected" in js
    assert "window_toggle_maximize" in js
    assert "groupLooseAssets" in js
    assert "toggle_asset_group" in js
    assert "toggle_package_subitem" in js
    assert "mod-group-row" in js
    assert "mod-children" in js
    css = (root / "styles.css").read_text(encoding="utf-8")
    assert ":indeterminate + .geo-track" in css
    assert ".mod-children {" in css
    assert "select.ctrl-input {" in css
    assert "appearance: none;" in css
    assert "background-position: right 10px center;" in css
    assert css.index(".ctrl-input {") < css.index(".ctrl-input.ctrl-xs {")
    assert "margin-right: -0.18em;" in css
    brand_block = css.split(".brand-sub {")[1].split("/* Center Top Nav")[0]
    assert "margin-top:" not in brand_block


def test_cli_version_and_self_test_subprocess(tmp_path: Path) -> None:
    root = Path(__file__).resolve().parents[1]
    env = {"PYTHONDONTWRITEBYTECODE": "1", "LOCALAPPDATA": str(tmp_path / "local")}

    proc_ver = subprocess.run(
        [sys.executable, "-m", "vise_manager", "--version"],
        cwd=str(root),
        env={**subprocess.os.environ, **env},
        capture_output=True,
        text=True,
        timeout=30,
    )
    assert proc_ver.returncode == 0, proc_ver.stderr
    assert f"{APP_NAME} {APP_VERSION}" in proc_ver.stdout

    proc_self = subprocess.run(
        [sys.executable, "-m", "vise_manager", "--self-test"],
        cwd=str(root),
        env={**subprocess.os.environ, **env},
        capture_output=True,
        text=True,
        timeout=30,
    )
    assert proc_self.returncode == 0, proc_self.stdout + proc_self.stderr
    assert "self-test OK" in proc_self.stdout


def test_release_notes_highlights_and_html_skip_raw_tables() -> None:
    raw_md = (
        "# VISE v0.9.10 Release Notes\n\n"
        "| Download | File | Who It's For |\n"
        "|---|---|---|\n"
        "| Windows | `VISE-Runner-Bundle-0.9.10-windows-x64.zip` | Players |\n\n"
        "## Highlights\n"
        "- **HUSTLER2 native mode** auto-detected in Darner and LarpSandwich.\n"
        "- Fixed `ViceHook.dll` reload cleanup on the script thread.\n"
        "- Added [VISE Manager](https://github.com/letilav0/VISE) desktop app.\n"
    )
    highlights = extract_release_highlights(raw_md)
    assert len(highlights) == 3
    assert "HUSTLER2 native mode" in highlights[0]
    assert not any("|" in item for item in highlights)

    rendered = render_release_notes_html(raw_md)
    assert "<h2>VISE v0.9.10 Release Notes</h2>" in rendered
    assert "<strong>HUSTLER2 native mode</strong>" in rendered
    assert "| Download |" not in rendered
    assert 'data-external="https://github.com/letilav0/VISE"' in rendered


def test_bridge_state_selection_and_preferences(tmp_path: Path, make_runner) -> None:
    r1 = make_runner("bogdy_v3", version="0.9.8")
    r2 = make_runner("vodka", version="0.9.10")
    installs = [
        RunnerInstall(id="bogdy-v3", launcher="Bogdy", label="VIctory/Bogdy v3.0.0 (selected)", runner_dir=r1, runner_exe=r1 / "larp.exe"),
        RunnerInstall(id="vodka", launcher="VODKA", label="VODKA", runner_dir=r2, runner_exe=r2 / "larp.exe"),
    ]
    release = ReleaseInfo(
        tag="v0.9.10",
        version="0.9.10",
        html_url="https://github.com/letilav0/VISE/releases/tag/v0.9.10",
        notes="- Faster startup\n- Cleaner UI",
        asset_name="VISE-Runner-Bundle-0.9.10-windows-x64.zip",
        asset_size=17_800_000,
    )
    mrel = ManagerReleaseInfo(
        tag="v1.0.1",
        version="1.0.1",
        asset_name="VISE-Manager-1.0.1-windows-x64.zip",
        asset_url="https://example.invalid/manager.zip",
        html_url="https://github.com/letilav0/VISE/releases/tag/v1.0.1",
    )
    settings_path = tmp_path / "settings.json"
    bridge = ManagerBridge(
        settings=ManagerSettings(),
        persist_settings=True,
        settings_path=settings_path,
        work_dir=tmp_path / "work",
        detect_fn=lambda _env=None: list(installs),
        fetch_release_fn=lambda: release,
        fetch_manager_release_fn=lambda: mrel,
        running_processes_fn=lambda _dir: [],
    )

    state = bridge.get_state()
    assert state["active_id"] == "bogdy-v3"
    assert state["installs"][0]["title"] == "VIctory/Bogdy v3.0.0"
    assert state["installs"][0]["is_default"] is True

    # Check updates synchronously
    res = bridge.check_updates(synchronous=True)
    assert res["ok"] is True
    assert res["state"]["release"]["version"] == "0.9.10"
    assert res["state"]["manager_release"]["version"] == "1.0.1"
    assert res["state"]["installs"][0]["needs_update"] is True
    assert res["state"]["installs"][1]["needs_update"] is False

    # Dismiss manager banner
    res_dismiss = bridge.dismiss_manager_update()
    assert res_dismiss["state"]["manager_release"] is None

    # Switch runner & theme persistence
    sel = bridge.select_runner("vodka")
    assert sel["ok"] is True
    assert sel["state"]["active_id"] == "vodka"

    pref = bridge.update_preferences({"theme": "midnight", "auto_check_updates": False})
    assert pref["ok"] is True
    assert pref["state"]["settings"]["theme"] == "midnight"
    assert pref["state"]["settings"]["auto_check_updates"] is False
    saved = json.loads(settings_path.read_text(encoding="utf-8"))
    assert saved["theme"] == "midnight"
    assert saved["auto_check_updates"] is False


def test_bridge_mod_upload_install_and_toggle(tmp_path: Path, make_runner) -> None:
    runner_dir = make_runner("runner_mods", version="0.9.10")
    install = RunnerInstall(id="r1", launcher="Custom", label="Test Runner", runner_dir=runner_dir, is_custom=True)
    bridge = ManagerBridge(
        settings=ManagerSettings(),
        persist_settings=False,
        work_dir=tmp_path / "work",
        detect_fn=lambda _env=None: [install],
    )

    payload = base64.b64encode(b"-- test luau script\nprint('hi')\n").decode("ascii")
    res = bridge.install_mod_upload("hello_world.luau", payload)
    assert res["ok"] is True
    assert any("hello_world.luau" in p for p in res["installed"])

    mods = bridge.get_mods()
    names = [s["name"] for s in mods["scripts"]]
    assert "hello_world.luau" in names

    toggled = bridge.toggle_script("hello_world.luau", False)
    assert toggled["ok"] is True
    assert toggled["enabled"] is False
    assert (runner_dir / "scripts" / ".disabled" / "hello_world.luau").is_file()

    proxy = bridge.set_proxy_enabled(False)
    assert proxy["ok"] is True
    assert proxy["enabled"] is False
    assert (runner_dir / "xinput1_4.dll.off").is_file()

    # Upload a 3D model (.zdr), verify it surfaces in get_mods()["assets"], and toggle it
    model_b64 = base64.b64encode(b"RSC8MODELDATA").decode("ascii")
    up_model = bridge.install_mod_upload("adder.zdr", model_b64)
    assert up_model["ok"] is True
    assert any(a["name"] == "adder.zdr" and a["category"] == "model" for a in up_model["mods"]["assets"])

    toggled_asset = bridge.toggle_asset("model", "adder.zdr", False)
    assert toggled_asset["ok"] is True
    assert toggled_asset["enabled"] is False
    assert (runner_dir / "mods" / "stream" / ".disabled" / "adder.zdr").is_file()

    # Upload a Larp/mods/ ZIP containing bundled ViceHook.dll + README.md -> reports skipped_files
    import io
    import zipfile

    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as zf:
        zf.writestr("Larp/mods/LeonidaFPV.asi", b"MZ-FPV")
        zf.writestr("Larp/mods/LeonidaFPV.ini", "[fpv]\nfov=90\n")
        zf.writestr("Larp/mods/ViceHook.dll", b"MZ-VH")
        zf.writestr("README.md", "# Leonida FPV\n")
    zip_b64 = base64.b64encode(buf.getvalue()).decode("ascii")
    up_zip = bridge.install_mod_upload("leonida-fpv.zip", zip_b64)
    assert up_zip["ok"] is True
    assert set(up_zip["installed"]) == {"plugins/LeonidaFPV.asi", "plugins/LeonidaFPV.ini"}
    assert up_zip["skipped_count"] == 2
    assert set(up_zip["skipped_files"]) == {"Larp/mods/ViceHook.dll", "README.md"}


def test_launch_runner_prefers_play_cmd_seeds_bogdy_game_dir_and_catches_crash(
    tmp_path: Path, monkeypatch
) -> None:
    game_dir = tmp_path / "GTA6"
    game_dir.mkdir()
    (game_dir / "game_scarlett_master.exe").write_bytes(b"MZ")

    launcher_root = tmp_path / "VIctoryBogdy" / "launcher"
    ver_dir = launcher_root / "versions" / "v3.0.0"
    (ver_dir / "scripts").mkdir(parents=True)
    (launcher_root / "config.json").write_text(
        json.dumps({"game_dir": str(game_dir)}), encoding="utf-8"
    )
    (ver_dir / "victory-amd.exe").write_bytes(b"MZ")
    (ver_dir / "PLAY.cmd").write_text("@echo off\r\n", encoding="utf-8")
    (ver_dir / "scripts" / "START_PACKAGE.cmd").write_text("@echo off\r\n", encoding="utf-8")

    install = RunnerInstall(
        id="bogdy-v3",
        launcher="VIctory/Bogdy",
        label="VIctory/Bogdy v3.0.0",
        runner_dir=ver_dir,
        runner_exe=ver_dir / "victory-amd.exe",
    )
    bridge = ManagerBridge(
        settings=ManagerSettings(),
        persist_settings=False,
        work_dir=tmp_path / "work",
        detect_fn=lambda _env=None: [install],
    )

    spawned: list[tuple[list[str], dict]] = []

    class _AliveProc:
        def wait(self, timeout=None):
            raise subprocess.TimeoutExpired(cmd="test", timeout=timeout or 0.25)

    def _fake_popen(cmd, **kwargs):
        spawned.append((list(cmd), dict(kwargs)))
        return _AliveProc()

    monkeypatch.setattr(subprocess, "Popen", _fake_popen)
    res = bridge.launch_runner("bogdy-v3")
    assert res["ok"] is True
    assert res["exe"] == "PLAY.cmd"
    assert (ver_dir / "game-folder.txt").read_text(encoding="utf-8") == str(game_dir)
    assert len(spawned) == 1
    assert any("PLAY.cmd" in part for part in spawned[0][0])

    # Immediate non-zero exit must surface an error instead of silently reporting launched.
    class _DeadProc:
        def wait(self, timeout=None):
            return 2

    monkeypatch.setattr(subprocess, "Popen", lambda cmd, **kw: _DeadProc())
    fail_res = bridge.launch_runner("bogdy-v3")
    assert fail_res["ok"] is False
    assert "exited immediately (code 2)" in fail_res["error"]


def test_bridge_package_contents_subitem_and_asset_group_toggles(tmp_path: Path, make_runner) -> None:
    runner_dir = make_runner("runner_pkg_ui", version="1.0.0")
    pkg = runner_dir / "packages" / "jason_rig"
    (pkg / "scripts").mkdir(parents=True)
    (pkg / "stream" / "addon").mkdir(parents=True)
    (pkg / "textures").mkdir(parents=True)
    (pkg / "patches" / "drift").mkdir(parents=True)
    (pkg / "vise.mod.json").write_text(
        json.dumps(
            {
                "schema": "vise.mod.v1",
                "id": "jason_rig",
                "name": "Jason Custom Rig",
                "version": "1.3.0",
                "entry": "scripts/main.luau",
            }
        ),
        encoding="utf-8",
    )
    (pkg / "scripts" / "main.luau").write_text("return true\n", encoding="utf-8")
    (pkg / "stream" / "addon" / "head.zdr").write_bytes(b"RSC8HEAD")
    (pkg / "textures" / "skin.dgtex").write_bytes(b"DGTXSKIN")
    (pkg / "patches" / "drift" / "preset.json").write_text(
        json.dumps(
            {
                "schema": "vise.xml_preset.v1",
                "id": "jason-drift",
                "title": "Jason Drift",
                "patches": ["drift.vpatch.json"],
            }
        ),
        encoding="utf-8",
    )
    (pkg / "patches" / "drift" / "drift.vpatch.json").write_text(
        json.dumps(
            {
                "schema": "vise.xml_patch.v1",
                "mod": "jasonDrift",
                "target": "common:/data/handling.meta",
                "ops": [{"op": "set_text", "path": "Speed", "value": "10"}],
            }
        ),
        encoding="utf-8",
    )

    # Loose multi-file folder under mods/stream/cars/ (mixed active + disabled)
    (runner_dir / "mods" / "stream" / "cars").mkdir(parents=True)
    (runner_dir / "mods" / "stream" / ".disabled" / "cars").mkdir(parents=True)
    (runner_dir / "mods" / "stream" / "cars" / "adder.zdr").write_bytes(b"CAR1")
    (runner_dir / "mods" / "stream" / ".disabled" / "cars" / "cheetah.zdr").write_bytes(b"CAR2")
    (runner_dir / "mods" / "patches").mkdir(parents=True)
    (runner_dir / "mods" / "patches" / "other.vpatch.json").write_text(
        json.dumps(
            {
                "schema": "vise.xml_patch.v1",
                "mod": "otherMod",
                "target": "common:/data/handling.meta",
                "ops": [{"op": "set_text", "path": "Speed", "value": "20"}],
            }
        ),
        encoding="utf-8",
    )

    install = RunnerInstall(id="r1", launcher="Custom", label="Test Runner", runner_dir=runner_dir, is_custom=True)
    bridge = ManagerBridge(
        settings=ManagerSettings(),
        persist_settings=False,
        work_dir=tmp_path / "work",
        detect_fn=lambda _env=None: [install],
    )

    # get_mods() attaches rich `contents` onto package entries
    mods = bridge.get_mods()
    pkg_item = next(a for a in mods["assets"] if a["category"] == "package" and a["relative"] == "jason_rig")
    assert pkg_item["name"] == "Jason Custom Rig"
    assert pkg_item["detail"] == "v1.3.0"
    assert "contents" in pkg_item
    assert pkg_item["contents"]["counts"]["scripts"] == 1
    assert pkg_item["contents"]["counts"]["models"] == 1
    assert pkg_item["contents"]["counts"]["textures"] == 1
    assert pkg_item["contents"]["counts"]["patches"] == 1
    assert all("size_label" in c for c in pkg_item["contents"]["children"])

    # toggle_package_subitem via bridge
    sub_off = bridge.toggle_package_subitem("jason_rig", "stream", "addon/head.zdr", False)
    assert sub_off["ok"] is True
    assert sub_off["enabled"] is False
    refreshed_pkg = next(a for a in sub_off["mods"]["assets"] if a["category"] == "package")
    head_child = next(c for c in refreshed_pkg["contents"]["children"] if c["relative"] == "addon/head.zdr")
    assert head_child["enabled"] is False

    bad_sub = bridge.toggle_package_subitem("jason_rig", "scripts", "main.luau", False)
    assert bad_sub["ok"] is False
    assert bad_sub["error"]

    # toggle_asset_group via bridge (mixed group -> all enabled -> all disabled)
    grp_on = bridge.toggle_asset_group(
        [["model", "cars/adder.zdr"], {"category": "model", "relative": "cars/cheetah.zdr"}],
        True,
    )
    assert grp_on["ok"] is True
    assert grp_on["count"] == 2
    assert (runner_dir / "mods" / "stream" / "cars" / "cheetah.zdr").is_file()

    grp_off = bridge.toggle_asset_group(
        [["model", "cars/adder.zdr"], ["model", "cars/cheetah.zdr"]],
        False,
    )
    assert grp_off["ok"] is True
    assert (runner_dir / "mods" / "stream" / ".disabled" / "cars" / "adder.zdr").is_file()

    assert bridge.toggle_asset_group([], True)["ok"] is False

    # Package presets and conflicts surface in get_presets() and get_state()
    presets_data = bridge.get_presets()
    assert any(p["id"] == "jason-drift" and p["relative_dir"].startswith("@pkg/jason_rig/") for p in presets_data["presets"])
    assert len(presets_data["conflicts"]) == 1
    assert bridge.get_state()["conflict_count"] == 1
    toggled_preset = bridge.toggle_preset("jason-drift", False)
    assert toggled_preset["ok"] is True
    assert next(p for p in toggled_preset["data"]["presets"] if p["id"] == "jason-drift")["enabled"] is False
