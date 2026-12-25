from __future__ import annotations

import hashlib
import json
from pathlib import Path

import pytest

from vise_manager.models import RunnerError
from vise_manager.runners import (
    add_custom_runner,
    detect_runners,
    detect_script_hook_host,
    find_runner_exe,
    inspect_install,
    script_hook_guidance,
)


# ---------------------------------------------------------------------------
# detect_runners
# ---------------------------------------------------------------------------


def test_detect_bogdy_versions_prefers_selected(tmp_path: Path, make_runner) -> None:
    local = tmp_path / "local"
    roaming = tmp_path / "roaming"
    runner_a = make_runner("local/VIctoryBogdy/launcher/versions/1.0.1.0", version="0.9.8")
    runner_b = make_runner("local/VIctoryBogdy/launcher/versions/1.0.2.1", version="0.9.9")
    launcher = local / "VIctoryBogdy" / "launcher"
    config = launcher / "config.json"
    config.write_text(json.dumps({"selected": "1.0.1.0"}), encoding="utf-8")

    # Version folder with only a runner executable (VISE not yet installed).
    version_c = launcher / "versions" / "1.0.0.9"
    version_c.mkdir(parents=True)
    (version_c / "victory-amd.exe").write_bytes(b"MZ")

    # Unrelated folder is ignored.
    notes = launcher / "versions" / "notes"
    notes.mkdir()
    (notes / "readme.txt").write_text("not a runner", encoding="utf-8")

    installs = detect_runners(env={"LOCALAPPDATA": str(local), "APPDATA": str(roaming)})
    assert [install.id for install in installs] == [
        "bogdy-1.0.1.0",
        "bogdy-1.0.0.9",
        "bogdy-1.0.2.1",
    ]
    selected = installs[0]
    assert selected.launcher == "Bogdy"
    assert selected.label == "VIctory/Bogdy 1.0.1.0 (selected)"
    assert selected.runner_dir == runner_a.resolve()
    assert selected.runner_exe == (runner_a / "larp.exe").resolve()
    assert selected.launcher_dir == launcher.resolve()
    assert selected.detected_by == "bogdy-versions"
    assert selected.source_path == config
    assert selected.is_custom is False

    exe_only = installs[1]
    assert exe_only.launcher == "Bogdy"
    assert exe_only.label == "VIctory/Bogdy 1.0.0.9"
    assert exe_only.runner_exe == (version_c / "victory-amd.exe").resolve()
    assert exe_only.runner_dir == version_c.resolve()

    assert installs[2].runner_dir == runner_b.resolve()
    assert installs[2].label == "VIctory/Bogdy 1.0.2.1"


def test_detect_runners_missing_paths_and_malformed_bogdy_config(tmp_path: Path, make_runner) -> None:
    assert detect_runners(env={}) == []

    local = tmp_path / "local"
    roaming = tmp_path / "roaming"
    make_runner("local/VIctoryBogdy/launcher/versions/1.0.2.1")
    launcher = local / "VIctoryBogdy" / "launcher"
    config = launcher / "config.json"

    for text in (
        "{",
        "[]",
        json.dumps({"selected": "../escape"}),
        json.dumps({"selected": "1.0.2.1/../x"}),
        json.dumps({"selected": 42}),
        json.dumps({"selected": "missing-version"}),
    ):
        config.write_text(text, encoding="utf-8")
        installs = detect_runners(env={"LOCALAPPDATA": str(local), "APPDATA": str(roaming)})
        assert [install.id for install in installs] == ["bogdy-1.0.2.1"]
        assert "selected" not in installs[0].label

    assert detect_runners(env={"LOCALAPPDATA": "", "APPDATA": str(roaming)}) == []
    assert detect_runners(env={"LOCALAPPDATA": str(tmp_path / "nope"), "APPDATA": str(roaming)}) == []


def test_detect_vodka_from_config(tmp_path: Path, make_runner) -> None:
    local = tmp_path / "local"
    roaming = tmp_path / "roaming"
    runtime = make_runner("vodka_runtime", version="0.9.8")
    config = roaming / "app.skuza.vodka" / "launcher-config.json"
    config.parent.mkdir(parents=True)
    config.write_text(
        json.dumps({"paths": {"larpExe": str(runtime / "larp.exe")}}),
        encoding="utf-8-sig",
    )

    installs = detect_runners(env={"LOCALAPPDATA": str(local), "APPDATA": str(roaming)})
    assert len(installs) == 1
    install = installs[0]
    assert install.id == "vodka"
    assert install.launcher == "VODKA"
    assert install.label == "VODKA"
    assert install.runner_dir == runtime.resolve()
    assert install.runner_exe == (runtime / "larp.exe").resolve()
    assert install.launcher_dir == runtime.resolve()
    assert install.detected_by == "vodka-config"
    assert install.source_path == config
    assert install.is_custom is False


def test_detect_vodka_rejects_bad_config_and_scans_vodka_layout(tmp_path: Path, make_runner) -> None:
    local = tmp_path / "local"
    roaming = tmp_path / "roaming"
    config = roaming / "app.skuza.vodka" / "launcher-config.json"
    config.parent.mkdir(parents=True)
    runtime = make_runner("unused_runtime")

    bad_configs = [
        "{",
        "[]",
        json.dumps({"paths": {}}),
        json.dumps({"paths": {"larpExe": "vodka.exe"}}),
        json.dumps({"paths": {"larpExe": 42}}),
        json.dumps({"paths": {"larpExe": str(tmp_path / "missing" / "vodka.exe")}}),
        json.dumps({"paths": {"larpExe": str(runtime / "vodka-launcher.exe")}}),
    ]
    for text in bad_configs:
        config.write_text(text, encoding="utf-8")
        assert detect_runners(env={"LOCALAPPDATA": str(local), "APPDATA": str(roaming)}) == []

    # Sibling vodka*.exe-style layout under %LOCALAPPDATA%\Programs without config.
    launcher_dir = local / "Programs" / "VODKA Launcher"
    launcher_dir.mkdir(parents=True)
    (launcher_dir / "vodka.exe").write_bytes(b"MZ")
    (launcher_dir / "xinput1_4.dll").write_bytes(b"MZ")

    installs = detect_runners(env={"LOCALAPPDATA": str(local), "APPDATA": str(roaming)})
    assert [install.id for install in installs] == ["vodka"]
    assert installs[0].runner_dir == launcher_dir.resolve()
    assert installs[0].runner_exe == (launcher_dir / "vodka.exe").resolve()
    assert installs[0].detected_by == "vodka-config"


def test_detect_vodka_config_with_sibling_vodka_exe(tmp_path: Path, make_runner) -> None:
    local = tmp_path / "local"
    roaming = tmp_path / "roaming"
    runtime = make_runner("runtime", version="0.9.8")
    (runtime / "larp.exe").unlink()
    (runtime / "vodka-custom.exe").write_bytes(b"MZ")
    config = roaming / "app.skuza.vodka" / "launcher-config.json"
    config.parent.mkdir(parents=True)
    # The configured executable is stale/missing, but the folder has a sibling vodka*.exe.
    config.write_text(
        json.dumps({"paths": {"larpExe": str(runtime / "vodka.exe")}}),
        encoding="utf-8",
    )

    installs = detect_runners(env={"LOCALAPPDATA": str(local), "APPDATA": str(roaming)})
    assert [install.id for install in installs] == ["vodka"]
    assert installs[0].runner_dir == runtime.resolve()
    assert installs[0].runner_exe == (runtime / "vodka-custom.exe").resolve()


def test_detect_revictory_scans_plausible_roots(tmp_path: Path, make_runner) -> None:
    local = tmp_path / "local"
    roaming = tmp_path / "roaming"
    runner = make_runner("local/ReVictory/bin", version="0.9.8")
    other = make_runner("roaming/victory", version="0.9.8")

    installs = detect_runners(env={"LOCALAPPDATA": str(local), "APPDATA": str(roaming)})
    assert [install.launcher for install in installs] == ["ReVictory", "ReVictory"]
    assert installs[0].id == "revictory"
    assert installs[0].detected_by == "revictory"
    assert installs[0].runner_dir == runner.resolve()
    assert installs[0].source_path == (local / "ReVictory").resolve()
    assert installs[0].label.startswith("ReVictory")
    assert installs[1].id.startswith("revictory-")
    assert installs[1].runner_dir == other.resolve()


def test_detect_revictory_finds_victory_executable_only(tmp_path: Path) -> None:
    local = tmp_path / "local"
    root = local / "VIctory"
    root.mkdir(parents=True)
    (root / "ReVIctory.exe").write_bytes(b"MZ")
    (root / "VIctory-Bogdy-Launcher.exe").write_bytes(b"MZ")

    installs = detect_runners(env={"LOCALAPPDATA": str(local), "APPDATA": str(tmp_path / "roaming")})
    assert len(installs) == 1
    assert installs[0].launcher == "ReVictory"
    assert installs[0].runner_dir == root.resolve()
    assert installs[0].runner_exe == (root / "ReVIctory.exe").resolve()


def test_detect_runners_order_and_dedupe(tmp_path: Path, make_runner) -> None:
    local = tmp_path / "local"
    roaming = tmp_path / "roaming"
    make_runner("local/VIctoryBogdy/launcher/versions/1.0.2.1", version="0.9.8")
    runner = make_runner("local/Victory/bin", version="0.9.8")
    config = roaming / "app.skuza.vodka" / "launcher-config.json"
    config.parent.mkdir(parents=True)
    config.write_text(
        json.dumps({"paths": {"larpExe": str(runner / "larp.exe")}}),
        encoding="utf-8",
    )

    installs = detect_runners(env={"LOCALAPPDATA": str(local), "APPDATA": str(roaming)})
    assert [install.id for install in installs] == ["bogdy-1.0.2.1", "vodka"]
    assert [install.launcher for install in installs] == ["Bogdy", "VODKA"]
    # ReVictory scan found the same directory but it was deduplicated.
    assert len({install.runner_dir for install in installs}) == 2


def test_detect_runners_defaults_to_os_environ(tmp_path: Path, make_runner, monkeypatch) -> None:
    local = tmp_path / "local"
    roaming = tmp_path / "roaming"
    make_runner("local/VIctoryBogdy/launcher/versions/1.0.2.1")
    monkeypatch.setenv("LOCALAPPDATA", str(local))
    monkeypatch.setenv("APPDATA", str(roaming))

    installs = detect_runners()
    assert [install.id for install in installs] == ["bogdy-1.0.2.1"]


# ---------------------------------------------------------------------------
# find_runner_exe
# ---------------------------------------------------------------------------


def test_find_runner_exe_patterns_and_fallbacks(tmp_path: Path) -> None:
    assert find_runner_exe(tmp_path / "missing") is None

    empty = tmp_path / "empty"
    empty.mkdir()
    assert find_runner_exe(empty) is None

    folder = tmp_path / "runner"
    folder.mkdir()
    (folder / "VODKA-Setup.exe").write_bytes(b"MZ")
    (folder / "vodka-launcher.exe").write_bytes(b"MZ")
    assert find_runner_exe(folder) is None
    (folder / "vodka.exe").write_bytes(b"MZ")
    found = find_runner_exe(folder)
    assert found is not None and found.name == "vodka.exe"

    known_wins = tmp_path / "known"
    known_wins.mkdir()
    (known_wins / "aaa.exe").write_bytes(b"MZ")
    (known_wins / "larp.exe").write_bytes(b"MZ")
    found = find_runner_exe(known_wins)
    assert found is not None and found.name == "larp.exe"

    single = tmp_path / "single"
    single.mkdir()
    (single / "mystery-runner.exe").write_bytes(b"MZ")
    found = find_runner_exe(single)
    assert found is not None and found.name == "mystery-runner.exe"

    ambiguous = tmp_path / "ambiguous"
    ambiguous.mkdir()
    (ambiguous / "one.exe").write_bytes(b"MZ")
    (ambiguous / "two.exe").write_bytes(b"MZ")
    assert find_runner_exe(ambiguous) is None


# ---------------------------------------------------------------------------
# inspect_install
# ---------------------------------------------------------------------------


def test_inspect_install_counts_and_manifest(tmp_path: Path, make_runner) -> None:
    runner = make_runner(
        "runner",
        version="0.9.8",
        abi="1.7",
        target_build="1.0.2.1",
        platform="windows-x64",
        extra_files={
            "plugins/custom.asi": b"x",
            "plugins/.disabled/off.asi": b"x",
            "scripts/.disabled/off.luau": "print('off')\n",
            "scripts/lib/mod.luau": "return {}\n",
            "scripts/notes.txt": "x",
        },
    )

    bundle = inspect_install(runner)
    assert bundle.version == "0.9.8"
    assert bundle.abi == "1.7"
    assert bundle.target_build == "1.0.2.1"
    assert bundle.platform == "windows-x64"
    assert bundle.manifest["schema"] == "vise.bundle_manifest.v1"
    assert bundle.enabled is True
    assert bundle.has_ini is True
    assert bundle.has_log is True
    assert bundle.plugin_count == 4  # 3 fixture plugins + custom.asi
    assert bundle.disabled_plugin_count == 1
    assert bundle.script_count == 1  # scripts/lib is not top-level
    assert bundle.disabled_script_count == 1
    assert bundle.error is None


def test_inspect_install_disabled_and_missing_manifest(tmp_path: Path, make_runner) -> None:
    runner = make_runner("runner", enabled=False, with_ini=False, with_log=False)
    (runner / "vise-bundle.json").unlink()

    bundle = inspect_install(runner)
    assert bundle.enabled is False
    assert bundle.has_ini is False
    assert bundle.has_log is False
    assert bundle.version is None
    assert bundle.abi is None
    assert bundle.target_build is None
    assert bundle.platform is None
    assert bundle.manifest == {}
    assert bundle.plugin_count == 3
    assert bundle.error is not None
    assert "vise-bundle.json" in bundle.error


@pytest.mark.parametrize(
    "content",
    [
        "{",
        "[]",
        json.dumps({"schema": "wrong.schema", "version": "1.0.0"}),
        json.dumps({"version": "1.0.0"}),
    ],
)
def test_inspect_install_invalid_manifest_never_raises(tmp_path: Path, content: str) -> None:
    runner = tmp_path / "runner"
    runner.mkdir()
    (runner / "vise-bundle.json").write_text(content, encoding="utf-8")

    bundle = inspect_install(runner)
    assert bundle.error
    assert bundle.version is None
    assert bundle.abi is None
    assert bundle.target_build is None
    assert bundle.platform is None
    assert bundle.manifest == {}


def test_inspect_install_missing_dir(tmp_path: Path) -> None:
    bundle = inspect_install(tmp_path / "does-not-exist")
    assert bundle.enabled is False
    assert bundle.plugin_count == 0
    assert bundle.script_count == 0
    assert bundle.error is not None


# ---------------------------------------------------------------------------
# add_custom_runner
# ---------------------------------------------------------------------------


def test_add_custom_runner_folder_exe_and_stable_id(tmp_path: Path, make_runner) -> None:
    runner = make_runner("my-runner", version="0.9.8")
    expected_id = "custom-" + hashlib.sha1(str(runner.resolve()).encode("utf-8")).hexdigest()[:8]

    install = add_custom_runner(runner)
    assert install.is_custom is True
    assert install.launcher == "Custom"
    assert install.detected_by == "custom"
    assert install.id == expected_id
    assert install.runner_dir == runner.resolve()
    assert install.launcher_dir == runner.resolve()
    assert install.runner_exe == (runner / "larp.exe").resolve()
    assert install.source_path == runner.resolve()

    again = add_custom_runner(str(runner))
    assert again.id == expected_id

    via_exe = add_custom_runner(runner / "larp.exe")
    assert via_exe.id == expected_id
    assert via_exe.runner_dir == runner.resolve()
    assert via_exe.source_path == (runner / "larp.exe").resolve()


@pytest.mark.parametrize("subdir", [("bin",), ("target", "release"), ("target", "diag"), ("engine",)])
def test_add_custom_runner_resolves_obvious_subfolders(tmp_path: Path, make_runner, subdir) -> None:
    root = tmp_path / "external"
    runner = make_runner("/".join(("external", *subdir)), version="0.9.8")
    (root / "README.txt").write_text("wrapper folder", encoding="utf-8")

    install = add_custom_runner(root)
    assert install.runner_dir == runner.resolve()
    assert install.launcher_dir == root.resolve()
    assert install.is_custom is True
    assert install.id.startswith("custom-")
    assert len(install.id) == len("custom-") + 8


@pytest.mark.parametrize(
    "files",
    [
        {"xinput1_4.dll": b"MZ"},
        {"xinput1_4.dll.off": b"MZ"},
        {"vise_core.dll": b"MZ"},
        {"vise-bundle.json": b"{}"},
        {"larp.exe": b"MZ"},
    ],
)
def test_add_custom_runner_accepts_runner_markers(tmp_path: Path, files) -> None:
    runner = tmp_path / "marker-runner"
    runner.mkdir()
    for name, content in files.items():
        (runner / name).write_bytes(content)

    install = add_custom_runner(runner)
    assert install.runner_dir == runner.resolve()
    assert install.launcher == "Custom"


def test_add_custom_runner_validation_errors(tmp_path: Path) -> None:
    with pytest.raises(RunnerError):
        add_custom_runner(tmp_path / "missing")

    empty = tmp_path / "empty"
    empty.mkdir()
    with pytest.raises(RunnerError):
        add_custom_runner(empty)

    text_file = tmp_path / "notes.txt"
    text_file.write_text("hello", encoding="utf-8")
    with pytest.raises(RunnerError):
        add_custom_runner(text_file)

    with pytest.raises(RunnerError):
        add_custom_runner("")


def test_detect_native_mode_runners_and_vodka_snake_case(tmp_path: Path) -> None:
    local = tmp_path / "local"
    roaming = tmp_path / "roaming"
    darner_native = local / "Darner" / "native"
    darner_native.mkdir(parents=True)
    (darner_native / "darner.exe").write_bytes(b"MZ")
    (darner_native / "darner_native.dll").write_bytes(b"MZ")

    lsn_bin = local / "LarpSandwich_Native" / "bin"
    lsn_bin.mkdir(parents=True)
    (lsn_bin / "hustler.exe").write_bytes(b"MZ")
    (lsn_bin / "hustler_game.dll").write_bytes(b"MZ")

    vodka_dir = tmp_path / "vodka_bin"
    vodka_dir.mkdir()
    (vodka_dir / "vodka.exe").write_bytes(b"MZ")
    cfg = roaming / "app.skuza.vodka" / "launcher-config.json"
    cfg.parent.mkdir(parents=True)
    cfg.write_text(json.dumps({"paths": {"larp_exe": str(vodka_dir / "vodka.exe")}}), encoding="utf-8")

    found = detect_runners({"LOCALAPPDATA": str(local), "APPDATA": str(roaming)})
    by_dir = {item.runner_dir: item for item in found}
    assert vodka_dir.resolve() in by_dir
    assert darner_native.resolve() in by_dir
    assert "Native mode" in by_dir[darner_native.resolve()].label
    assert lsn_bin.resolve() in by_dir
    assert "Native mode" in by_dir[lsn_bin.resolve()].label

    # Custom runner resolution also descends into native/ subfolder.
    custom_root = tmp_path / "MyDarner"
    (custom_root / "native").mkdir(parents=True)
    (custom_root / "native" / "darner.exe").write_bytes(b"MZ")
    (custom_root / "native" / "darner_native.dll").write_bytes(b"MZ")
    custom = add_custom_runner(custom_root)
    assert custom.runner_dir == (custom_root / "native").resolve()
    assert "Native mode" in custom.label


def test_inspect_install_accepts_legacy_runner_bundle_schema(tmp_path: Path) -> None:
    runner = tmp_path / "bogdy-legacy"
    runner.mkdir()
    (runner / "xinput1_4.dll").write_bytes(b"MZ")
    (runner / "vise-bundle.json").write_text(
        json.dumps({"schema": "vise.runner_bundle.v1", "version": "0.9.8"}),
        encoding="utf-8",
    )
    bundle = inspect_install(runner)
    assert bundle.error is None
    assert bundle.version == "0.9.8"
    assert bundle.enabled is True


@pytest.mark.parametrize(
    ("release", "exe", "launcher"),
    [
        ("CoinTosser", "CoinTosser.exe", "Hustler"),
        ("Hustler", "Hustler.exe", "Hustler"),
        ("LarpSandwich", "LarpSandwich.exe", "LarpSandwich"),
        ("LMB", "LMB-64.exe", "LMB"),
        ("LarpMoreBetter", "LarpMoreBetter.exe", "LMB"),
        ("CNF-KittyGasm", "CNF-KittyGasm.exe", "KittyGasm"),
        ("CNF", "CNF - Inevitable Build.exe", "CNF"),
        ("Inevitable", "Inevitable.exe", "Inevitable"),
        ("Fidelity-Hustler", "Fidelity-Hustler.exe", "Fidelity-Hustler"),
        ("PengVIn", "PengVIn.exe", "PengVIn"),
    ],
)
def test_detect_windows_release(tmp_path: Path, release: str, exe: str, launcher: str) -> None:
    local = tmp_path / "Local"
    folder = local / (release + "-release") / "bin"
    folder.mkdir(parents=True)
    (folder / exe).touch()
    (folder / "utility.exe").touch()
    assert add_custom_runner(folder.parent).runner_dir == folder.resolve()
    (found,) = detect_runners({"LOCALAPPDATA": str(local)})
    assert found.runner_dir == folder.resolve()
    assert found.runner_exe == folder / exe
    assert found.launcher == launcher


@pytest.mark.parametrize("marker", ["xinput1_4.dll", "hustler_game.dll"])
def test_detect_hustler_native_markers(tmp_path: Path, marker: str) -> None:
    local = tmp_path / "Local"
    child = local / "Hustler-release" / "bin"
    child.mkdir(parents=True)
    (child.parent / "PLAY.cmd").touch()
    (child / marker).touch()
    assert add_custom_runner(child.parent).runner_dir == child.resolve()
    (found,) = detect_runners({"LOCALAPPDATA": str(local)})
    assert found.runner_dir == child.resolve()
    assert found.launcher == "Hustler Native"
    assert found.runner_exe is None


def test_detect_game_process_after_larp_picker(tmp_path: Path) -> None:
    picker = tmp_path / "Larp" / "larp-launcher.exe"
    picker.parent.mkdir()
    picker.touch()
    env = {"LOCALAPPDATA": str(tmp_path)}
    assert detect_runners(env) == []
    with pytest.raises(RunnerError):
        add_custom_runner(picker.parent)
    child = picker.parent / "bin"
    child.mkdir()
    (child / "larp.exe").touch()
    assert add_custom_runner(picker.parent).runner_dir == child.resolve()
    assert [entry.runner_dir for entry in detect_runners(env)] == [child.resolve()]


def test_detect_bogdy_before_standalone_runners(tmp_path: Path) -> None:
    local = tmp_path / "Local"
    version = local / "VIctoryBogdy" / "launcher" / "versions" / "v3.0.0"
    downloads = tmp_path / "Downloads"
    standalone = local / "Hustler-release" / "bin"
    for directory in (version, downloads, standalone):
        directory.mkdir(parents=True)
    (version / "victory.exe").touch()
    (downloads / "victory.exe").touch()
    (standalone / "Hustler.exe").touch()
    assert [entry.runner_dir for entry in detect_runners({"LOCALAPPDATA": str(local)})] == [
        version.resolve(), standalone.resolve(),
    ]


def test_proxy_detection_skips_kelvaroq_and_linux_elf(tmp_path: Path) -> None:
    kelvaroq = tmp_path / "Kelvaroq"
    kelvaroq.mkdir()
    (kelvaroq / "Kelvaroq.exe").touch()
    assert detect_script_hook_host(kelvaroq) == "Kelvaroq"
    with pytest.raises(RunnerError) as exc_kelvaroq:
        add_custom_runner(kelvaroq)
    assert "Kelvaroq" in str(exc_kelvaroq.value)
    assert "kelvaroq_on_title_mapped" in str(exc_kelvaroq.value)
    assert "xinput1_4.dll" in str(exc_kelvaroq.value)

    hook = tmp_path / "LarpHooks"
    hook.mkdir()
    (hook / "vise_kelvaroq_hook.dll").touch()
    (hook / "vise_core.dll").touch()
    (hook / "utility.exe").touch()
    assert detect_script_hook_host(hook) == "Kelvaroq / Coroq"
    assert find_runner_exe(hook) is None
    with pytest.raises(RunnerError) as exc_hook:
        add_custom_runner(hook)
    assert "vise_kelvaroq_hook.dll" in str(exc_hook.value)
    assert "Coroq" in str(exc_hook.value)

    linux = tmp_path / "PengVIn-Linux"
    linux.mkdir()
    (linux / "nativ64").write_bytes(b"\x7fELF")
    assert detect_runners({"LOCALAPPDATA": str(tmp_path)}) == []


def test_coroq_recognized_as_script_hook_host_and_skipped_for_xinput(tmp_path: Path) -> None:
    local = tmp_path / "Local"
    roaming = tmp_path / "Roaming"

    # Standard Program Files / portable Coroq install layout (Coroq 1.5.1).
    coroq_prog = tmp_path / "Program Files" / "Coroq"
    coroq_prog.mkdir(parents=True)
    for name in ("Coroq.exe", "coroq-cli.exe", "coroq-desktop.exe", "coroq_simd.dll", "utility.exe"):
        (coroq_prog / name).write_bytes(b"MZ")

    # Coroq portable / CLI-only folder and wrapper bin/ layout under LOCALAPPDATA.
    coroq_cli_dir = local / "Programs" / "Coroq"
    coroq_cli_dir.mkdir(parents=True)
    (coroq_cli_dir / "coroq-cli.exe").write_bytes(b"MZ")
    (coroq_cli_dir / "utility.exe").write_bytes(b"MZ")

    coroq_release = local / "Coroq-release" / "bin"
    coroq_release.mkdir(parents=True)
    (coroq_release / "Coroq.exe").write_bytes(b"MZ")
    (coroq_release / "utility.exe").write_bytes(b"MZ")

    # Coroq user-data directories (%LOCALAPPDATA%\Coroq\mods and %APPDATA%\Coroq\settings).
    coroq_local_data = local / "Coroq"
    (coroq_local_data / "mods").mkdir(parents=True)
    coroq_roaming_data = roaming / "Coroq"
    (coroq_roaming_data / "settings").mkdir(parents=True)

    # Even a Coroq folder nested inside a known launcher root must be skipped.
    nested_coroq = local / "AmericasLauncher" / "sources" / "Coroq" / "bin"
    nested_coroq.mkdir(parents=True)
    (nested_coroq / "Coroq.exe").write_bytes(b"MZ")
    (nested_coroq / "coroq_simd.dll").write_bytes(b"MZ")

    # Standard proxy runner next door is still detected normally.
    hustler_bin = local / "Hustler-release" / "bin"
    hustler_bin.mkdir(parents=True)
    (hustler_bin / "Hustler.exe").write_bytes(b"MZ")

    for target in (
        coroq_prog,
        coroq_prog / "Coroq.exe",
        coroq_prog / "coroq-cli.exe",
        coroq_prog / "coroq_simd.dll",
        coroq_cli_dir,
        coroq_release.parent,
        coroq_local_data,
        coroq_local_data / "mods",
        coroq_roaming_data,
        coroq_roaming_data / "settings",
    ):
        assert detect_script_hook_host(target) == "Coroq", f"expected Coroq for {target}"
        with pytest.raises(RunnerError) as exc_info:
            add_custom_runner(target)
        message = str(exc_info.value)
        assert "Coroq" in message
        assert "xinput1_4.dll" in message
        assert "coroq_on_title_mapped" in message
        assert "vise_kelvaroq_hook.dll" in message
        assert "Mods" in message

    assert detect_script_hook_host(hustler_bin) is None
    assert find_runner_exe(coroq_prog) is None
    assert find_runner_exe(coroq_cli_dir) is None
    assert find_runner_exe(coroq_release) is None
    assert "Add a mod" in script_hook_guidance("Coroq")

    detected = detect_runners({"LOCALAPPDATA": str(local), "APPDATA": str(roaming)})
    assert [entry.runner_dir for entry in detected] == [hustler_bin.resolve()]
    assert [entry.launcher for entry in detected] == ["Hustler"]


def test_local_vodka_config_redirect(tmp_path: Path) -> None:
    exe = tmp_path / "custom" / "vodka.exe"
    exe.parent.mkdir()
    exe.touch()
    local = tmp_path / "Local"
    config = local / "VODKA" / "launcher-config.json"
    config.parent.mkdir(parents=True)
    config.write_text(json.dumps({"paths": {"larp_exe": str(exe)}}), encoding="utf-8")
    found = detect_runners({"LOCALAPPDATA": str(local)})
    assert [entry.runner_dir for entry in found] == [exe.parent.resolve()]


def test_detect_fresh_native_builds_without_xinput_and_skip_shadermaker(tmp_path: Path) -> None:
    from vise_manager.runners import find_native_launcher, is_native_mode_dir, read_game_dir_txt

    local = tmp_path / "Local"

    # Fresh LarpSandwich_Native (START.cmd + MAKE.cmd, bin/ has shadermaker.exe + render.pack, no xinput1_4.dll yet)
    lsn_root = local / "LarpSandwich_Native"
    lsn_bin = lsn_root / "bin"
    lsn_bin.mkdir(parents=True)
    (lsn_root / "START.cmd").write_text("@echo off\r\n", encoding="utf-8")
    (lsn_root / "MAKE.cmd").write_text("@echo off\r\n", encoding="utf-8")
    (lsn_root / "game-dir.txt").write_text('  "D:\\Games\\GTA6"  \r\n', encoding="utf-8")
    (lsn_bin / "shadermaker.exe").write_bytes(b"MZ")
    (lsn_bin / "render.pack").write_bytes(b"PACK")

    # Fresh CoinTosser (PLAY.cmd, bin/ only has shadermaker.exe before larp.exe is compiled)
    ct_root = local / "CoinTosser"
    ct_bin = ct_root / "bin"
    ct_bin.mkdir(parents=True)
    (ct_root / "PLAY.cmd").write_text("@echo off\r\n", encoding="utf-8")
    (ct_bin / "shadermaker.exe").write_bytes(b"MZ")

    # Raw game data folder with bin/ must NOT be flagged as native mode
    raw_game = tmp_path / "RawGTA6"
    (raw_game / "bin").mkdir(parents=True)
    (raw_game / "game_scarlett_master.exe").write_bytes(b"MZ")
    (raw_game / "PLAY.cmd").write_text("@echo off\r\n", encoding="utf-8")
    assert is_native_mode_dir(raw_game / "bin") is False

    assert is_native_mode_dir(lsn_bin) is True
    assert is_native_mode_dir(ct_bin) is True
    assert find_runner_exe(lsn_bin) is None
    assert find_runner_exe(ct_bin) is None
    assert find_native_launcher(lsn_bin) == (lsn_root / "START.cmd").resolve()
    assert find_native_launcher(ct_bin) == (ct_root / "PLAY.cmd").resolve()
    assert read_game_dir_txt(lsn_bin) == Path(r"D:\Games\GTA6")

    # Custom folder resolution descends into bin/ for both fresh native installs
    assert add_custom_runner(lsn_root).runner_dir == lsn_bin.resolve()
    assert add_custom_runner(ct_root).runner_dir == ct_bin.resolve()

    found = {entry.runner_dir: entry for entry in detect_runners({"LOCALAPPDATA": str(local)})}
    assert lsn_bin.resolve() in found
    assert found[lsn_bin.resolve()].launcher == "LarpSandwich Native"
    assert ct_bin.resolve() in found
    assert found[ct_bin.resolve()].launcher == "Hustler Native"
