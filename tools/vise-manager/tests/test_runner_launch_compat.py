"""Offline layouts for runner detection and launch across Windows forks."""

from __future__ import annotations

import json
import subprocess
from pathlib import Path

import pytest

from vise_manager.bridge import ManagerBridge
from vise_manager.models import RunnerInstall
from vise_manager.runners import (
    add_custom_runner,
    detect_runners,
    detect_script_hook_host,
    find_launch_target,
    script_hook_guidance,
)
from vise_manager.settings import ManagerSettings


def _touch(path: Path, text: str | None = None) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    if text is None:
        path.write_bytes(b"MZ")
    else:
        path.write_text(text, encoding="utf-8")


def _bridge_for(install: RunnerInstall, env: dict[str, str], tmp_path: Path) -> ManagerBridge:
    return ManagerBridge(
        settings=ManagerSettings(),
        persist_settings=False,
        work_dir=tmp_path / "work",
        env=env,
        detect_fn=lambda _env=None: [install],
    )


def _launch(install: RunnerInstall, env: dict[str, str], tmp_path: Path, monkeypatch) -> tuple[dict, list]:
    spawned: list[tuple[list[str], dict]] = []

    class _Alive:
        def wait(self, timeout=None):
            raise subprocess.TimeoutExpired(cmd="test", timeout=timeout or 0.25)

    def _fake_popen(cmd, **kwargs):
        spawned.append((list(cmd), dict(kwargs)))
        return _Alive()

    monkeypatch.setattr(subprocess, "Popen", _fake_popen)
    bridge = _bridge_for(install, env, tmp_path)
    return bridge.launch_runner(install.id), spawned


def _assert_launch(spawned: list, *, name: str, cwd: Path, cmd_has: str | None = None) -> list[str]:
    assert len(spawned) == 1
    cmd, kwargs = spawned[0]
    assert Path(kwargs["cwd"]).resolve() == cwd.resolve()
    joined = " ".join(cmd).lower()
    assert name.lower() in joined
    if cmd_has is not None:
        assert cmd_has.lower() in joined
    return cmd


def test_root_gui_wrappers_install_into_runtime_and_launch_shell(tmp_path: Path, monkeypatch) -> None:
    env = {"LOCALAPPDATA": str(tmp_path / "local"), "APPDATA": str(tmp_path / "roaming")}

    cases = [
        ("Bandaid", ["Bandaid.exe", "Play.cmd"], ["bin/larp.exe"], "bin", "Play.cmd", "script"),
        ("RYUKI", ["RYUKI.exe"], ["Larp/bin/larp.exe"], "Larp/bin", "RYUKI.exe", "gui"),
        ("Larp-Nerr", ["Nerr.exe"], ["runtime/bin/larp.exe"], "runtime/bin", "Nerr.exe", "gui"),
        ("GimzzyLarp", ["GimzzyLarp.exe"], ["bin/larp.exe"], "bin", "GimzzyLarp.exe", "gui"),
        ("GimzzyWinner", ["play.cmd"], ["bin/larp.exe"], "bin", "play.cmd", "script"),
        ("GoldenHour", ["GoldenHour.exe"], ["bin/larp.exe", "bin/render.pack", "bin/larp-pack.exe"], "bin", "GoldenHour.exe", "gui"),
        ("Darp", ["Darp.exe"], ["bin/larp.exe"], "bin", "Darp.exe", "gui"),
        ("Delusion", ["Delusion.exe", "BuildEngine.exe"], ["bin/larp.exe"], "bin", "Delusion.exe", "gui"),
        ("Classy", ["Classy.exe"], ["bin/victory.exe"], "bin", "Classy.exe", "gui"),
        ("KXR", ["KXR.exe", "KXR-1.8-Setup.exe"], ["bin/larp.exe"], "bin", "KXR.exe", "gui"),
        ("unVItect", ["unVItect.exe"], ["bin/victory.exe"], "bin", "unVItect.exe", "gui"),
        ("CNFPack", ["CNF - Inevitable Build.exe", "Play-larp.cmd"], ["bin/larp.exe"], "bin", "CNF - Inevitable Build.exe", "gui"),
        ("Yotikz", ["Yotikz.exe"], ["bin/yotikz.exe"], "bin", "Yotikz.exe", "gui"),
        ("larp-more-better", ["larp-launcher.exe"], ["bin/larp.exe"], "bin", "larp-launcher.exe", "gui"),
        ("Battlemage", ["larp-launcher.exe"], ["bin/larp.exe"], "bin", "larp-launcher.exe", "gui"),
        ("Vespera", ["vespera-launcher.exe"], ["bin/vespera.exe"], "bin", "vespera-launcher.exe", "gui"),
        ("FUNK2", ["funk-launcher.exe"], ["bin/larp.exe"], "bin", "funk-launcher.exe", "gui"),
        ("JHX", ["JHXlauncher.exe"], ["bin/JHX.exe"], "bin", "JHXlauncher.exe", "gui"),
        ("OffRecord", ["off-record-launcher.exe"], ["bin/off-record.exe"], "bin", "off-record-launcher.exe", "gui"),
        ("SAS", ["sas-launcher.exe"], ["bin/larp.exe"], "bin", "sas-launcher.exe", "gui"),
        ("GhostX", ["GhostX-Launcher.exe"], ["engine/ghostx-engine.exe"], "engine", "GhostX-Launcher.exe", "gui"),
        ("Sacirema", ["Triple-J Launcher.exe"], ["bin/larp.exe"], "bin", "Triple-J Launcher.exe", "gui"),
        ("Jaxe", ["jaxe Launcher.exe"], ["bin/jaxe.exe", "bin/sixm-server.exe"], "bin", "jaxe Launcher.exe", "gui"),
        ("J-Box", ["jbox-launcher.exe"], ["bin/jbox.exe"], "bin", "jbox-launcher.exe", "gui"),
    ]
    for folder_name, root_files, runtime_files, runtime_rel, launch_name, _kind in cases:
        root = tmp_path / folder_name
        for rel in root_files:
            _touch(root / rel, "@echo off\r\n" if rel.lower().endswith(".cmd") else None)
        for rel in runtime_files:
            _touch(root / rel, None if not rel.endswith(".pack") else None)
            if rel.endswith(".pack"):
                _touch(root / rel)
        install = add_custom_runner(root)
        assert install.runner_dir == (root / runtime_rel).resolve(), folder_name
        detected = [
            item.runner_dir
            for item in detect_runners({**env, "LOCALAPPDATA": str(tmp_path)})
            if folder_name.lower() in str(item.runner_dir).lower() or folder_name.lower() in str(item.launcher_dir).lower()
        ]
        # Re-scan just this tree by pointing LOCALAPPDATA at a private root.
        private = tmp_path / f"scan-{folder_name}"
        private.mkdir()
        # detect_runners only walks appdata children, so registration is covered below.
        result, spawned = _launch(install, env, tmp_path, monkeypatch)
        assert result["ok"] is True, folder_name
        assert result["exe"].lower() == launch_name.lower(), folder_name
        cmd = _assert_launch(spawned, name=launch_name, cwd=root)
        assert "play-larp.cmd" not in " ".join(cmd).lower()
        assert "buildengine" not in " ".join(cmd).lower()
        assert "setup" not in " ".join(cmd).lower()
        assert not detected or all(path != root.resolve() for path in detected)


def test_dilih_sidecar_versus_plain_bin(tmp_path: Path, monkeypatch) -> None:
    env = {"LOCALAPPDATA": str(tmp_path / "local"), "APPDATA": str(tmp_path / "roaming")}
    old = tmp_path / "DILIH-old"
    _touch(old / "dilih-stable.exe")
    _touch(old / "bin" / "larp.exe")
    old_install = add_custom_runner(old)
    assert old_install.runner_dir == (old / "bin").resolve()
    result, spawned = _launch(old_install, env, tmp_path, monkeypatch)
    assert result["exe"].lower() == "dilih-stable.exe"
    _assert_launch(spawned, name="dilih-stable.exe", cwd=old)

    new = tmp_path / "DILIH-new"
    _touch(new / "dilih-stable.exe")
    _touch(new / "bin" / "larp.exe")
    _touch(new / "bin" / "vise" / "vise_core.dll")
    new_install = add_custom_runner(new)
    assert new_install.runner_dir == (new / "bin" / "vise").resolve()
    result, spawned = _launch(new_install, env, tmp_path, monkeypatch)
    assert result["ok"] is True
    assert result["exe"].lower() == "dilih-stable.exe"
    _assert_launch(spawned, name="dilih-stable.exe", cwd=new)


def test_flat_and_script_boot_layouts(tmp_path: Path, monkeypatch) -> None:
    local = tmp_path / "local"
    roaming = tmp_path / "roaming"
    env = {"LOCALAPPDATA": str(local), "APPDATA": str(roaming)}
    _touch(local / "VODKA" / "VODKA.exe")

    slop = tmp_path / "LARPSLOP"
    _touch(slop / "larpslop.exe")
    _touch(slop / "larp.exe")
    slop_install = add_custom_runner(slop)
    assert slop_install.runner_dir == slop.resolve()
    result, spawned = _launch(slop_install, env, tmp_path, monkeypatch)
    assert result["exe"].lower() == "larpslop.exe"
    assert "larp.exe" not in spawned[0][0][-1].lower() or spawned[0][0][-1].lower().endswith("larpslop.exe")

    lite = tmp_path / "LarpLite"
    _touch(lite / "play.cmd", "@echo off\r\n")
    _touch(lite / "bin" / "larp.exe")
    _touch(lite / "bin" / "larp-launcher.exe")
    _touch(lite / "play-series-x.exe")
    lite_install = add_custom_runner(lite)
    assert lite_install.runner_dir == (lite / "bin").resolve()
    result, spawned = _launch(lite_install, env, tmp_path, monkeypatch)
    assert result["exe"].lower() == "play.cmd"
    cmd = _assert_launch(spawned, name="play.cmd", cwd=lite)
    assert "larp-launcher" not in " ".join(cmd).lower()
    assert "play-series" not in " ".join(cmd).lower()

    vodka = tmp_path / "VodkaMain"
    _touch(vodka / "vodka-launcher.exe")
    _touch(vodka / "vodka.exe")
    vodka_install = add_custom_runner(vodka)
    result, _spawned = _launch(vodka_install, env, tmp_path, monkeypatch)
    assert result["exe"].lower() == "vodka-launcher.exe"

    rdna = tmp_path / "vodka-rdna"
    _touch(rdna / "vodka.exe")
    _touch(rdna / "play.ps1", "Write-Output hi\r\n")
    _touch(rdna / "play.txt", r"D:\Games\GTA6")
    rdna_install = add_custom_runner(rdna)
    result, spawned = _launch(rdna_install, env, tmp_path, monkeypatch)
    assert result["exe"].lower() == "play.ps1"
    cmd = _assert_launch(spawned, name="play.ps1", cwd=rdna, cmd_has="powershell.exe")
    assert not any(part.lower().endswith("vodka.exe") for part in cmd)

    jords = tmp_path / "JordsPlayset"
    _touch(jords / "vodka.exe")
    _touch(jords / "configure.cmd", "@echo off\r\n")
    jords_install = add_custom_runner(jords)
    result, spawned = _launch(jords_install, env, tmp_path, monkeypatch)
    assert result["exe"].lower() == "vodka.exe"
    assert Path(spawned[0][0][0]).resolve() == (jords / "vodka.exe").resolve()

    zer0 = tmp_path / "LarpZer0"
    _touch(zer0 / "start.ps1", "Write-Output hi\r\n")
    _touch(zer0 / "game-dir.txt", r"D:\Games\GTA6")
    _touch(zer0 / "bin" / "larp.exe")
    zer0_install = add_custom_runner(zer0)
    assert zer0_install.runner_dir == (zer0 / "bin").resolve()
    result, spawned = _launch(zer0_install, env, tmp_path, monkeypatch)
    assert result["exe"].lower() == "start.ps1"
    _assert_launch(spawned, name="start.ps1", cwd=zer0, cmd_has="powershell.exe")

    city = tmp_path / "LarpCity"
    _touch(city / "series-x.cmd", "@echo off\r\n")
    _touch(city / "Larp" / "bin" / "larp.exe")
    city_install = add_custom_runner(city)
    assert city_install.runner_dir == (city / "Larp" / "bin").resolve()
    result, _spawned = _launch(city_install, env, tmp_path, monkeypatch)
    assert result["exe"].lower() == "series-x.cmd"

    vcrr = tmp_path / "VCRR"
    _touch(vcrr / "series-s.cmd", "@echo off\r\n")
    _touch(vcrr / "bin" / "vcrr.exe")
    vcrr_install = add_custom_runner(vcrr)
    assert vcrr_install.runner_dir == (vcrr / "bin").resolve()
    result, spawned = _launch(vcrr_install, env, tmp_path, monkeypatch)
    assert result["exe"].lower() == "series-s.cmd"
    _assert_launch(spawned, name="series-s.cmd", cwd=vcrr)

    frontier = tmp_path / "Frontier"
    _touch(frontier / "launcher.cmd", "@echo off\r\n")
    _touch(frontier / "bin" / "larp.exe")
    frontier_install = add_custom_runner(frontier)
    result, spawned = _launch(frontier_install, env, tmp_path, monkeypatch)
    assert result["exe"].lower() == "launcher.cmd"
    _assert_launch(spawned, name="launcher.cmd", cwd=frontier)


def test_cli_larp_gets_run_args_and_direct_exes_do_not(tmp_path: Path, monkeypatch) -> None:
    env = {"LOCALAPPDATA": str(tmp_path / "local"), "APPDATA": str(tmp_path / "roaming")}
    game = tmp_path / "GTA6"
    _touch(game / "game_scarlett_master.exe")
    release = tmp_path / "wieszjak" / "target" / "release"
    _touch(release / "larp.exe")
    _touch(release / "game-dir.txt", str(game))
    install = add_custom_runner(release)
    assert install.runner_dir == release.resolve()
    result, spawned = _launch(install, env, tmp_path, monkeypatch)
    assert result["ok"] is True
    cmd, kwargs = spawned[0]
    assert cmd[0].lower().endswith("larp.exe")
    assert cmd[1:] == ["run", str(game / "game_scarlett_master.exe"), "--execute"]
    assert kwargs["env"]["LARP_GAME_DIR"] == str(game)

    direct = {
        "dagorhir": "dagorhir.exe",
        "Legend": "Legend-FAC.exe",
        "sludgemu": "sludgemu.exe",
        "Foxhound": "Foxhound.exe",
        "VIBox": "vibox.exe",
        "Leonida": "LEONIDA LARP CITY.exe",
    }
    for folder_name, exe_name in direct.items():
        root = tmp_path / folder_name
        _touch(root / exe_name)
        found = add_custom_runner(root)
        assert found.runner_dir == root.resolve()
        result, spawned = _launch(found, env, tmp_path, monkeypatch)
        assert result["ok"] is True, folder_name
        cmd, _kwargs = spawned[0]
        assert cmd == [str((root / exe_name).resolve())]

    vega = tmp_path / "LARP-Vega"
    _touch(vega / "LARP-Vega.exe")
    _touch(vega / "Vega" / "Stable" / "Probe.exe")
    vega_install = add_custom_runner(vega)
    assert vega_install.runner_dir == vega.resolve()
    result, spawned = _launch(vega_install, env, tmp_path, monkeypatch)
    assert result["exe"].lower() == "larp-vega.exe"
    assert spawned[0][0] == [str((vega / "LARP-Vega.exe").resolve())]

    viking = tmp_path / "Viking"
    _touch(viking / "larp-viking.37.1.exe")
    _touch(viking / "game_scarlett_master.exe")
    viking_install = add_custom_runner(viking)
    result, spawned = _launch(viking_install, env, tmp_path, monkeypatch)
    assert result["exe"].lower() == "larp-viking.37.1.exe"
    assert spawned[0][0] == [str((viking / "larp-viking.37.1.exe").resolve())]


def test_vikit_detects_config_and_launches_gui(tmp_path: Path, monkeypatch) -> None:
    local = tmp_path / "local"
    runtime = tmp_path / "games" / "victory-bin"
    _touch(runtime / "victory.exe")
    _touch(local / "VIKitLauncher" / "vikit-launcher.exe")
    _touch(local / "victory" / "cache" / "keep.txt", "nope")
    _touch(local / "victory" / "logs" / "vise.log", "nope")
    config = local / "VIKitLauncher" / "config.json"
    config.write_text(
        json.dumps(
            {
                "victoryPath": "relative\\nope.exe",
                "runtimes": [{"exePath": str(runtime / "victory.exe")}],
                "bogus": "{",
            }
        ),
        encoding="utf-8",
    )
    (local / "VIKitLauncher" / "broken.json").write_text("{", encoding="utf-8")
    found = detect_runners({"LOCALAPPDATA": str(local), "APPDATA": str(tmp_path / "roaming")})
    vikit = [item for item in found if item.launcher == "VIKit"]
    assert len(vikit) == 1
    assert vikit[0].runner_dir == runtime.resolve()
    assert vikit[0].detected_by == "vikit-config"
    assert all("cache" not in part.lower() and part.lower() != "logs" for part in vikit[0].runner_dir.parts)
    assert not any(item.runner_dir == (local / "victory" / "cache").resolve() for item in found)
    result, spawned = _launch(vikit[0], {"LOCALAPPDATA": str(local), "APPDATA": str(tmp_path / "roaming")}, tmp_path, monkeypatch)
    assert result["ok"] is True
    assert result["exe"].lower() == "vikit-launcher.exe"
    _assert_launch(spawned, name="vikit-launcher.exe", cwd=local / "VIKitLauncher")

    bad = local / "VIKitLauncher" / "config.json"
    bad.write_text("{not json", encoding="utf-8")
    assert detect_runners({"LOCALAPPDATA": str(local), "APPDATA": str(tmp_path / "empty-roam")}) == []


def test_negative_folders_are_never_runners(tmp_path: Path, monkeypatch) -> None:
    local = tmp_path / "local"
    roaming = tmp_path / "roaming"
    _touch(local / "VIctoryTrainer" / "trainer.asi")
    _touch(local / "VIctoryTrainer" / "Install Trainer.cmd", "@echo off\r\n")
    _touch(local / "VIctoryTrainer" / "VictoryTrainer.exe")
    _touch(local / "dagorhir" / "saves" / "slot.txt", "x")
    _touch(local / "OffRecord" / "cache" / "a.txt", "x")
    _touch(local / "larpslop" / "readme.txt", "x")
    _touch(local / "dilih-stable" / "backups" / "a.txt", "x")
    _touch(local / "Vega56-Windows-Lab" / "notes.txt", "x")
    _touch(local / "com.ghost.tauri-app" / "cache.txt", "x")
    _touch(local / "larp" / "data" / "state.json", "{}")
    _touch(roaming / "GimzzyLarp" / "logs" / "a.txt", "x")
    _touch(roaming / "Larp-Lite" / "data" / "a.txt", "x")
    _touch(roaming / "app.vglalala.vodka-rdna" / "cache" / "a.txt", "x")
    quick = tmp_path / "QuicksilverVI"
    _touch(quick / "quicksilver.asi")
    _touch(quick / "quicksilver.exe")
    probe = tmp_path / "ProbeOnly"
    _touch(probe / "Probe.exe")
    pack = tmp_path / "PackOnly"
    _touch(pack / "larp-pack.exe")
    server = tmp_path / "ServerOnly"
    _touch(server / "sixm-server.exe")

    found = detect_runners({"LOCALAPPDATA": str(local), "APPDATA": str(roaming)})
    assert found == []
    for folder in (quick, probe, pack, server, local / "VIctoryTrainer", local / "dagorhir"):
        with pytest.raises(Exception):
            add_custom_runner(folder)

    coroq = tmp_path / "Coroq"
    _touch(coroq / "Coroq.exe")
    assert detect_script_hook_host(coroq) == "Coroq"
    install = RunnerInstall(
        id="coroq",
        launcher="Coroq",
        label="Coroq",
        runner_dir=coroq,
        runner_exe=coroq / "Coroq.exe",
    )
    calls: list[object] = []
    monkeypatch.setattr(subprocess, "Popen", lambda *a, **k: calls.append(a))
    bridge = _bridge_for(install, {"LOCALAPPDATA": str(local), "APPDATA": str(roaming)}, tmp_path)
    result = bridge.launch_runner("coroq")
    assert result["ok"] is False
    assert result["error"] == script_hook_guidance("Coroq")
    assert calls == []


def test_bogdy_still_prefers_play_cmd_over_downloader(tmp_path: Path, monkeypatch) -> None:
    env = {"LOCALAPPDATA": str(tmp_path / "local"), "APPDATA": str(tmp_path / "roaming")}
    version = tmp_path / "VIctoryBogdy" / "launcher" / "versions" / "v3.0.0"
    _touch(version / "PLAY.cmd", "@echo off\r\n")
    _touch(version / "victory-amd.exe")
    _touch(version.parent.parent / "VIctory-Bogdy-Launcher.exe")
    install = add_custom_runner(version)
    assert install.runner_dir == version.resolve()
    target = find_launch_target(install.runner_dir, install.runner_exe, launcher_dir=install.launcher_dir, env=env)
    assert target is not None
    assert target.path.name == "PLAY.cmd"
    result, spawned = _launch(install, env, tmp_path, monkeypatch)
    assert result["exe"] == "PLAY.cmd"
    assert "bogdy-launcher" not in " ".join(spawned[0][0]).lower()


def test_detect_skips_outer_gui_and_labels_rodrion(tmp_path: Path) -> None:
    local = tmp_path / "local"
    bandaid = local / "Bandaid"
    _touch(bandaid / "Bandaid.exe")
    _touch(bandaid / "bin" / "larp.exe")
    ryuki = local / "Ryuki"
    _touch(ryuki / "RYUKI.exe")
    _touch(ryuki / "Larp" / "bin" / "larp.exe")
    found = detect_runners({"LOCALAPPDATA": str(local), "APPDATA": str(tmp_path / "roaming")})
    dirs = {item.runner_dir for item in found}
    assert (bandaid / "bin").resolve() in dirs
    assert bandaid.resolve() not in dirs
    assert (ryuki / "Larp" / "bin").resolve() in dirs
    assert ryuki.resolve() not in dirs

    victory = local / "VIctory-Rodrion"
    _touch(victory / "victory.toml", "name = 'rodrion'\n")
    _touch(victory / "Classy" / "Classy.exe")
    _touch(victory / "Classy" / "bin" / "victory.exe")
    found = detect_runners({"LOCALAPPDATA": str(local), "APPDATA": str(tmp_path / "roaming")})
    classy = [item for item in found if item.runner_dir == (victory / "Classy" / "bin").resolve()]
    assert len(classy) == 1
    assert classy[0].launcher == "Rodrion"
    assert classy[0].launcher_dir == victory.resolve()
    assert (victory / "Classy").resolve() not in {item.runner_dir for item in found}

    # DILIH >= 1.4 auto-detection resolves to bin/vise and skips both outer GUI and bin/.
    dilih = local / "dilih-stable-install"
    _touch(dilih / "dilih-stable.exe")
    _touch(dilih / "bin" / "larp.exe")
    _touch(dilih / "bin" / "vise" / "vise_core.dll")
    found = detect_runners({"LOCALAPPDATA": str(local), "APPDATA": str(tmp_path / "roaming")})
    dilih_dirs = {item.runner_dir for item in found if item.launcher == "DILIH"}
    assert dilih_dirs == {(dilih / "bin" / "vise").resolve()}


def test_macko_hustler_amd_subdir_resolves_and_launches_parent_play_cmd(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    env = {"LOCALAPPDATA": str(tmp_path / "local"), "APPDATA": str(tmp_path / "roaming")}
    root = tmp_path / "Hustler-AMD-Macko"
    amd_dir = root / "amd"
    _touch(root / "PLAY.cmd", "@echo off\r\n")
    _touch(amd_dir / "hustler-amd.exe")
    _touch(amd_dir / "hustler_game.dll")

    install = add_custom_runner(root)
    assert install.runner_dir == amd_dir.resolve()
    target = find_launch_target(install.runner_dir, install.runner_exe, launcher_dir=install.launcher_dir, env=env)
    assert target is not None
    assert target.path == (root / "PLAY.cmd").resolve()
    assert target.cwd == root.resolve()
    result, _spawned = _launch(install, env, tmp_path, monkeypatch)
    assert result["exe"] == "PLAY.cmd"
