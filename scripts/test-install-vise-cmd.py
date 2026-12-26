#!/usr/bin/env python3
"""End-to-end tests for Install-VISE.cmd upgrade and uninstall (Windows only)."""

from __future__ import annotations

import hashlib
import http.server
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

INSTALLER = Path(__file__).resolve().parent / "Install-VISE.cmd"
MANAGE = INSTALLER.with_name("vise-manage.py")

_spec = importlib.util.spec_from_file_location("test_vise_manage", MANAGE.with_name("test-vise-manage.py"))
_manage_tests = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_manage_tests)


@unittest.skipUnless(os.name == "nt", "Install-VISE.cmd runs only on Windows")
class InstallViseCmdTests(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        env = patch.dict(os.environ, APPDATA=str(self.root / "roaming"), LOCALAPPDATA=str(self.root / "local"))
        env.start()
        self.addCleanup(env.stop)
        self.bundle = self.root / "bundle"
        self.runner = self.root / "runner"
        self.runner.mkdir()
        (self.runner / "larp.exe").write_bytes(b"stub")

    def make_bundle(self, version: str) -> None:
        if self.bundle.exists():
            shutil.rmtree(self.bundle)
        files = {
            "xinput1_4.dll": f"proxy {version}",
            "vise_core.dll": f"core {version}",
            "plugins/vise-menu.asi": f"menu {version}",
            "scripts/mymod.luau": f"-- mymod {version}",
            "scripts/lib/util.luau": f"-- util {version}",
            "scripts/examples/reminder.luau": f"-- reminder {version}",
        }
        for rel, text in files.items():
            path = self.bundle / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(text.encode())
        shutil.copy(INSTALLER, self.bundle / INSTALLER.name)

    def run_installer(self, verb: str, expected: int = 0, *options: str) -> str:
        res = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name), verb, str(self.runner), *options],
            capture_output=True,
            stdin=subprocess.DEVNULL,
            timeout=120,
        )
        output = (res.stdout + res.stderr).decode("utf-8", "replace")
        self.assertEqual(res.returncode, expected, output)
        return output

    def test_upgrade_replaces_readonly_managed_files_only(self) -> None:
        self.make_bundle("1")
        self.run_installer("/install")
        managed = self.runner / "vise_core.dll"
        plugin = self.runner / "plugins" / "vise-menu.asi"
        unrelated = self.runner / "user-save.dat"
        unrelated.write_bytes(b"save")
        for file in (managed, plugin, unrelated):
            file.chmod(0o444)
            self.addCleanup(lambda path=file: path.chmod(0o666) if path.exists() else None)
        self.make_bundle("2")
        self.run_installer("/install")
        self.assertEqual(managed.read_bytes(), b"core 2")
        self.assertEqual(plugin.read_bytes(), b"menu 2")
        self.assertTrue(managed.stat().st_mode & 0o200)
        self.assertTrue(plugin.stat().st_mode & 0o200)
        self.assertFalse(unrelated.stat().st_mode & 0o200)
        self.assertEqual(unrelated.read_bytes(), b"save")

    def test_permission_error_names_destination_and_explains_recovery(self) -> None:
        self.make_bundle("1")
        blocked = self.runner / "vise_core.dll"
        blocked.mkdir()
        output = self.run_installer("/install", 1)
        self.assertIn(str(blocked), output)
        self.assertIn("Destination is a directory", output)
        self.assertIn("Read-only", output)
        self.assertIn("Controlled Folder Access", output)
        self.assertIn("Close the runner", output)
        self.assertFalse((self.runner / "xinput1_4.dll").exists())

    def test_auto_detection_lists_americas_launcher_runner_patterns(self) -> None:
        self.make_bundle("1")
        sources = self.root / "local" / "AmericasLauncher" / "sources"
        releases = []
        for prefix in ("larp", "scarlett", "thanos", "kittygasm", "dilih", "jaxe",
                       "vodka", "gimzzy", "minixs", "darner", "victory", "oceandrive"):
            release = sources / prefix / "target" / "release"
            release.mkdir(parents=True)
            (release / f"{prefix.upper()}-custom.exe").touch()
            releases.append(release)

        # Select a raw folder first and then paste a detected target at the retry prompt.
        raw = self.root / "raw"
        raw.mkdir()
        (raw / "game_scarlett_master.exe").touch()
        result = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name)],
            env=dict(os.environ, LOCALAPPDATA=str(self.root / "local")),
            input=f"1\n{raw}\n{releases[0]}\n\n\n0\n",
            text=True,
            capture_output=True,
            timeout=120,
        )
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, output)
        for release in releases:
            self.assertIn(str(release), output)
        self.assertIn("Raw GTA VI game data folder selected", output)
        self.assertIn("[Y/n] Install built-in trainer menu", output)
        self.assertTrue((releases[0] / "plugins" / "vise-menu.asi").is_file())
        self.assertFalse((raw / "xinput1_4.dll").exists())

    def test_auto_detection_finds_packaged_forks_and_launcher_runtimes(self) -> None:
        self.make_bundle("1")
        local = self.root / "local"
        roaming = self.root / "roaming"
        workspace = self.root / "custom workspace"
        locations = {
            local / "Aura" / "engine": "aura.exe",
            local / "Ignition" / "Aura" / "bin": "AURA.exe",
            local / "Ignition" / "DILIH" / "bin": "dilih.exe",
            roaming / "Ignition" / "Jaxe" / "bin": "jaxe.exe",
            local / "XSEmu" / "runners" / "clancy" / "bin": "clancy.exe",
            local / "VILauncher" / "target" / "sousa" / "release": "sousa.exe",
            workspace / "target" / "custom" / "release": "darner.exe",
            local / "ViceLauncher" / "ports" / "minixs" / "app" / "bin": "MiniXS.exe",
            local / "MiniVI-Launcher" / "builds" / "v1": "MiniVI.exe",
            local / "LarpLauncher" / "DILIH-1.3.1" / "bin": "larp.exe",
            local / "Programs" / "VODKA Launcher": "vodka.exe",
            local / "Programs" / "ReVIve" / "runtime": "revive-runtime.exe",
            local / "Ravana" / "target" / "dist": "ravana.exe",
            local / "JustCity": "JustCity.exe",
            local / "AmericasLauncher" / "sources" / "SandBar" / "target" /
            "x86_64-pc-windows-msvc" / "release": "victory.exe",
        }
        for folder, name in locations.items():
            folder.mkdir(parents=True)
            (folder / name).touch()
        (local / "Programs" / "VODKA Launcher" / "vodka-launcher.exe").touch()
        (local / "Programs" / "ReVIve" / "revive.exe").touch()
        (local / "JustCity" / "game_scarlett_master.exe").touch()
        settings = roaming / "VILauncher" / "settings.json"
        settings.parent.mkdir()
        settings.write_text(json.dumps({"install_dir": str(workspace)}), encoding="utf-8")
        result = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name)],
            env=dict(os.environ, LOCALAPPDATA=str(local), APPDATA=str(roaming)),
            input=f"1\n{local / 'Aura'}\n\n\n0\n",
            text=True,
            capture_output=True,
            timeout=120,
        )
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, output)
        for folder, name in locations.items():
            self.assertIn(f"] {folder}  [{name}]", output)
        self.assertTrue((local / "Aura" / "engine" / "xinput1_4.dll").is_file())
        self.assertFalse((local / "Aura" / "xinput1_4.dll").exists())

    def test_native_mode_runners_detected_and_installed(self) -> None:
        self.make_bundle("1")
        local = self.root / "local"
        roaming = self.root / "roaming"
        darner_root = self.root / "Darner"
        darner_native = darner_root / "native"
        darner_native.mkdir(parents=True)
        (darner_root / "darner.exe").touch()
        (darner_native / "darner.exe").touch()
        (darner_native / "darner_native.dll").touch()

        lsn_root = self.root / "LarpSandwich_Native"
        lsn_bin = lsn_root / "bin"
        lsn_bin.mkdir(parents=True)
        (lsn_root / "game-dir.txt").write_text(r"D:\Games\GTA VI", encoding="utf-8")
        (lsn_bin / "hustler.exe").touch()
        (lsn_bin / "hustler_game.dll").touch()

        def run_for(target: Path) -> subprocess.CompletedProcess[str]:
            return subprocess.run(
                ["cmd.exe", "/c", str(self.bundle / INSTALLER.name), "/install", str(target)],
                capture_output=True,
                stdin=subprocess.DEVNULL,
                text=True,
                timeout=120,
            )

        for stem in ("CoinTosser", "LMB", "Coroq", "CNF - Inevitable Build"):
            child = self.root / stem / "bin"
            child.mkdir(parents=True)
            (child / (stem + ".exe")).touch()
            result = run_for(child.parent)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertTrue((child / "xinput1_4.dll").is_file())
            if stem.startswith("CNF"):
                self.assertIn("amdxc64 stack overflow", result.stdout)

        marker_bin = self.root / "Hustler-release" / "bin"
        marker_bin.mkdir(parents=True)
        (marker_bin.parent / "PLAY.cmd").touch()
        (marker_bin / "hustler_game.dll").touch()
        result = run_for(marker_bin.parent)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue((marker_bin / "xinput1_4.dll").is_file())
        self.assertFalse((marker_bin.parent / "xinput1_4.dll").exists())

        # Fresh LarpSandwich_Native (START.cmd + MAKE.cmd, bin/ has only shadermaker.exe before larp.exe is built)
        fresh_lsn = self.root / "LarpSandwich_Fresh" / "bin"
        fresh_lsn.mkdir(parents=True)
        (fresh_lsn.parent / "START.cmd").write_text("@echo off\r\n", encoding="utf-8")
        (fresh_lsn.parent / "MAKE.cmd").write_text("@echo off\r\n", encoding="utf-8")
        (fresh_lsn / "shadermaker.exe").touch()
        r_fresh_lsn = run_for(fresh_lsn.parent)
        self.assertEqual(r_fresh_lsn.returncode, 0, r_fresh_lsn.stdout + r_fresh_lsn.stderr)
        self.assertTrue((fresh_lsn / "xinput1_4.dll").is_file())
        self.assertFalse((fresh_lsn.parent / "xinput1_4.dll").exists())

        # Explicit install into pure native-mode package redirects into bin\ (hustler.exe)
        r_lsn = run_for(lsn_root)
        self.assertEqual(r_lsn.returncode, 0, r_lsn.stdout + r_lsn.stderr)
        self.assertTrue((lsn_bin / "xinput1_4.dll").is_file())

        # Explicit install into Darner root keeps standard install AND prints native-mode hint
        r_darner = run_for(darner_root)
        out_darner = r_darner.stdout + r_darner.stderr
        self.assertEqual(r_darner.returncode, 0, out_darner)
        self.assertTrue((darner_root / "xinput1_4.dll").is_file())
        self.assertIn("Native-mode runtime also found", out_darner)

        # Explicit install into Darner\native succeeds cleanly
        r_native = run_for(darner_native)
        self.assertEqual(r_native.returncode, 0, r_native.stdout + r_native.stderr)
        self.assertTrue((darner_native / "xinput1_4.dll").is_file())

        # Auto-detection labels Darner\native as Native mode
        darner_app = local / "Darner"
        (darner_app / "native").mkdir(parents=True)
        (darner_app / "darner.exe").touch()
        (darner_app / "native" / "darner.exe").touch()
        (darner_app / "native" / "darner_native.dll").touch()
        res = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name)],
            env=dict(os.environ, LOCALAPPDATA=str(local), APPDATA=str(roaming)),
            input="1\n0\n0\n",
            text=True,
            capture_output=True,
            timeout=120,
        )
        out = res.stdout + res.stderr
        self.assertEqual(res.returncode, 0, out)
        self.assertIn(f"] {darner_app / 'native'}  [darner.exe | Native mode]", out)

    def test_unknown_fork_discovery_requires_a_runner_layout(self) -> None:
        self.make_bundle("1")
        (self.runner / "larp.exe").unlink()
        custom = self.root / "External"
        launcher = self.root / "local" / "AmericasLauncher"
        launcher.mkdir(parents=True)
        (launcher / "config.json").write_text(json.dumps({"CustomRunnersDir": str(custom)}), encoding="utf-8")
        build = custom / "sources" / "new-fork" / "target" / "release"
        build.mkdir(parents=True)
        (build / "custom-win64.exe").touch()
        (build / "custom-updater.exe").touch()
        valid_bin = self.runner / "bin"
        valid_bin.mkdir()
        (self.runner / "config.toml").touch()
        (valid_bin / "another-fork.exe").touch()

        rejected = []
        for label, files in (
            ("setup", ("setup.exe", "unins000.exe", "crashreporter.exe", "update.exe", "AmericasLauncher.exe")),
            ("ambiguous", ("unknown.exe", "other.exe")),
            ("raw", ("proposed.exe", "game_scarlett_master.exe", "common.RPF")),
        ):
            release = launcher / "sources" / label / "target" / "release"
            release.mkdir(parents=True)
            for name in files:
                (release / name).touch()
            rejected.append(release)
        for label, markers in (("unmarked", ()), ("raw-parent", ("CONFIG.TOML", "common.RPF"))):
            folder = self.root / label / "bin"
            folder.mkdir(parents=True)
            (folder / "unknown.exe").touch()
            for marker in markers:
                (folder.parent / marker).touch()
            rejected.append(folder)

        result = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name)],
            env=dict(os.environ, LOCALAPPDATA=str(launcher.parent), APPDATA=str(self.root / "roaming")),
            input=f"1\n{build}\n\n\n0\n",
            text=True,
            capture_output=True,
            timeout=120,
        )
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, output)
        self.assertIn(f"] {build}  [custom-win64.exe]", output)
        self.assertIn(f"] {valid_bin}  [another-fork.exe]", output)
        for folder in rejected:
            self.assertNotIn(str(folder), output)
        self.assertTrue((build / "xinput1_4.dll").is_file())
        self.run_installer("/install")
        self.assertTrue((valid_bin / "xinput1_4.dll").is_file())
        self.assertFalse(self.exists("xinput1_4.dll"))
        self.run_installer("/uninstall")
        self.assertFalse((valid_bin / "xinput1_4.dll").exists())

    def test_explicit_target_rejects_raw_data_markers(self) -> None:
        self.make_bundle("1")
        (self.runner / "larp.exe").rename(self.runner / "unrelated.exe")
        for marker in ("common.RPF", "game_scarlett_master.exe", "bin"):
            with self.subTest(marker=marker):
                path = self.runner / marker
                if marker == "bin":
                    path.mkdir()
                else:
                    path.touch()
                output = self.run_installer("/install", 1)
                self.assertIn("Raw GTA VI game data folder selected", output)
                self.assertIn("Select the runner folder", output)
                self.assertFalse(self.exists("xinput1_4.dll"))
                if path.is_dir():
                    path.rmdir()
                else:
                    path.unlink()

    def test_vodka_uses_configured_runtime_and_skips_launcher_and_setup(self) -> None:
        self.make_bundle("1")
        (self.runner / "larp.exe").unlink()
        (self.runner / "vodka-launcher.exe").touch()
        (self.runner / "VODKA-Setup.exe").touch()
        output = self.run_installer("/install", 1)
        self.assertIn("Select the folder containing vodka.exe", output)
        self.assertFalse(self.exists("xinput1_4.dll"))

        runtime = self.root / "custom" / "runtime" / "vodka.exe"
        runtime.parent.mkdir(parents=True)
        runtime.touch()
        appdata = self.root / "roaming"
        config = appdata / "app.skuza.vodka" / "launcher-config.json"
        config.parent.mkdir(parents=True)
        config.write_text(json.dumps({"paths": {"larpExe": str(runtime)}}), encoding="utf-8")
        result = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name)],
            env=dict(os.environ, APPDATA=str(appdata), LOCALAPPDATA=str(self.root / "local")),
            input=f"1\n{runtime.parent}\n\n\n0\n",
            text=True,
            capture_output=True,
            timeout=120,
        )
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, output)
        self.assertRegex(output, r"\[\d+\]\s+" + re.escape(str(runtime.parent)) + r"\s+\[vodka\.exe\]")
        self.assertNotIn("[vodka-launcher.exe]", output)
        self.assertTrue((runtime.parent / "xinput1_4.dll").is_file())
        self.assertFalse(self.exists("xinput1_4.dll"))

    def test_vodka_install_warns_about_stale_launcher_path_and_bin_mods(self) -> None:
        self.make_bundle("1")
        self.runner = self.root / "!Runners" / "Vodka"
        bin_dir = self.runner / "bin"
        bin_dir.mkdir(parents=True)
        (self.runner / "VODKA-custom.exe").touch()
        for name in ("ViceHook.dll", "ViceMenu.asi"):
            (bin_dir / name).write_bytes(b"standalone")
        config = Path(os.environ["APPDATA"]) / "app.skuza.vodka" / "launcher-config.json"
        config.parent.mkdir(parents=True)
        other = self.root / "old runtime"
        stale = json.dumps({"paths": {"larpExe": str(other / "vodka.exe")}})
        config.write_text(stale, encoding="utf-8-sig")

        output = self.run_installer("/install")
        self.assertIn(f"VODKA Launcher is configured to launch a different folder: '{other}'", output)
        self.assertIn(f"VISE target: '{self.runner}'", output)
        self.assertIn("vise.log", output)
        self.assertIn("Update the runner path", output)
        self.assertIn(r"%APPDATA%\app.skuza.vodka", output)
        for name in ("ViceHook.dll", "ViceMenu.asi"):
            self.assertIn(f"Standalone bin\\{name} can conflict with VISE", output)
            self.assertEqual((bin_dir / name).read_bytes(), b"standalone")
        self.assertEqual(config.read_text(encoding="utf-8-sig"), stale)

        (bin_dir / "ViceMenu.asi").unlink()
        same_path = f"{self.runner}\\..\\VODKA\\VODKA-custom.exe"
        for settings in (json.dumps({"paths": {"larpExe": same_path}}), "{"):
            with self.subTest(settings=settings):
                config.write_text(settings, encoding="utf-8")
                output = self.run_installer("/install")
                self.assertNotIn("configured to launch a different folder", output)
                self.assertNotIn(r"Standalone bin\ViceMenu.asi", output)
                self.assertIn(r"Standalone bin\ViceHook.dll", output)

        config.write_text(stale, encoding="utf-8")
        (self.runner / "VODKA-custom.exe").rename(self.runner / "larp.exe")
        output = self.run_installer("/install")
        self.assertNotIn("configured to launch a different folder", output)
        self.assertNotIn(r"Standalone bin\ViceHook.dll", output)

    def test_interactive_trainer_opt_out(self) -> None:
        self.make_bundle("1")
        result = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name), str(self.runner)],
            input="n\n\n", text=True, capture_output=True, timeout=120,
        )
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, output)
        self.assertIn("[Y/n] Install built-in trainer menu", output)
        self.assertIn("VISE INSTALLED SUCCESSFULLY", output)
        self.assertNotIn("Press Insert", output)
        self.assertNotIn("Press F4", output)
        self.assertFalse(self.exists("plugins/vise-menu.asi"))
        self.assertTrue(self.exists("xinput1_4.dll"))

    def test_no_trainer_flag_and_install_defaults(self) -> None:
        self.make_bundle("1")
        (self.bundle / "vise.ini").write_text(
            "[vise]\nlog_level = debug\nenable_overlay = false\n[luau]\nmax_scripts = 8\n",
            encoding="utf-8",
        )
        output = self.run_installer("/install", 0, "--no-trainer")
        self.assertFalse(self.exists("plugins/vise-menu.asi"))
        self.assertTrue(self.exists("xinput1_4.dll"))
        ini = self.read("vise.ini")
        self.assertIn("log_level = debug", ini)
        self.assertIn("enable_overlay = true", ini)
        self.assertIn("[luau]\nmax_scripts = 64", ini)
        self.assertNotIn("enable_overlay = false", ini)
        self.assertNotIn("max_scripts = 8", ini)
        self.assertIn(f"Drop .asi mods into {self.runner / 'plugins'}", output)
        self.assertIn(f"Drop .luau scripts into {self.runner / 'scripts'}", output)
        self.assertIn("Another loader's xinput1_4.dll", output)

    def test_in_place_trainer_opt_out_disables_extracted_plugin(self) -> None:
        self.make_bundle("1")
        shutil.copytree(self.bundle, self.runner, dirs_exist_ok=True)
        self.bundle = self.runner
        blocked_manifest = self.runner / ".vise-install-manifest.json"
        blocked_manifest.mkdir()
        self.run_installer("/install", 1, "--no-trainer")
        self.assertEqual(self.read("plugins/vise-menu.asi"), "menu 1")
        self.assertFalse(self.exists("plugins/.disabled/vise-menu.asi"))
        blocked_manifest.rmdir()

        output = self.run_installer("/install", 0, "--no-trainer")
        self.assertIn("Moved the bundled trainer", output)
        self.assertFalse(self.exists("plugins/vise-menu.asi"))
        self.assertEqual(self.read("plugins/.disabled/vise-menu.asi"), "menu 1")
        ini = self.read("vise.ini")
        self.assertIn("enable_overlay = true", ini)
        self.assertIn("max_scripts = 64", ini)

    def install(self, version: str) -> str:
        self.make_bundle(version)
        return self.run_installer("/install")

    def install_with_manage(self, version: str) -> None:
        self.make_bundle(version)
        for rel in ("xinput1_4.dll", "vise_core.dll", "plugins/vise-menu.asi"):
            # vise-manage rejects a binary that is not a PE64 image
            (self.bundle / rel).write_bytes(_manage_tests.build_minimal_pe64([f"v{version}"]))
        res = subprocess.run(
            [sys.executable, str(MANAGE), "install", "--platform", "windows",
             "--target", str(self.runner), "--bundle", str(self.bundle)],
            capture_output=True,
            text=True,
            timeout=120,
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

    def assert_upgraded_cleanly(self, version: str) -> None:
        self.assertEqual(self.read("scripts/mymod.luau"), f"-- mymod {version}")
        self.assertEqual(self.read("scripts/lib/util.luau"), f"-- util {version}")
        self.assertEqual(sorted(p.name for p in self.runner.rglob("*.pre-vise.bak*")), [])

    def test_vise_manage_upgrade_between_two_cmd_installs(self) -> None:
        self.install("1")
        self.install_with_manage("2")
        self.assert_upgraded_cleanly("2")
        self.install("3")
        self.assert_upgraded_cleanly("3")
        self.run_installer("/uninstall")
        self.assertFalse(self.exists("xinput1_4.dll"))
        self.assertFalse(self.exists("scripts/mymod.luau"))

    def test_cmd_upgrade_between_two_vise_manage_installs(self) -> None:
        self.install_with_manage("1")
        self.install("2")
        self.assert_upgraded_cleanly("2")
        self.install_with_manage("3")
        self.assert_upgraded_cleanly("3")
        self.run_installer("/uninstall")
        self.assertFalse(self.exists("xinput1_4.dll"))
        self.assertFalse(self.exists("scripts/mymod.luau"))
        self.assertFalse(self.exists(".vise-manage-manifest.json"))

    def read(self, rel: str) -> str:
        return (self.runner / rel).read_text()

    def write(self, rel: str, text: str) -> None:
        path = self.runner / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(text.encode())

    def move(self, source: str, dest: str) -> None:
        (self.runner / dest).parent.mkdir(parents=True, exist_ok=True)
        (self.runner / source).rename(self.runner / dest)

    def exists(self, rel: str) -> bool:
        return (self.runner / rel).exists()

    def test_one_click_upgrade_from_cli_preserves_edits_and_retires_records(self) -> None:
        self.make_bundle("1")
        files = []
        for rel in ("vise_core.dll", "xinput1_4.dll", "plugins/vise-menu.asi",
                    "scripts/mymod.luau", "scripts/lib/util.luau"):
            data = (self.bundle / rel).read_bytes()
            self.write(rel, data.decode())
            files.append({"path": rel, "sha256": hashlib.sha256(data).hexdigest()})
        cli_record = ".vise-manage-manifest.json"
        self.write(cli_record, json.dumps({
            "schema": "vise.manage-manifest.v1", "platform": "windows", "files": files,
        }))
        self.write("scripts/lib/util.luau", "my edits")
        self.install("2")
        self.assertEqual(self.read("scripts/lib/util.luau"), "my edits")
        self.assertEqual(self.read("scripts/mymod.luau"), "-- mymod 2")
        self.assertFalse(list(self.runner.rglob("*.pre-vise.bak")))
        self.run_installer("/uninstall")
        self.assertEqual(self.read("scripts/lib/util.luau"), "my edits")
        self.assertFalse(self.exists("scripts/mymod.luau"))
        self.assertFalse(self.exists(cli_record))

    def test_in_place_install_tracks_only_verified_bundle_files(self) -> None:
        self.make_bundle("1")
        (self.bundle / "vise.ini").write_text("[vise]\nlog_level = debug\n", encoding="utf-8")
        sums = "".join(
            f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(self.bundle).as_posix()}\n"
            for p in self.bundle.rglob("*") if p.is_file()
        )
        (self.bundle / "SHA256SUMS.txt").write_text(sums, encoding="utf-8")
        shutil.copytree(self.bundle, self.runner, dirs_exist_ok=True)
        self.bundle = self.runner
        local = (
            "scripts/personal.luau", "scripts/.data/personal.json", "plugins/local.asi",
            "plugins/vise-vfs.asi", "mods/stream/custom.ztd", "mods/README.txt",
            "tools/private.py", "profiles/custom.json",
        )
        for path in local:
            self.write(path, "personal")
        self.run_installer("/install")
        self.assertIn("log_level = debug", self.read("vise.ini"))
        self.assertIn("enable_overlay = true", self.read("vise.ini"))
        self.assertIn("max_scripts = 64", self.read("vise.ini"))
        self.run_installer("/install")
        manifest = json.loads(self.read(".vise-install-manifest.json"))
        self.assertTrue(set(local).isdisjoint(manifest["installed_files"]))
        self.assertIn("scripts/mymod.luau", manifest["installed_files"])
        self.run_installer("/uninstall")
        for path in local:
            self.assertEqual(self.read(path), "personal")
        self.assertFalse(self.exists("scripts/mymod.luau"))
        self.assertFalse(self.exists("plugins/vise-menu.asi"))
        self.assertFalse(self.exists("vise_core.dll"))
        self.assertFalse(self.exists("vise.ini"))

    def test_in_place_install_without_checksums_and_existing_ini_trainer_yes_and_no(self) -> None:
        for install_trainer in (True, False):
            with self.subTest(install_trainer=install_trainer):
                sub_root = self.root / ("inplace_yes" if install_trainer else "inplace_no")
                runner = sub_root / "bin"
                runner.mkdir(parents=True)
                (runner / "larp.exe").write_bytes(b"stub")
                self.runner = runner
                self.bundle = runner

                bundle_files = {
                    "xinput1_4.dll": "proxy 0.5",
                    "vise_core.dll": "core 0.5",
                    "ViceHook.dll": "vicehook 0.5",
                    "vise.ini": "[vise]\nlog_level = info\n",
                    "profiles/1.0.2.1.json": '{"build":"1.0.2.1"}\n',
                    "plugins/vise-luau.asi": "luau 0.5",
                    "plugins/vise-menu.asi": "menu 0.5",
                    "plugins/vise-mnk.asi": "mnk 0.5",
                    "plugins/vise-vfs.asi": "vfs 0.5",
                    "tools/vise-manage.py": "# tool\n",
                    "vise-bundle.json": json.dumps({
                        "schema": "vise.bundle_manifest.v1",
                        "version": "0.5.0",
                        "platform": "windows-x64",
                        "entry_proxy": "xinput1_4.dll",
                        "core_library": "vise_core.dll",
                        "compat_libraries": ["ViceHook.dll"],
                        "bundled_plugins": [
                            "plugins/vise-luau.asi",
                            "plugins/vise-menu.asi",
                            "plugins/vise-mnk.asi",
                            "plugins/vise-vfs.asi",
                        ],
                    }),
                }
                for rel, text in bundle_files.items():
                    self.write(rel, text)
                shutil.copy(INSTALLER, runner / INSTALLER.name)

                personal = (
                    "plugins/local.asi",
                    "scripts/personal.luau",
                    "profiles/custom.json",
                    "tools/private.py",
                    "mods/stream/custom.ztd",
                )
                for rel in personal:
                    self.write(rel, "personal")

                # Exercise both interactive [Y/n] and CLI flags; no SHA256SUMS.txt present.
                choice = "y\n\n" if install_trainer else "n\n\n"
                result = subprocess.run(
                    ["cmd.exe", "/c", str(runner / INSTALLER.name), str(runner)],
                    input=choice,
                    text=True,
                    capture_output=True,
                    timeout=120,
                )
                output = result.stdout + result.stderr
                self.assertEqual(result.returncode, 0, output)
                self.assertIn("VISE INSTALLED SUCCESSFULLY", output)
                self.assertNotIn("empty collection", output)
                self.assertIn("Preserved existing vise.ini", output)
                self.assertEqual(self.read("vise.ini"), "[vise]\nlog_level = info\n")

                manifest = json.loads(self.read(".vise-install-manifest.json"))
                tracked = set(manifest["installed_files"])
                expected_tracked = {
                    "xinput1_4.dll",
                    "vise_core.dll",
                    "ViceHook.dll",
                    "vise-bundle.json",
                    "profiles/1.0.2.1.json",
                    "plugins/vise-luau.asi",
                    "plugins/vise-menu.asi",
                    "plugins/vise-mnk.asi",
                    "plugins/vise-vfs.asi",
                    "tools/vise-manage.py",
                }
                self.assertTrue(expected_tracked.issubset(tracked), tracked)
                self.assertTrue(set(personal).isdisjoint(tracked), tracked)

                if install_trainer:
                    self.assertTrue(self.exists("plugins/vise-menu.asi"))
                    self.assertFalse(self.exists("plugins/.disabled/vise-menu.asi"))
                    self.assertIn("Press Insert", output)
                else:
                    self.assertIn("Moved the bundled trainer", output)
                    self.assertFalse(self.exists("plugins/vise-menu.asi"))
                    self.assertEqual(self.read("plugins/.disabled/vise-menu.asi"), "menu 0.5")
                    self.assertNotIn("Press Insert", output)
                    self.assertNotIn("Press F4", output)

                    # Re-running in-place with --no-trainer and then default keeps trainer disabled & tracked.
                    self.run_installer("/install", 0, "--no-trainer")
                    self.run_installer("/install", 0)
                    manifest2 = json.loads(self.read(".vise-install-manifest.json"))
                    self.assertIn("plugins/vise-menu.asi", manifest2["installed_files"])
                    self.assertFalse(self.exists("plugins/vise-menu.asi"))
                    self.assertEqual(self.read("plugins/.disabled/vise-menu.asi"), "menu 0.5")

                # Uninstall removes every tracked VISE file and keeps personal files + pre-existing vise.ini.
                self.run_installer("/uninstall")
                for rel in personal:
                    self.assertEqual(self.read(rel), "personal")
                self.assertEqual(self.read("vise.ini"), "[vise]\nlog_level = info\n")
                self.assertFalse(self.exists("xinput1_4.dll"))
                self.assertFalse(self.exists("vise_core.dll"))
                self.assertFalse(self.exists("ViceHook.dll"))
                self.assertFalse(self.exists("ViceHook.ini"))
                self.assertFalse(self.exists("vise-bundle.json"))
                self.assertFalse(self.exists("plugins/vise-luau.asi"))
                self.assertFalse(self.exists("plugins/vise-menu.asi"))
                self.assertFalse(self.exists("plugins/.disabled/vise-menu.asi"))
                self.assertFalse(self.exists("profiles/1.0.2.1.json"))
                self.assertFalse(self.exists("tools/vise-manage.py"))

    def test_in_place_install_with_checksums_and_trainer_opt_out(self) -> None:
        self.make_bundle("1")
        (self.bundle / "vise.ini").write_text("[vise]\nlog_level = debug\n", encoding="utf-8")
        sums = "".join(
            f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(self.bundle).as_posix()}\n"
            for p in self.bundle.rglob("*") if p.is_file()
        )
        (self.bundle / "SHA256SUMS.txt").write_text(sums, encoding="utf-8")
        shutil.copytree(self.bundle, self.runner, dirs_exist_ok=True)
        self.bundle = self.runner
        self.write("plugins/local.asi", "personal")

        output = self.run_installer("/install", 0, "--no-trainer")
        self.assertIn("Moved the bundled trainer", output)
        self.assertNotIn("Press F4", output)
        self.assertFalse(self.exists("plugins/vise-menu.asi"))
        self.assertEqual(self.read("plugins/.disabled/vise-menu.asi"), "menu 1")
        manifest = json.loads(self.read(".vise-install-manifest.json"))
        self.assertIn("plugins/vise-menu.asi", manifest["installed_files"])
        self.assertIn("xinput1_4.dll", manifest["installed_files"])
        self.assertIn("vise_core.dll", manifest["installed_files"])
        self.assertNotIn("plugins/local.asi", manifest["installed_files"])

        self.run_installer("/uninstall")
        self.assertEqual(self.read("plugins/local.asi"), "personal")
        self.assertFalse(self.exists("plugins/.disabled/vise-menu.asi"))
        self.assertFalse(self.exists("xinput1_4.dll"))
        self.assertFalse(self.exists("vise_core.dll"))
        self.assertFalse(self.exists("vise.ini"))

    def test_legacy_manifest_cannot_remove_runner_or_mod_data(self) -> None:
        self.install("1")
        name = ".vise-install-manifest.json"
        manifest = json.loads(self.read(name))
        personal = ("saves/slot.dat", "runner.ini", "scripts/.data/progress.json",
                    "mods/stream/custom.ztd", "plugins/own.asi.pre-vise.bak")
        for path in personal:
            self.write(path, "personal")
            manifest["installed_files"].append(path)
            manifest["file_hashes"][path] = hashlib.sha256(b"personal").hexdigest()
        self.write(name, json.dumps(manifest))
        self.run_installer("/uninstall")
        for path in personal:
            self.assertEqual(self.read(path), "personal")
        self.assertFalse(self.exists("vise_core.dll"))

    def test_mod_readmes_and_assets_stay_user_owned(self) -> None:
        self.write("mods/README.txt", "my instructions")
        self.write("mods/stream/custom.ztd", "my asset")
        self.make_bundle("1")
        (self.bundle / "mods/stream").mkdir(parents=True)
        (self.bundle / "mods/README.txt").write_bytes(b"bundled instructions")
        (self.bundle / "mods/stream/custom.ztd").write_bytes(b"unrelated asset")
        self.run_installer("/install")
        self.assertEqual(self.read("mods/README.txt"), "my instructions")
        self.assertEqual(self.read("mods/stream/custom.ztd"), "my asset")
        self.write("mods/stream/README.txt", "edited instructions")
        self.run_installer("/uninstall")
        self.assertEqual(self.read("mods/README.txt"), "my instructions")
        self.assertEqual(self.read("mods/stream/README.txt"), "edited instructions")
        self.assertEqual(self.read("mods/stream/custom.ztd"), "my asset")

    def test_preexisting_config_and_backup_survive_uninstall(self) -> None:
        self.write("vise.ini", "[vise]\ntick_hz=47\n")
        self.write("vise.ini.bak", "user backup")
        self.install("1")
        self.install("2")
        self.run_installer("/uninstall")
        self.assertEqual(self.read("vise.ini"), "[vise]\ntick_hz=47\n")
        self.assertEqual(self.read("vise.ini.bak"), "user backup")

    def test_edited_config_survives_upgrade_and_uninstall(self) -> None:
        self.install("1")
        self.write("vise.ini", "[vise]\ntick_hz=48\n")
        self.install("2")
        self.run_installer("/uninstall")
        self.assertEqual(self.read("vise.ini"), "[vise]\ntick_hz=48\n")

    def test_unedited_installer_config_is_removed(self) -> None:
        self.install("1")
        self.install("2")
        self.run_installer("/uninstall")
        self.assertFalse(self.exists("vise.ini"))

    def test_edited_script_survives_upgrades_and_uninstall(self) -> None:
        self.install("1")
        self.write("scripts/lib/util.luau", "-- my edit")

        for version in ("2", "3"):
            self.install(version)
            self.assertEqual(self.read("scripts/lib/util.luau"), "-- my edit")
            self.assertEqual(self.read("scripts/mymod.luau"), f"-- mymod {version}")

        self.run_installer("/uninstall")
        self.assertEqual(self.read("scripts/lib/util.luau"), "-- my edit")
        self.assertFalse(self.exists("scripts/mymod.luau"))
        self.assertFalse(self.exists("scripts/examples/reminder.luau"))
        self.assertFalse(self.exists("vise_core.dll"))
        self.assertFalse(self.exists("xinput1_4.dll"))

    def test_late_write_failure_rolls_back_upgrade_and_starter_retirement(self) -> None:
        self.make_bundle("1")
        (self.bundle / "scripts/reminder.luau").write_bytes(b"old starter")
        self.run_installer("/install")
        self.move("plugins/vise-menu.asi", "plugins/.disabled/vise-menu.asi")
        self.write("tools", "file blocks new directory")

        def inventory() -> dict:
            return {p.relative_to(self.runner): p.read_bytes()
                    for p in self.runner.rglob("*") if p.is_file()}

        before = inventory()
        self.make_bundle("2")
        (self.bundle / "scripts/new.luau").write_bytes(b"new")
        (self.bundle / "tools").mkdir()
        (self.bundle / "tools/tool.py").write_bytes(b"tool")
        self.run_installer("/install", expected=3)
        self.assertEqual(inventory(), before)

    def test_locked_manifest_restores_upgrade_and_retry_cleans_snapshots(self) -> None:
        self.install("1")
        self.make_bundle("2")
        manifest = self.runner / ".vise-install-manifest.json"
        previous = manifest.read_bytes()
        core = self.runner / "vise_core.dll"
        core.chmod(0o444)
        self.addCleanup(lambda: core.chmod(0o666) if core.exists() else None)
        with manifest.open("rb"):
            output = self.run_installer("/install", expected=3)
        self.assertIn(str(manifest), output)
        self.assertIn("Controlled Folder Access", output)
        self.assertIn("Rolling back", output)
        self.assertFalse(core.stat().st_mode & 0o200)
        self.assertEqual(self.read("vise_core.dll"), "core 1")
        self.assertEqual(self.read("plugins/vise-menu.asi"), "menu 1")
        self.assertEqual(self.read("scripts/mymod.luau"), "-- mymod 1")
        self.assertEqual(manifest.read_bytes(), previous)
        self.run_installer("/install")
        self.assertEqual(self.read("vise_core.dll"), "core 2")
        self.assertEqual(self.read("scripts/mymod.luau"), "-- mymod 2")
        self.assertFalse(list(self.runner.rglob(".vise-old-*")))
        self.assertFalse(list(self.runner.rglob(".vise-new-*")))

    def test_manifest_failure_rolls_back_fresh_install(self) -> None:
        self.make_bundle("1")
        (self.runner / ".vise-install-manifest.json").mkdir()
        self.run_installer("/install", expected=1)
        self.assertEqual([p.name for p in self.runner.rglob("*") if p.is_file()], ["larp.exe"])

    def test_checksums_before_upgrade(self) -> None:
        self.install("1")
        self.make_bundle("2")
        sums = self.bundle / "SHA256SUMS.txt"
        lines = [f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(self.bundle).as_posix()}\n"
                 for p in self.bundle.rglob("*") if p.is_file()]
        sums.write_text("".join(lines))
        plugin = self.bundle / "plugins/vise-menu.asi"
        plugin.write_bytes(b"bad")
        self.assertIn("SHA256SUMS.txt", self.run_installer("/install", expected=1))
        self.assertEqual(self.read("vise_core.dll"), "core 1")
        plugin.write_bytes(b"menu 2")
        extra = self.bundle / "plugins/extra.asi"
        extra.write_bytes(b"extra")
        skipped = self.run_installer("/install")
        self.assertIn("[!]", skipped)
        self.assertIn("Skipping extra non-VISE file(s) in bundle folder: plugins/extra.asi.", skipped)
        self.assertIn(
            r"Install your own mods directly into the runner's plugins\ or scripts\ folder after VISE finishes.",
            skipped,
        )
        self.assertFalse(self.exists("plugins/extra.asi"))
        self.assertEqual(self.read("vise_core.dll"), "core 2")
        self.assertEqual(self.read("plugins/vise-menu.asi"), "menu 2")

    def test_disabled_proxy_upgrade_and_uninstall(self) -> None:
        self.write("xinput1_4.dll", "original")
        self.install("1")
        self.move("xinput1_4.dll", "xinput1_4.dll.off")
        self.install("2")
        self.assertFalse(self.exists("xinput1_4.dll"))
        self.assertEqual(self.read("xinput1_4.dll.off"), "proxy 2")
        self.run_installer("/uninstall")
        self.assertFalse(self.exists("xinput1_4.dll.off"))
        self.assertEqual(self.read("xinput1_4.dll"), "original")

    def test_unrecorded_foreign_proxy_survives_uninstall(self) -> None:
        self.make_bundle("1")
        self.write("vise_core.dll", "core 1")
        self.write("xinput1_4.dll", "foreign")
        self.run_installer("/uninstall")
        self.assertEqual(self.read("xinput1_4.dll"), "foreign")

    def test_disabled_items_stay_disabled(self) -> None:
        self.install("1")
        self.move("plugins/vise-menu.asi", "plugins/.disabled/vise-menu.asi")
        self.move("scripts/mymod.luau", "scripts/.disabled/mymod.luau")

        self.install("2")
        self.assertFalse(self.exists("plugins/vise-menu.asi"))
        self.assertFalse(self.exists("scripts/mymod.luau"))
        self.assertEqual(self.read("plugins/.disabled/vise-menu.asi"), "menu 2")
        self.assertEqual(self.read("scripts/.disabled/mymod.luau"), "-- mymod 2")

        self.run_installer("/uninstall")
        self.assertFalse(self.exists("plugins/.disabled/vise-menu.asi"))
        self.assertFalse(self.exists("scripts/.disabled/mymod.luau"))

    def test_edited_disabled_script_survives(self) -> None:
        self.install("1")
        self.move("scripts/mymod.luau", "scripts/.disabled/mymod.luau")
        self.write("scripts/.disabled/mymod.luau", "-- my edit")

        self.install("2")
        self.run_installer("/uninstall")
        self.assertEqual(self.read("scripts/.disabled/mymod.luau"), "-- my edit")

    def test_script_without_install_record_is_backed_up(self) -> None:
        self.write("scripts/mymod.luau", "-- unknown origin")
        self.install("1")
        self.assertEqual(self.read("scripts/mymod.luau"), "-- mymod 1")
        self.assertEqual(self.read("scripts/mymod.luau.pre-vise.bak"), "-- unknown origin")

    def test_original_xinput_is_restored_by_uninstall(self) -> None:
        self.write("xinput1_4.dll", "original")
        self.install("1")
        self.install("2")
        self.run_installer("/uninstall")
        self.assertEqual(self.read("xinput1_4.dll"), "original")

    def test_foreign_xinput_is_never_lost(self) -> None:
        self.write("xinput1_4.dll", "first foreign")
        self.install("1")
        self.write("xinput1_4.dll", "second foreign")  # another tool replaced VISE's proxy

        self.install("2")
        self.assertEqual(self.read("xinput1_4.dll.pre-vise.bak"), "first foreign")
        self.assertEqual(self.read("xinput1_4.dll.pre-vise.bak-2"), "second foreign")

        self.write("xinput1_4.dll", "third foreign")
        self.run_installer("/uninstall")
        self.assertEqual(self.read("xinput1_4.dll"), "third foreign")
        self.assertEqual(self.read("xinput1_4.dll.pre-vise.bak"), "first foreign")

    def test_uninstall_preserves_replaced_binaries_and_untracked_plugins(self) -> None:
        self.install("1")
        self.write("vise_core.dll", "custom core")
        self.write("plugins/vise-menu.asi", "custom menu")
        self.write("plugins/vise-vfs.asi", "custom vfs")
        self.run_installer("/uninstall")
        self.assertEqual(self.read("vise_core.dll"), "custom core")
        self.assertEqual(self.read("plugins/vise-menu.asi"), "custom menu")
        self.assertEqual(self.read("plugins/vise-vfs.asi"), "custom vfs")

    def test_local_binaries_backed_up_before_one_click_upgrade(self) -> None:
        self.write("plugins/vise-menu.asi", "manual menu")
        self.install("1")
        self.assertEqual(self.read("plugins/vise-menu.asi.pre-vise.bak"), "manual menu")
        self.install("2")
        self.assertFalse(self.exists("plugins/vise-menu.asi.pre-vise.bak-2"))
        self.move("plugins/vise-menu.asi", "plugins/.disabled/vise-menu.asi")
        self.write("plugins/.disabled/vise-menu.asi", "disabled edit")
        self.write("vise_core.dll", "custom core")
        self.install("3")
        self.assertEqual(self.read("plugins/.disabled/vise-menu.asi"), "menu 3")
        self.assertEqual(self.read("vise_core.dll"), "core 3")
        self.run_installer("/uninstall")
        self.assertFalse(self.exists("plugins/.disabled/vise-menu.asi"))
        self.assertFalse(self.exists("vise_core.dll"))
        self.assertEqual(self.read("plugins/.disabled/vise-menu.asi.pre-vise.bak"), "disabled edit")
        self.assertEqual(self.read("vise_core.dll.pre-vise.bak"), "custom core")

    def test_user_enabled_example_plugin_is_not_retired(self) -> None:
        self.install("1")
        self.write("plugins/hello.asi", "enabled by user")
        self.make_bundle("2")
        (self.bundle / "plugins" / ".disabled").mkdir()
        (self.bundle / "plugins" / ".disabled" / "hello.asi").write_bytes(b"hello 2")
        self.run_installer("/install")
        self.assertTrue(self.exists("plugins/hello.asi"))

    def test_korean_locale_preserves_community_override(self) -> None:
        self.check_locale_preserves_community_override("plugins/locales/ko-KR.json")

    def test_vietnamese_locale_preserves_community_override(self) -> None:
        self.check_locale_preserves_community_override("plugins/locales/vi.json")

    def check_locale_preserves_community_override(self, rel: str) -> None:
        self.make_bundle("1")
        pack = self.bundle / rel
        pack.parent.mkdir()
        pack.write_text('{"Settings":"bundle"}')
        self.write(rel, '{"Settings":"custom"}')
        self.run_installer("/install")
        self.assertEqual(self.read(rel), '{"Settings":"custom"}')
        self.assertNotIn(rel, json.loads(self.read(".vise-install-manifest.json"))["installed_files"])
        self.run_installer("/uninstall")
        self.assertEqual(self.read(rel), '{"Settings":"custom"}')

    def test_korean_locale_upgrade_and_local_edits(self) -> None:
        self.check_locale_upgrade_and_local_edits("plugins/locales/ko-KR.json")

    def test_vietnamese_locale_upgrade_and_local_edits(self) -> None:
        self.check_locale_upgrade_and_local_edits("plugins/locales/vi.json")

    def check_locale_upgrade_and_local_edits(self, rel: str) -> None:
        self.make_bundle("1")
        pack = self.bundle / rel
        pack.parent.mkdir()
        for version in ("1", "2"):
            pack.write_text(version)
            self.run_installer("/install")
            self.assertEqual(self.read(rel), version)
        self.write(rel, "edited")
        pack.write_text("3")
        self.run_installer("/install")
        self.assertEqual(self.read(rel), "edited")
        self.run_installer("/uninstall")
        self.assertEqual(self.read(rel), "edited")

    def test_korean_locale_in_place_without_inventory(self) -> None:
        self.check_locale_in_place_without_inventory("plugins/locales/ko-KR.json")

    def test_vietnamese_locale_in_place_without_inventory(self) -> None:
        self.check_locale_in_place_without_inventory("plugins/locales/vi.json")

    def check_locale_in_place_without_inventory(self, rel: str) -> None:
        self.make_bundle("1")
        shutil.copytree(self.bundle, self.runner, dirs_exist_ok=True)
        self.bundle = self.runner
        self.write(rel, "personal")
        self.run_installer("/install")
        self.assertNotIn(rel, json.loads(self.read(".vise-install-manifest.json"))["installed_files"])
        self.run_installer("/uninstall")
        self.assertEqual(self.read(rel), "personal")

    def test_vicehook_install_upgrade_backup_uninstall_and_locales_preserved(self) -> None:
        self.write("ViceHook.dll", "upstream vicehook")
        self.write("plugins/locales/pt-BR.json", '{"_name": "Portugues BR"}\n')
        locale_readme = "plugins/locales/README.txt"

        self.make_bundle("1")
        (self.bundle / "ViceHook.dll").write_bytes(b"vise vicehook 1")
        (self.bundle / locale_readme).parent.mkdir()
        (self.bundle / locale_readme).write_bytes(b"Drop language packs here.")
        self.run_installer("/install")
        self.assertEqual(self.read("ViceHook.dll"), "vise vicehook 1")
        self.assertEqual(self.read("ViceHook.dll.pre-vise.bak"), "upstream vicehook")
        self.assertEqual(self.read("plugins/locales/pt-BR.json"), '{"_name": "Portugues BR"}\n')
        self.assertEqual(self.read(locale_readme), "Drop language packs here.")
        manifest = json.loads(self.read(".vise-install-manifest.json"))
        self.assertIn("ViceHook.dll", manifest["installed_files"])
        self.assertIn(locale_readme, manifest["installed_files"])
        self.assertEqual(
            manifest["file_hashes"]["ViceHook.dll"],
            hashlib.sha256(b"vise vicehook 1").hexdigest(),
        )

        # Clean upgrade v1 -> v2 updates ViceHook.dll without creating a second backup
        self.make_bundle("2")
        (self.bundle / "ViceHook.dll").write_bytes(b"vise vicehook 2")
        (self.bundle / locale_readme).parent.mkdir()
        (self.bundle / locale_readme).write_bytes(b"Drop language packs here.")
        self.run_installer("/install")
        self.assertEqual(self.read("ViceHook.dll"), "vise vicehook 2")
        self.assertFalse(self.exists("ViceHook.dll.pre-vise.bak-2"))
        self.assertEqual(self.read("plugins/locales/pt-BR.json"), '{"_name": "Portugues BR"}\n')

        # Uninstall restores pre-existing ViceHook.dll and preserves plugins/locales/
        self.run_installer("/uninstall")
        self.assertEqual(self.read("ViceHook.dll"), "upstream vicehook")
        self.assertFalse(self.exists("ViceHook.dll.pre-vise.bak"))
        self.assertFalse(self.exists(locale_readme))
        self.assertEqual(self.read("plugins/locales/pt-BR.json"), '{"_name": "Portugues BR"}\n')

        # Replacing ViceHook.dll with another foreign DLL prevents uninstall from deleting it
        self.make_bundle("1")
        (self.bundle / "ViceHook.dll").write_bytes(b"vise vicehook 1")
        self.run_installer("/install")
        self.write("ViceHook.dll", "second foreign vicehook")
        self.make_bundle("2")
        (self.bundle / "ViceHook.dll").write_bytes(b"vise vicehook 2")
        self.run_installer("/install")
        self.assertEqual(self.read("ViceHook.dll.pre-vise.bak"), "upstream vicehook")
        self.assertEqual(self.read("ViceHook.dll.pre-vise.bak-2"), "second foreign vicehook")
        self.write("ViceHook.dll", "third foreign vicehook")
        self.run_installer("/uninstall")
        self.assertEqual(self.read("ViceHook.dll"), "third foreign vicehook")
        self.assertEqual(self.read("ViceHook.dll.pre-vise.bak"), "upstream vicehook")

    def test_standalone_plugins_vicehook_is_backed_up_and_restored(self) -> None:
        self.write("plugins/ViceHook.dll", "standalone plugin bridge")
        self.make_bundle("1")
        (self.bundle / "ViceHook.dll").write_bytes(b"bundled compatibility bridge")
        result = self.run_installer("/install")
        self.assertIn("ViceHook 0.34.0 / Kerosene-compatible bridge", result)
        self.assertEqual(self.read("ViceHook.dll"), "bundled compatibility bridge")
        self.assertFalse(self.exists("plugins/ViceHook.dll"))
        self.assertEqual(self.read("plugins/ViceHook.dll.pre-vise.bak"), "standalone plugin bridge")
        self.run_installer("/install")
        self.assertFalse(self.exists("plugins/ViceHook.dll.pre-vise.bak-2"))
        self.run_installer("/uninstall")
        self.assertFalse(self.exists("ViceHook.dll"))
        self.assertEqual(self.read("plugins/ViceHook.dll"), "standalone plugin bridge")
        self.assertFalse(self.exists("plugins/ViceHook.dll.pre-vise.bak"))

    def test_setup_and_uninstall_programs_are_not_runners(self) -> None:
        self.make_bundle("1")
        sources = self.root / "local" / "AmericasLauncher" / "sources"
        names = ("VODKA-Setup.exe", "larp_installer.exe", "unins000.exe")
        folders = []
        for i, name in enumerate(names):
            folder = sources / f"download{i}"
            folder.mkdir(parents=True)
            (folder / name).write_bytes(b"stub")
            folders.append(folder)
        real = sources / "vodka"
        real.mkdir(parents=True)
        (real / "vodka.exe").write_bytes(b"stub")

        # Open the install menu, read the detected folders, cancel at the folder prompt.
        result = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name)],
            env=dict(os.environ, LOCALAPPDATA=str(self.root / "local")),
            input="1\n0\n\n0\n",
            text=True,
            capture_output=True,
            timeout=120,
        )
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, output)
        self.assertIn(f"] {real}  [vodka.exe]", output)
        for folder in folders:
            self.assertNotIn(str(folder), output)
        self.assertFalse((real / "xinput1_4.dll").exists())

    def test_americas_launcher_custom_runners_dir_and_direct_source_detection(self) -> None:
        self.make_bundle("1")
        local_app = self.root / "local"
        al_dir = local_app / "AmericasLauncher"
        al_dir.mkdir(parents=True)
        custom_runners = self.root / "ExternalRunners"
        vodka_dir = custom_runners / "sources" / "vodka"
        vodka_dir.mkdir(parents=True)
        (vodka_dir / "vodka.exe").write_bytes(b"stub")
        (al_dir / "config.json").write_text(
            json.dumps({"CustomRunnersDir": str(custom_runners)}),
            encoding="utf-8",
        )

        # Pick the detected folder by pasting its path, not by its number: on a machine with a
        # real runner (running, or in %APPDATA% or a drive root) number 1 is that real folder.
        result = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name)],
            env=dict(os.environ, APPDATA=str(self.root / "roaming"), LOCALAPPDATA=str(local_app)),
            input=f"1\n{vodka_dir}\n\n\n0\n",
            text=True,
            capture_output=True,
            timeout=120,
        )
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, output)
        # Listed among the detected folders, so found through the launcher's config.
        self.assertRegex(output, r"\[\d+\] " + re.escape(str(vodka_dir)) + r"  \[")
        self.assertTrue((vodka_dir / "xinput1_4.dll").is_file())

    def make_mock_kerosene_zip(self, zip_path: Path, version: str = "0.12.0") -> None:
        zip_path.parent.mkdir(parents=True, exist_ok=True)
        with zipfile.ZipFile(zip_path, "w") as zf:
            zf.writestr("install.bat", "@echo off\n")
            zf.writestr("INSTALL.txt", "instructions\n")
            zf.writestr("bin/xinput1_4.dll", f"kerosene foreign xinput {version}")
            zf.writestr("sdl3/SDL3.dll", f"kerosene foreign sdl3 {version}")
            zf.writestr("mods/ViceHook.dll", f"kerosene foreign vicehook {version}")
            zf.writestr("mods/Kerosene.asi", f"kerosene asi {version}")
            zf.writestr("mods/Kerosene/banner.png", f"banner {version}")
            zf.writestr("mods/Kerosene/themes/dark.ini", f"[theme]\nname=dark-{version}\n")
            zf.writestr("mods/Kerosene/themes/update.sh", "unexpected")
            zf.writestr("mods/Kerosene/update.bat", "@echo off\n")
            zf.writestr("mods/Kerosene/updater/install.bat", "@echo off\n")
            zf.writestr("mods/Kerosene/ViceHook.dll", "nested foreign vicehook")
            zf.writestr("mods/Kerosene/../escaped.dll", "zipslip")
            zf.writestr("licenses/Kerosene-LICENSE.txt", "MIT License\n")

    def test_menu_default_and_none_cli_flags(self) -> None:
        self.make_bundle("1")
        (self.bundle / "ViceHook.dll").write_bytes(b"vise vicehook 1")
        out_default = self.run_installer("/install")
        self.assertTrue(self.exists("plugins/vise-menu.asi"))
        self.assertFalse(self.exists("plugins/vise-menu-settings.json"))
        self.assertIn(
            "Press Insert or F4 in-game to open the VISE Trainer Menu. TKL/60% keyboards: Settings -> Toggle Key.",
            out_default,
        )
        self.assertNotIn("Current toggle key:", out_default)
        self.assertEqual(self.read("ViceHook.ini"), "[keys]\nreload_key=145\n")
        manifest = json.loads(self.read(".vise-install-manifest.json"))
        self.assertEqual(manifest.get("trainer_menu"), "vise")
        self.assertIn("ViceHook.ini", manifest["installed_files"])

        # Switching to -Menu none cleanly removes the VISE-installed vise-menu.asi.
        out_none = self.run_installer("/install", 0, "-Menu", "none")
        self.assertFalse(self.exists("plugins/vise-menu.asi"))
        self.assertTrue(self.exists("xinput1_4.dll"))
        self.assertTrue(self.exists("vise_core.dll"))
        self.assertNotIn("Press Insert", out_none)
        self.assertNotIn("Press F4", out_none)
        manifest_none = json.loads(self.read(".vise-install-manifest.json"))
        self.assertEqual(manifest_none.get("trainer_menu"), "none")

        # Fresh install with -Menu none also skips vise-menu.asi.
        self.run_installer("/uninstall")
        self.assertFalse(self.exists("ViceHook.ini"))
        out_fresh_none = self.run_installer("/install", 0, "-Menu", "none")
        self.assertFalse(self.exists("plugins/vise-menu.asi"))
        self.assertTrue(self.exists("xinput1_4.dll"))
        self.assertEqual(self.read("ViceHook.ini"), "[keys]\nreload_key=145\n")
        self.assertNotIn("Press Insert", out_fresh_none)
        self.assertNotIn("Press F4", out_fresh_none)

        # Invalid menu choice fails fast with exit code 1.
        out_bad = self.run_installer("/install", 1, "-Menu", "bogus")
        self.assertIn("Invalid menu option", out_bad)

    def test_upgrade_preserves_f4_toggle_key_and_vicehook_ini_edits(self) -> None:
        # Pre-existing vise-menu.asi without settings file -> upgrade writes toggle_vk: 115 (F4).
        self.make_bundle("1")
        (self.bundle / "ViceHook.dll").write_bytes(b"vise vicehook 1")
        self.write("plugins/vise-menu.asi", "older menu 0.5")
        out_upgrade = self.run_installer("/install")
        self.assertIn(
            "Press Insert or F4 in-game to open the VISE Trainer Menu. TKL/60% keyboards: Settings -> Toggle Key.",
            out_upgrade,
        )
        self.assertNotIn("Current toggle key:", out_upgrade)
        self.assertTrue(self.exists("plugins/vise-menu-settings.json"))
        settings = json.loads(self.read("plugins/vise-menu-settings.json"))
        self.assertEqual(settings["ui"]["toggle_vk"], 115)
        self.assertEqual(self.read("ViceHook.ini"), "[keys]\nreload_key=145\n")

        # User customizes vise-menu-settings.json and ViceHook.ini -> both survive upgrade and uninstall.
        custom_settings = json.dumps({"version": 1, "ui": {"theme": 2, "toggle_vk": 116}}, indent=2) + "\n"
        self.write("plugins/vise-menu-settings.json", custom_settings)
        custom_vh_ini = "[keys]\nconsole_key=192\nreload_key=120\n"
        self.write("ViceHook.ini", custom_vh_ini)

        self.make_bundle("2")
        (self.bundle / "ViceHook.dll").write_bytes(b"vise vicehook 2")
        out_v2 = self.run_installer("/install")
        self.assertIn(
            "Press Insert or F4 in-game to open the VISE Trainer Menu. TKL/60% keyboards: Settings -> Toggle Key.",
            out_v2,
        )
        self.assertIn("Current toggle key: F5", out_v2)
        self.assertEqual(self.read("plugins/vise-menu-settings.json"), custom_settings)
        self.assertEqual(self.read("ViceHook.ini"), custom_vh_ini)

        self.run_installer("/uninstall")
        self.assertEqual(self.read("plugins/vise-menu-settings.json"), custom_settings)
        self.assertEqual(self.read("ViceHook.ini"), custom_vh_ini)

        # Pre-existing ViceHook.ini without reload_key gets reload_key=145 inserted and survives uninstall.
        self.write("ViceHook.ini", "[keys]\nconsole_key=192\n[debug]\nperf_log=1\n")
        self.run_installer("/install")
        vh_updated = self.read("ViceHook.ini")
        self.assertIn("console_key=192", vh_updated)
        self.assertIn("reload_key=145", vh_updated)
        self.assertIn("perf_log=1", vh_updated)
        self.run_installer("/uninstall")
        self.assertTrue(self.exists("ViceHook.ini"))
        self.assertIn("reload_key=145", self.read("ViceHook.ini"))

    def test_kerosene_combo_reenables_menu_and_replaces_standalone_loaders(self) -> None:
        (self.runner / "larp.exe").rename(self.runner / "larp-amd.exe")
        self.make_bundle("1")
        (self.bundle / "ViceHook.dll").write_bytes(b"vise bridge")
        archive = self.root / "kerosene-larp.zip"
        self.make_mock_kerosene_zip(archive)
        self.write("plugins/.disabled/vise-menu.asi", "older menu")
        self.write("plugins/.disabled/other.asi", "keep disabled")
        self.write("plugins/ViceHook.dll", "old plugin bridge")
        self.write("ViceHook.dll", "old bridge")
        self.write("xinput1_4.dll", "old proxy")
        self.write("ViceHook.ini", "[keys]\nconsole_key=192\n")

        out = self.run_installer("/install", 0, "-Menu", "kerosene", "-KeroseneZip", str(archive))
        self.assertIn("Press Insert in-game to open VISE Menu", out)
        self.assertEqual(self.read("plugins/vise-menu.asi"), "menu 1")
        self.assertFalse(self.exists("plugins/.disabled/vise-menu.asi"))
        self.assertEqual(self.read("plugins/.disabled/vise-menu.asi.pre-vise.bak"), "older menu")
        self.assertEqual(self.read("plugins/.disabled/other.asi"), "keep disabled")
        self.assertFalse(self.exists("plugins/vise-menu-settings.json"))
        self.assertIn("reload_key=145", self.read("ViceHook.ini"))
        self.assertEqual(self.read("xinput1_4.dll"), "proxy 1")
        self.assertEqual(self.read("ViceHook.dll"), "vise bridge")
        self.assertFalse(self.exists("plugins/ViceHook.dll"))
        self.run_installer("/uninstall")
        self.assertEqual(self.read("xinput1_4.dll"), "old proxy")
        self.assertEqual(self.read("ViceHook.dll"), "old bridge")
        self.assertEqual(self.read("plugins/ViceHook.dll"), "old plugin bridge")

    def test_kerosene_combo_requires_bundle_bridge_and_menu(self) -> None:
        self.make_bundle("1")
        archive = self.root / "kerosene-larp.zip"
        self.make_mock_kerosene_zip(archive)
        self.write("ViceHook.dll", "foreign bridge")
        args = ("-Menu", "kerosene", "-KeroseneZip", str(archive))
        self.assertIn("ViceHook.dll", self.run_installer("/install", 1, *args))
        (self.bundle / "ViceHook.dll").write_bytes(b"vise bridge")
        (self.bundle / "plugins/vise-menu.asi").unlink()
        self.assertIn("vise-menu.asi", self.run_installer("/install", 1, *args))
        self.assertEqual(self.read("ViceHook.dll"), "foreign bridge")
        self.assertFalse(self.exists("xinput1_4.dll"))
        self.assertFalse(self.exists("plugins/Kerosene.asi"))

    def test_kerosene_in_place_checks_loaders_before_reenabling_menu(self) -> None:
        self.make_bundle("1")
        (self.bundle / "ViceHook.dll").write_bytes(b"vise bridge")
        sums = "".join(
            f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(self.bundle).as_posix()}\n"
            for p in self.bundle.rglob("*") if p.is_file()
        )
        (self.bundle / "SHA256SUMS.txt").write_text(sums, encoding="utf-8")
        shutil.copytree(self.bundle, self.runner, dirs_exist_ok=True)
        self.bundle = self.runner
        archive = self.root / "kerosene-larp.zip"
        self.make_mock_kerosene_zip(archive)
        self.run_installer("/install", 0, "--no-trainer")
        args = ("-Menu", "kerosene", "-KeroseneZip", str(archive))
        for dll in ("xinput1_4.dll", "ViceHook.dll"):
            original = self.read(dll)
            self.write(dll, "standalone")
            out = self.run_installer("/install", 1, *args)
            self.assertIn(f"SHA256SUMS.txt mismatch for {dll}", out)
            self.assertEqual(self.read(dll), "standalone")
            self.assertFalse(self.exists("plugins/Kerosene.asi"))
            self.assertTrue(self.exists("plugins/.disabled/vise-menu.asi"))
            self.write(dll, original)
        self.run_installer("/install", 0, *args)
        self.assertEqual(self.read("plugins/vise-menu.asi"), "menu 1")
        self.assertFalse(self.exists("plugins/.disabled/vise-menu.asi"))

    def test_menu_kerosene_local_zip_and_mock_github_release(self) -> None:
        self.make_bundle("1")
        (self.bundle / "ViceHook.dll").write_bytes(b"vise vicehook bridge 1")
        mock_zip = self.root / "Kerosene-0.12.0-larp.zip"
        self.make_mock_kerosene_zip(mock_zip, "0.12.0")

        # Part A: -Menu kerosene installs Kerosene + keeps vise-menu.asi enabled (Insert) + sets ViceHook.ini reload_key=145.
        out = self.run_installer("/install", 0, "-Menu", "kerosene", "-KeroseneUrl", str(mock_zip))
        self.assertIn("Press Insert in-game to open VISE Menu, and F4 to open Kerosene", out)
        self.assertEqual(self.read("plugins/Kerosene.asi"), "kerosene asi 0.12.0")
        self.assertEqual(self.read("plugins/Kerosene/banner.png"), "banner 0.12.0")
        self.assertEqual(self.read("plugins/Kerosene/themes/dark.ini"), "[theme]\nname=dark-0.12.0\n")
        self.assertEqual(self.read("plugins/vise-menu.asi"), "menu 1")
        self.assertFalse(self.exists("plugins/vise-menu-settings.json"))
        self.assertEqual(self.read("ViceHook.ini"), "[keys]\nreload_key=145\n")
        # Never extract Kerosene's own ViceHook.dll, xinput1_4.dll, SDL3.dll, or batch scripts.
        self.assertEqual(self.read("ViceHook.dll"), "vise vicehook bridge 1")
        self.assertEqual(self.read("xinput1_4.dll"), "proxy 1")
        self.assertFalse(self.exists("plugins/ViceHook.dll"))
        self.assertFalse(self.exists("plugins/Kerosene/ViceHook.dll"))
        self.assertFalse(self.exists("plugins/Kerosene/update.bat"))
        self.assertTrue(self.exists("plugins/Kerosene/licenses/Kerosene-LICENSE.txt"))
        self.assertFalse(self.exists("plugins/Kerosene/themes/update.sh"))
        self.assertFalse(self.exists("plugins/Kerosene/updater/install.bat"))
        self.assertFalse(self.exists("plugins/escaped.dll"))
        self.assertFalse(self.exists("mods/ViceHook.dll"))
        self.assertFalse(self.exists("install.bat"))
        self.assertFalse(self.exists("SDL3.dll"))

        manifest = json.loads(self.read(".vise-install-manifest.json"))
        self.assertEqual(manifest.get("trainer_menu"), "kerosene")
        self.assertIn("plugins/Kerosene.asi", manifest["installed_files"])
        self.assertIn("plugins/Kerosene/banner.png", manifest["installed_files"])
        self.assertIn("plugins/vise-menu.asi", manifest["installed_files"])
        self.assertIn("ViceHook.dll", manifest["installed_files"])
        self.assertIn("ViceHook.ini", manifest["installed_files"])
        # settings.ini is written for Kerosene.asi but left untracked so uninstall keeps it.
        self.assertNotIn("plugins/Kerosene/settings.ini", manifest["installed_files"])
        settings = self.read("plugins/Kerosene/settings.ini")
        self.assertIn("menu_key=auto", settings)
        self.assertIn("clean_key=none", settings)

        # User-created files under plugins/Kerosene/ survive uninstall; installer files are cleaned up.
        self.write("plugins/Kerosene/user_custom.ini", "keep=1\n")
        self.run_installer("/uninstall")
        self.assertFalse(self.exists("plugins/Kerosene.asi"))
        self.assertFalse(self.exists("plugins/vise-menu.asi"))
        self.assertFalse(self.exists("ViceHook.ini"))
        self.assertFalse(self.exists("plugins/Kerosene/banner.png"))
        self.assertFalse(self.exists("plugins/Kerosene/themes/dark.ini"))
        self.assertFalse(self.exists("plugins/Kerosene/themes"))
        self.assertEqual(self.read("plugins/Kerosene/user_custom.ini"), "keep=1\n")
        self.assertEqual(self.read("plugins/Kerosene/settings.ini"), settings)
        (self.runner / "plugins" / "Kerosene" / "user_custom.ini").unlink()
        (self.runner / "plugins" / "Kerosene" / "settings.ini").unlink()
        (self.runner / "plugins" / "Kerosene").rmdir()
        (self.runner / "plugins").rmdir()

        # Part B: Prior VISE install with vise-menu.asi -> switch to bundled offline optional/kerosene.zip.
        # Keeps BOTH Kerosene.asi and vise-menu.asi enabled, leaves vise-menu on fresh Insert default (no F4 settings file written),
        # and reads bundled_kerosene.version from vise-bundle.json with zero network access.
        self.run_installer("/install")
        self.assertTrue(self.exists("plugins/vise-menu.asi"))

        bundled_zip = self.bundle / "optional" / "kerosene.zip"
        self.make_mock_kerosene_zip(bundled_zip, "0.12.1")
        (self.bundle / "vise-bundle.json").write_text(
            json.dumps({
                "schema": "vise.bundle_manifest.v1",
                "version": "1",
                "bundled_kerosene": {
                    "archive": "optional/kerosene.zip",
                    "version": "v0.12.1-alpha",
                },
            }, indent=2) + "\n",
            encoding="utf-8",
        )
        res = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name), "/install", str(self.runner), "-Menu", "kerosene"],
            capture_output=True,
            stdin=subprocess.DEVNULL,
            timeout=120,
        )
        output = (res.stdout + res.stderr).decode("utf-8", "replace")
        self.assertEqual(res.returncode, 0, output)
        self.assertIn("Using bundled offline Kerosene (v0.12.1-alpha)", output)
        self.assertIn("Installed Kerosene v0.12.1-alpha", output)
        self.assertTrue(self.exists("plugins/vise-menu.asi"))
        self.assertFalse(self.exists("plugins/vise-menu-settings.json"))
        self.assertEqual(self.read("plugins/Kerosene.asi"), "kerosene asi 0.12.1")
        self.assertEqual(self.read("ViceHook.dll"), "vise vicehook bridge 1")
        self.assertEqual(self.read("ViceHook.ini"), "[keys]\nreload_key=145\n")
        self.assertEqual(self.read("xinput1_4.dll"), "proxy 1")

        # Part C: Existing vise-menu-settings.json with F4 (115) + -Menu kerosene warns without clobbering.
        mock_zip_v2 = self.root / "Kerosene-0.13.0-larp.zip"
        self.make_mock_kerosene_zip(mock_zip_v2, "0.13.0")
        f4_settings = json.dumps({"version": 1, "ui": {"toggle_vk": 115}}, indent=2) + "\n"
        self.write("plugins/vise-menu-settings.json", f4_settings)
        out_warn = self.run_installer("/install", 0, "-Menu", "kerosene", "-KeroseneZip", str(mock_zip_v2))
        self.assertIn("overlaps with Kerosene (F4)", out_warn)
        self.assertEqual(self.read("plugins/vise-menu-settings.json"), f4_settings)

        # Part D: -Menu kerosene-only installs bundled Kerosene offline and disables/removes vise-menu.asi.
        out_only = self.run_installer("/install", 0, "-Menu", "kerosene-only")
        self.assertIn("Press F4 in-game to open Kerosene", out_only)
        self.assertFalse(self.exists("plugins/vise-menu.asi"))
        self.assertEqual(self.read("plugins/Kerosene.asi"), "kerosene asi 0.12.1")
        self.assertEqual(self.read("ViceHook.ini"), "[keys]\nreload_key=145\n")
        manifest_only = json.loads(self.read(".vise-install-manifest.json"))
        self.assertEqual(manifest_only.get("trainer_menu"), "kerosene-only")

    def test_menu_kerosene_interactive_and_missing_bundle_fallback(self) -> None:
        self.make_bundle("1")
        (self.bundle / "ViceHook.dll").write_bytes(b"vise vicehook bridge 1")
        bundled_zip = self.bundle / "optional" / "kerosene.zip"
        self.make_mock_kerosene_zip(bundled_zip, "0.14.0")

        # Interactive fallback picker: enter "2" to pick Kerosene + VISE Menu (offline from bundled archive).
        res = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name), str(self.runner)],
            input="2\n\n",
            text=True,
            capture_output=True,
            timeout=120,
        )
        output = res.stdout + res.stderr
        self.assertEqual(res.returncode, 0, output)
        self.assertIn("Kerosene", output)
        self.assertEqual(self.read("plugins/Kerosene.asi"), "kerosene asi 0.14.0")
        self.assertEqual(self.read("plugins/vise-menu.asi"), "menu 1")
        self.assertEqual(self.read("ViceHook.dll"), "vise vicehook bridge 1")
        self.assertEqual(self.read("ViceHook.ini"), "[keys]\nreload_key=145\n")

        # Interactive fallback picker: enter "3" to pick Kerosene only (skips/removes vise-menu.asi).
        res_only = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name), str(self.runner)],
            input="3\n\n",
            text=True,
            capture_output=True,
            timeout=120,
        )
        out_only = res_only.stdout + res_only.stderr
        self.assertEqual(res_only.returncode, 0, out_only)
        self.assertEqual(self.read("plugins/Kerosene.asi"), "kerosene asi 0.14.0")
        self.assertFalse(self.exists("plugins/vise-menu.asi"))

        # Clean runner and verify remote URLs are rejected (no on-the-fly retrieval).
        self.run_installer("/uninstall")
        out_remote = self.run_installer(
            "/install", 0, "-Menu", "kerosene", "-KeroseneUrl", "https://example.invalid/kerosene.zip"
        )
        self.assertIn("Remote Kerosene downloads are disabled", out_remote)
        self.assertIn("Falling back to bundled VISE Menu", out_remote)
        self.assertTrue(self.exists("plugins/vise-menu.asi"))
        self.assertFalse(self.exists("plugins/Kerosene.asi"))

        # Remove bundled optional/kerosene.zip to simulate a stripped dev bundle.
        self.run_installer("/uninstall")
        bundled_zip.unlink()

        # Non-interactive missing bundle prints clear error and falls back to VISE Menu cleanly.
        res_ni = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name), "/install", str(self.runner), "-Menu", "kerosene"],
            capture_output=True,
            stdin=subprocess.DEVNULL,
            timeout=120,
        )
        out_ni = (res_ni.stdout + res_ni.stderr).decode("utf-8", "replace")
        self.assertEqual(res_ni.returncode, 0, out_ni)
        self.assertIn("Could not load bundled Kerosene archive", out_ni)
        self.assertIn("Falling back to bundled VISE Menu", out_ni)
        self.assertTrue(self.exists("plugins/vise-menu.asi"))
        self.assertFalse(self.exists("plugins/Kerosene.asi"))

        # Interactive missing bundle: pick Kerosene ("2"), then decline VISE Menu fallback ("n").
        self.run_installer("/uninstall")
        res_int = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name), str(self.runner)],
            input="2\nn\n\n",
            text=True,
            capture_output=True,
            timeout=120,
        )
        out_int = res_int.stdout + res_int.stderr
        self.assertEqual(res_int.returncode, 0, out_int)
        self.assertIn("Could not load bundled Kerosene archive", out_int)
        self.assertFalse(self.exists("plugins/vise-menu.asi"))
        self.assertFalse(self.exists("plugins/Kerosene.asi"))
        self.assertTrue(self.exists("xinput1_4.dll"))
        self.assertTrue(self.exists("ViceHook.dll"))

    def _bogdy_env(self, local: Path) -> dict[str, str]:
        env = dict(os.environ, LOCALAPPDATA=str(local), APPDATA=str(self.root / "roaming"))
        for name in ("XSEMU_RUNNERS_DIR", "PENGVIN_DIR", "VISE_LINUX_RUNNERS_DIR"):
            env.pop(name, None)
        return env

    def test_bogdy_install_warns_about_reinjection_and_parks_marker(self) -> None:
        self.make_bundle("1")
        local = Path(os.environ["LOCALAPPDATA"]) / "VIctoryBogdy"
        self.runner = local / "launcher" / "versions" / "v2.5.0"
        mods = self.runner / "mods"
        mods.mkdir(parents=True)
        (self.runner / "victory-amd.exe").touch()
        marker = mods / ".victory-launcher-bogdy-menu.txt"
        marker.write_bytes(b"deployed")

        def assert_warning(output: str) -> None:
            for phrase in ('Toggle OFF "Bogdy Menu"', "Mods tab", "before clicking Play",
                           r"re-copy mods\BogdyMenu.asi and mods\ViceHook.dll"):
                self.assertIn(phrase, output)

        assert_warning(self.run_installer("/install"))
        self.assertTrue(marker.is_file())
        self.assertFalse((self.runner / "mods_disabled_external").exists())

        parked = self.runner / "mods_disabled_external"
        parked.mkdir()
        (parked / marker.name).write_bytes(b"previous")
        assert_warning(self.run_installer("/install", 0, "--disable-bundled-vicehook"))
        self.assertFalse(marker.exists())
        self.assertEqual((parked / marker.name).read_bytes(), b"previous")
        self.assertEqual([path.read_bytes() for path in parked.glob(marker.name + ".*")], [b"deployed"])
        self.assertNotIn('Toggle OFF "Bogdy Menu"', self.run_installer("/install"))

        cache = local / "mods" / "menu-bogdy"
        cache.mkdir(parents=True)
        cached_mod = cache / "BogdyMenu.asi"
        cached_mod.write_bytes(b"cached")
        assert_warning(self.run_installer("/install"))
        self.assertEqual(cached_mod.read_bytes(), b"cached")
        self.assertFalse(marker.exists())

        self.runner = self.root / "portable victory"
        self.runner.mkdir()
        (self.runner / "victory-amd.exe").touch()
        self.assertNotIn('Toggle OFF "Bogdy Menu"', self.run_installer("/install"))

    def test_victory_bogdy_launcher_discovery_and_bundled_mods(self) -> None:
        self.make_bundle("1")
        (self.bundle / "ViceHook.dll").write_bytes(b"vise vicehook bridge")
        local = self.root / "local data"
        launcher_root = local / "VIctoryBogdy" / "launcher"
        selected = launcher_root / "versions" / "v2.5.0"
        selected.mkdir(parents=True)
        (selected / "victory-amd.exe").write_bytes(b"runtime")
        mods = selected / "mods"
        mods.mkdir()
        (mods / "ViceHook.dll").write_bytes(b"bogdy vh")
        (mods / "BogdyMenu.asi").write_bytes(b"bogdy asi")
        marker = mods / ".victory-launcher-bogdy-menu.txt"
        marker.write_bytes(b"deployed")
        (mods / "keep.txt").write_text("stay", encoding="utf-8")
        menu = mods / "BogdyMenu" / "assets"
        menu.mkdir(parents=True)
        for index in range(42):
            (menu / f"asset-{index:02d}.txt").write_text(f"asset {index}", encoding="utf-8")
        old = launcher_root / "versions" / "v2.4.0"
        old.mkdir()
        (old / "victory.exe").write_bytes(b"old")
        (launcher_root / "config.json").write_text(
            json.dumps({"selected": "v2.5.0", "channel": "stable"}),
            encoding="utf-8",
        )
        decoy = self.root / "Bogdy Launcher"
        decoy.mkdir()
        (decoy / "VIctory-Bogdy-Launcher.exe").write_bytes(b"launcher")
        (decoy / "victory-bogdy-launcher-1.8.0.exe").write_bytes(b"setup")

        result = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name)],
            env=self._bogdy_env(local),
            input=f"1\n{selected}\n\n\n\n0\n",
            text=True,
            capture_output=True,
            timeout=120,
        )
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, output)
        self.assertIn(
            f"] {selected}  [victory-amd.exe | VIctory-Bogdy Launcher (v2.5.0)]",
            output,
        )
        self.assertIn(f"] {old}  [victory.exe | VIctory-Bogdy Launcher (v2.4.0)]", output)
        self.assertLess(output.index(str(selected)), output.index(str(old)))
        self.assertNotIn("[VIctory-Bogdy-Launcher.exe]", output)
        self.assertNotIn("[victory-bogdy-launcher", output)
        self.assertIn("[Y/n] Move bundled Bogdy Menu files (including the launcher marker)", output)
        self.assertIn('Toggle OFF "Bogdy Menu"', output)
        self.assertIn("steal F4 and Insert", output)
        self.assertEqual((selected / "ViceHook.dll").read_bytes(), b"vise vicehook bridge")
        self.assertFalse((mods / "ViceHook.dll").exists())
        self.assertFalse((mods / "BogdyMenu.asi").exists())
        self.assertFalse((mods / "BogdyMenu").exists())
        self.assertFalse(marker.exists())
        self.assertEqual((mods / "keep.txt").read_text(encoding="utf-8"), "stay")
        parked = selected / "mods_disabled_external"
        self.assertEqual((parked / "ViceHook.dll").read_bytes(), b"bogdy vh")
        self.assertEqual((parked / "BogdyMenu.asi").read_bytes(), b"bogdy asi")
        self.assertEqual((parked / marker.name).read_bytes(), b"deployed")
        self.assertEqual(len(list((parked / "BogdyMenu" / "assets").glob("asset-*.txt"))), 42)
        self.assertFalse((decoy / "xinput1_4.dll").exists())

        declined = self.root / "declined bogdy"
        declined.mkdir()
        (declined / "victory-amd.exe").write_bytes(b"runtime")
        (declined / "mods").mkdir()
        (declined / "mods" / "ViceHook.dll").write_bytes(b"bogdy vh")
        (declined / "mods" / "BogdyMenu.asi").write_bytes(b"bogdy asi")
        declined_run = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name), str(declined)],
            env=self._bogdy_env(local),
            input="\nn\n\n",
            text=True,
            capture_output=True,
            timeout=120,
        )
        declined_out = declined_run.stdout + declined_run.stderr
        self.assertEqual(declined_run.returncode, 0, declined_out)
        self.assertIn("Leaving bundled BogdyMenu files in mods", declined_out)
        self.assertEqual((declined / "mods" / "ViceHook.dll").read_bytes(), b"bogdy vh")
        self.assertEqual((declined / "mods" / "BogdyMenu.asi").read_bytes(), b"bogdy asi")
        self.assertEqual((declined / "ViceHook.dll").read_bytes(), b"vise vicehook bridge")
        self.assertFalse((declined / "mods_disabled_external").exists())

        plain = self.root / "plain vicehook"
        plain.mkdir()
        (plain / "larp.exe").write_bytes(b"stub")
        (plain / "mods").mkdir()
        (plain / "mods" / "ViceHook.dll").write_bytes(b"external only")
        plain_run = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name), "/install", str(plain)],
            env=self._bogdy_env(local),
            capture_output=True,
            stdin=subprocess.DEVNULL,
            timeout=120,
        )
        plain_out = (plain_run.stdout + plain_run.stderr).decode("utf-8", "replace")
        self.assertEqual(plain_run.returncode, 0, plain_out)
        self.assertEqual((plain / "mods" / "ViceHook.dll").read_bytes(), b"external only")
        self.assertEqual((plain / "ViceHook.dll").read_bytes(), b"vise vicehook bridge")
        self.assertFalse((plain / "mods_disabled_external").exists())
        self.assertNotIn("BogdyMenu", plain_out)

        both = self.root / "both bundled"
        both.mkdir()
        (both / "victory-amd.exe").write_bytes(b"runtime")
        (both / "mods").mkdir()
        (both / "mods" / "ViceHook.dll").write_bytes(b"bogdy vh")
        (both / "mods" / "BogdyMenu.asi").write_bytes(b"bogdy asi")
        (both / "mods" / "BogdyMenu").mkdir()
        (both / "mods" / "BogdyMenu" / "icon.txt").write_text("icon", encoding="utf-8")
        warned = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name), "/install", str(both)],
            env=self._bogdy_env(local),
            capture_output=True,
            stdin=subprocess.DEVNULL,
            timeout=120,
        )
        warned_out = (warned.stdout + warned.stderr).decode("utf-8", "replace")
        self.assertEqual(warned.returncode, 0, warned_out)
        self.assertIn("-DisableExternalViceHook", warned_out)
        self.assertIn("F4", warned_out)
        self.assertEqual((both / "mods" / "ViceHook.dll").read_bytes(), b"bogdy vh")
        self.assertEqual((both / "ViceHook.dll").read_bytes(), b"vise vicehook bridge")

        (both / "mods_disabled_external").mkdir()
        (both / "mods_disabled_external" / "ViceHook.dll").write_bytes(b"keep-me")
        moved = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name), "/install", str(both), "-DisableExternalViceHook"],
            env=self._bogdy_env(local),
            capture_output=True,
            stdin=subprocess.DEVNULL,
            timeout=120,
        )
        moved_out = (moved.stdout + moved.stderr).decode("utf-8", "replace")
        self.assertEqual(moved.returncode, 0, moved_out)
        self.assertIn("Moved mods\\ViceHook.dll to mods_disabled_external\\", moved_out)
        self.assertEqual((both / "mods_disabled_external" / "ViceHook.dll").read_bytes(), b"keep-me")
        stamped = list((both / "mods_disabled_external").glob("ViceHook.dll.*"))
        self.assertEqual(len(stamped), 1)
        self.assertEqual(stamped[0].read_bytes(), b"bogdy vh")
        self.assertEqual((both / "mods_disabled_external" / "BogdyMenu.asi").read_bytes(), b"bogdy asi")
        self.assertEqual((both / "mods_disabled_external" / "BogdyMenu" / "icon.txt").read_text(encoding="utf-8"), "icon")
        self.assertFalse((both / "mods" / "BogdyMenu").exists())

        redirect = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name), "/install", str(decoy / "VIctory-Bogdy-Launcher.exe"), "--no-trainer"],
            env=self._bogdy_env(local),
            capture_output=True,
            stdin=subprocess.DEVNULL,
            timeout=120,
        )
        redirect_out = (redirect.stdout + redirect.stderr).decode("utf-8", "replace")
        self.assertEqual(redirect.returncode, 0, redirect_out)
        self.assertIn("is not the game runtime", redirect_out)
        self.assertTrue((selected / "xinput1_4.dll").is_file())
        self.assertFalse((decoy / "xinput1_4.dll").exists())

        broken = self.root / "broken config"
        broken_local = broken / "local"
        only = broken_local / "VIctoryBogdy" / "launcher" / "versions" / "v9"
        only.mkdir(parents=True)
        (only / "victory-amd.exe").write_bytes(b"runtime")
        (broken_local / "VIctoryBogdy" / "launcher" / "versions").mkdir(exist_ok=True)
        (broken_local / "VIctoryBogdy" / "launcher" / "config.json").write_text("{", encoding="utf-8")
        found = subprocess.run(
            ["cmd.exe", "/c", str(self.bundle / INSTALLER.name)],
            env=self._bogdy_env(broken_local),
            input=f"1\n{only}\n\n\n0\n",
            text=True,
            capture_output=True,
            timeout=120,
        )
        found_out = found.stdout + found.stderr
        self.assertEqual(found.returncode, 0, found_out)
        self.assertIn(f"] {only}  [victory-amd.exe | VIctory-Bogdy Launcher (v9)]", found_out)
        self.assertTrue((only / "xinput1_4.dll").is_file())

    def test_preserved_overlay_false_warns_for_kerosene_and_vicehook_plugins(self) -> None:
        self.make_bundle("1")
        (self.bundle / "ViceHook.dll").write_bytes(b"vise bridge")
        self.write("plugins/Kerosene.asi", "user kerosene")
        fresh = self.run_installer("/install")
        self.assertIn("Applied default vise.ini", fresh)
        self.assertIn("enable_overlay = true", self.read("vise.ini"))
        self.assertIn("hide_cursor = false", self.read("vise.ini"))
        self.assertIn("auto_skip_intro = false", self.read("vise.ini"))
        self.assertIn("skip_intro_videos = false", self.read("vise.ini"))
        self.assertNotIn("hides ViceHook overlay draws", fresh)
        self.assertNotIn(r"Stale mods\Kerosene.asi", fresh)

        preserved = "[luau]\nenable_overlay = false\n[vise]\nlog_level = debug\nenable_overlay = false\n"
        self.write("vise.ini", preserved)
        warned = self.run_installer("/install")
        self.assertIn("Preserved existing vise.ini", warned)
        self.assertEqual(self.read("vise.ini"), preserved)
        self.assertIn(
            "enable_overlay=false in the preserved vise.ini hides ViceHook overlay draws for Kerosene.asi.",
            warned,
        )
        self.assertIn(
            "Set enable_overlay = true in vise.ini so ViceHook plugins (such as Kerosene) can render.",
            warned,
        )

        self.write("vise.ini", "enable_overlay = false\n[vise]\nenable_overlay = true\n")
        self.assertNotIn("hides ViceHook overlay draws", self.run_installer("/install"))
        self.write("vise.ini", "[luau]\nenable_overlay = false\n[vise]\nlog_level = info\n")
        self.assertNotIn("hides ViceHook overlay draws", self.run_installer("/install"))
        self.write("vise.ini", "[vise]\n# enable_overlay = false\nenable_overlay = true\n")
        self.assertNotIn("hides ViceHook overlay draws", self.run_installer("/install"))

        disabled = self.runner / "plugins" / ".disabled"
        disabled.mkdir()
        (self.runner / "plugins" / "Kerosene.asi").rename(disabled / "Kerosene.asi")
        (self.bundle / "plugins" / "vise-menu.asi").write_bytes(b"menu mentions ViceHook.dll")
        self.write("plugins/not_vice.asi", "imports NotViceHook.dll only")
        self.write("plugins/notes.txt", "ViceHook.dll in a readme")
        self.write("vise.ini", "[vise]\nenable_overlay = false\n")
        quiet = self.run_installer("/install")
        self.assertNotIn("hides ViceHook overlay draws", quiet)
        self.assertEqual(self.read("plugins/vise-menu.asi"), "menu mentions ViceHook.dll")
        self.assertEqual(self.read("plugins/.disabled/Kerosene.asi"), "user kerosene")

        self.write("plugins/custom_hook.asi", "plugin ViceHook.dll tail")
        other = self.run_installer("/install")
        self.assertIn(
            "enable_overlay=false in the preserved vise.ini hides ViceHook overlay draws for custom_hook.asi.",
            other,
        )
        self.assertNotIn("hides ViceHook overlay draws for Kerosene.asi", other)
        self.assertNotIn("hides ViceHook overlay draws for vise-menu.asi", other)
        self.assertNotIn("hides ViceHook overlay draws for not_vice.asi", other)

    def test_stale_mods_kerosene_warns_beside_root_vicehook(self) -> None:
        self.make_bundle("1")
        (self.bundle / "ViceHook.dll").write_bytes(b"vise bridge")
        self.write("mods/Kerosene.asi", "stale kerosene")
        self.write("mods/ViceHook.dll", "stale mods hook")
        self.write("bin/ViceHook.dll", "stale bin hook")
        output = self.run_installer("/install")
        self.assertEqual(self.read("ViceHook.dll"), "vise bridge")
        self.assertEqual(self.read("mods/Kerosene.asi"), "stale kerosene")
        self.assertEqual(self.read("mods/ViceHook.dll"), "stale mods hook")
        self.assertEqual(self.read("bin/ViceHook.dll"), "stale bin hook")
        self.assertIn(
            r"Stale mods\Kerosene.asi sits beside VISE's ViceHook.dll and can bypass plugins\Kerosene.asi.",
            output,
        )
        self.assertIn(
            r"Stale mods\ViceHook.dll sits beside VISE's ViceHook.dll and can load instead of the VISE bridge.",
            output,
        )
        self.assertIn(
            r"Stale bin\ViceHook.dll sits beside VISE's ViceHook.dll and can load instead of the VISE bridge.",
            output,
        )

        self.run_installer("/uninstall")
        (self.bundle / "ViceHook.dll").unlink()
        self.assertFalse(self.exists("ViceHook.dll"))
        self.assertEqual(self.read("mods/Kerosene.asi"), "stale kerosene")
        quiet = self.run_installer("/install")
        self.assertFalse(self.exists("ViceHook.dll"))
        self.assertEqual(self.read("mods/Kerosene.asi"), "stale kerosene")
        self.assertEqual(self.read("bin/ViceHook.dll"), "stale bin hook")
        self.assertNotIn(r"Stale mods\Kerosene.asi", quiet)
        self.assertNotIn(r"Stale mods\ViceHook.dll", quiet)
        self.assertNotIn(r"Stale bin\ViceHook.dll", quiet)

    def make_vodka_mods_runner(self, bridge: bool = True) -> None:
        self.make_bundle("1")
        if bridge:
            (self.bundle / "ViceHook.dll").write_bytes(b"vise bridge")
        (self.runner / "vodka.exe").touch()
        self.write("mods/Kerosene.asi", "user kerosene")
        self.write("mods/Kerosene/settings.ini", "[kerosene]\nmenu_key=F4\n")
        self.write("mods/Kerosene/assets/icon.bin", "icon")
        self.write("mods/WorldSmithTrainer.asi", "world smith")
        self.write("mods/ViceHook.dll", "standalone hook")
        self.write("mods/stream/keep.txt", "stream asset")

    def assert_vodka_mods_migrated(self) -> None:
        self.assertEqual(self.read("plugins/Kerosene.asi"), "user kerosene")
        self.assertIn("menu_key=F4", self.read("plugins/Kerosene/settings.ini"))
        self.assertEqual(self.read("plugins/Kerosene/assets/icon.bin"), "icon")
        self.assertEqual(self.read("plugins/WorldSmithTrainer.asi"), "world smith")
        for rel in ("mods/Kerosene.asi", "mods/Kerosene", "mods/WorldSmithTrainer.asi", "mods/ViceHook.dll"):
            self.assertFalse(self.exists(rel), rel)
        self.assertEqual(self.read("mods_disabled_external/ViceHook.dll"), "standalone hook")
        self.assertEqual(self.read("mods/stream/keep.txt"), "stream asset")
        self.assertEqual(self.read("ViceHook.dll"), "vise bridge")

    def test_vodka_mods_asi_migrate_flag_moves_mods_into_plugins(self) -> None:
        self.make_vodka_mods_runner()
        output = self.run_installer("/install", 0, "-MigrateModsAsi")
        self.assert_vodka_mods_migrated()
        self.assertIn(r"Moved mods\Kerosene.asi to plugins\Kerosene.asi", output)
        self.assertIn("Moved mods\\Kerosene\\ to plugins\\Kerosene\\", output)
        self.assertIn(r"Parked standalone mods\ViceHook.dll", output)
        self.assertNotIn("Stale mods", output)
        self.assertIn("Nothing was deleted", output)
        # Migrated mods are user-owned: uninstall never removes them.
        self.run_installer("/uninstall")
        self.assertEqual(self.read("plugins/Kerosene.asi"), "user kerosene")
        self.assertIn("menu_key=F4", self.read("plugins/Kerosene/settings.ini"))

        # A second install has nothing left to migrate.
        again = self.run_installer("/install", 0, "-MigrateModsAsi")
        self.assertNotIn("Moved mods", again)
        self.assertEqual(self.read("plugins/Kerosene.asi"), "user kerosene")

    def test_vodka_mods_asi_without_flag_warns_and_never_asks_to_delete(self) -> None:
        self.make_vodka_mods_runner()
        output = self.run_installer("/install")
        self.assertIn(r"Found .asi mod(s) in mods\: Kerosene.asi, WorldSmithTrainer.asi", output)
        self.assertIn("Do not just delete them", output)
        self.assertIn("-MigrateModsAsi", output)
        self.assertNotIn("Move the mods\\ copy out", output)
        self.assertEqual(self.read("mods/Kerosene.asi"), "user kerosene")
        self.assertEqual(self.read("mods/ViceHook.dll"), "standalone hook")
        self.assertFalse(self.exists("plugins/Kerosene.asi"))

    def test_vodka_mods_asi_interactive_prompt_accepts_and_declines(self) -> None:
        self.make_vodka_mods_runner()

        def run(answer: str) -> str:
            result = subprocess.run(
                ["cmd.exe", "/c", str(self.bundle / INSTALLER.name), str(self.runner)],
                input=f"n\n{answer}\n\n", text=True, capture_output=True, timeout=120,
            )
            output = result.stdout + result.stderr
            self.assertEqual(result.returncode, 0, output)
            self.assertIn(r"[Y/n] Move these mods into plugins\ ", output)
            return output

        run("n")
        self.assertEqual(self.read("mods/Kerosene.asi"), "user kerosene")
        self.assertEqual(self.read("mods/ViceHook.dll"), "standalone hook")
        self.assertFalse(self.exists("plugins/Kerosene.asi"))
        run("")
        self.assert_vodka_mods_migrated()

    def test_vodka_disable_external_vicehook_also_migrates_mods(self) -> None:
        self.make_vodka_mods_runner()
        self.run_installer("/install", 0, "-DisableExternalViceHook")
        self.assert_vodka_mods_migrated()

    def test_vodka_mods_asi_conflicts_never_overwrite_or_lose_files(self) -> None:
        self.make_vodka_mods_runner()
        self.write("plugins/Kerosene.asi", "vise kerosene")
        self.write("plugins/Kerosene/settings.ini", "vise settings")
        self.write("plugins/WorldSmithTrainer.asi", "world smith")
        output = self.run_installer("/install", 0, "-MigrateModsAsi")
        self.assertEqual(self.read("plugins/Kerosene.asi"), "vise kerosene")
        self.assertIn("vise settings", self.read("plugins/Kerosene/settings.ini"))
        self.assertEqual(self.read("plugins/Kerosene/assets/icon.bin"), "icon")
        self.assertEqual(self.read("mods/Kerosene/settings.ini"), "[kerosene]\nmenu_key=F4\n")
        self.assertEqual(self.read("mods_disabled_external/Kerosene.asi"), "user kerosene")
        self.assertEqual(self.read("mods_disabled_external/WorldSmithTrainer.asi"), "world smith")
        self.assertFalse(self.exists("mods/Kerosene.asi"))
        self.assertFalse(self.exists("mods/WorldSmithTrainer.asi"))
        self.assertIn(r"plugins\Kerosene.asi already exists and differs", output)
        self.assertIn(r"mods\WorldSmithTrainer.asi duplicates plugins\WorldSmithTrainer.asi", output)

    def test_vodka_mods_migration_keeps_standalone_hook_without_vise_bridge(self) -> None:
        self.make_vodka_mods_runner(bridge=False)
        output = self.run_installer("/install", 0, "-MigrateModsAsi")
        self.assertEqual(self.read("plugins/Kerosene.asi"), "user kerosene")
        self.assertEqual(self.read("mods/ViceHook.dll"), "standalone hook")
        self.assertFalse(self.exists("mods_disabled_external"))
        self.assertIn(r"Left mods\ViceHook.dll in place", output)

    def test_mods_asi_flag_works_on_non_vodka_runner_and_skips_bogdy_and_vise_files(self) -> None:
        self.make_bundle("1")
        self.write("mods/Tool.asi", "tool")
        self.write("mods/BogdyMenu.asi", "bogdy")
        self.write("mods/vise-extra.asi", "vise")
        self.run_installer("/install", 0, "-MigrateModsAsi")
        self.assertEqual(self.read("plugins/Tool.asi"), "tool")
        self.assertEqual(self.read("mods/BogdyMenu.asi"), "bogdy")
        self.assertEqual(self.read("mods/vise-extra.asi"), "vise")
        self.assertFalse(self.exists("mods/Tool.asi"))

    def test_non_vodka_runner_never_migrates_mods_without_flag(self) -> None:
        self.make_bundle("1")
        self.write("mods/Tool.asi", "tool")
        output = self.run_installer("/install")
        self.assertEqual(self.read("mods/Tool.asi"), "tool")
        self.assertNotIn(r"Found .asi mod(s) in mods\:", output)

    def test_bundle_with_foreign_plugin_explains_how_to_recover(self) -> None:
        # A third-party file dropped into the extracted bundle is not part of the
        # release. Install the verified VISE files, warn, and leave the extra file behind.
        self.make_bundle("1")
        foreign = {
            "plugins/modmee.asi": b"third party",
            "scripts/helpme.luau": b"-- help",
            "profiles/extra.json": b"{}\n",
            "tools/extra.py": b"# extra\n",
            "mods/stream/extra.ztd": b"asset",
            "plugins/another.asi": b"sixth",
        }
        for rel, data in foreign.items():
            path = self.bundle / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        lines = [f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(self.bundle).as_posix()}\n"
                 for p in self.bundle.rglob("*") if p.is_file() and p.relative_to(self.bundle).as_posix() not in foreign]
        (self.bundle / "SHA256SUMS.txt").write_text("".join(lines))
        output = self.run_installer("/install")
        self.assertIn("VISE INSTALLED SUCCESSFULLY", output)
        self.assertIn("[!]", output)
        self.assertIn("Skipping extra non-VISE file(s) in bundle folder:", output)
        for rel in (
            "mods/stream/extra.ztd",
            "plugins/another.asi",
            "plugins/modmee.asi",
            "profiles/extra.json",
            "scripts/helpme.luau",
        ):
            self.assertIn(rel, output)
        self.assertIn("(+1 more)", output)
        self.assertNotIn("tools/extra.py", output)
        self.assertIn(
            r"Install your own mods directly into the runner's plugins\ or scripts\ folder after VISE finishes.",
            output,
        )
        for rel in foreign:
            self.assertFalse(self.exists(rel), rel)
        self.assertEqual(self.read("xinput1_4.dll"), "proxy 1")
        self.assertEqual(self.read("plugins/vise-menu.asi"), "menu 1")
        self.assertEqual(self.read("scripts/mymod.luau"), "-- mymod 1")
        manifest = json.loads(self.read(".vise-install-manifest.json"))
        self.assertTrue(set(foreign).isdisjoint(manifest["installed_files"]))

        plugin = self.bundle / "plugins/vise-menu.asi"
        plugin.write_bytes(b"tampered")
        mismatched = self.run_installer("/install", expected=1)
        self.assertIn("SHA256SUMS.txt mismatch for plugins/vise-menu.asi", mismatched)
        self.assertEqual(self.read("plugins/vise-menu.asi"), "menu 1")
        self.assertFalse(self.exists("plugins/modmee.asi"))

        plugin.write_bytes(b"menu 1")
        (self.bundle / "scripts/mymod.luau").unlink()
        missing = self.run_installer("/install", expected=1)
        self.assertIn("Missing files from SHA256SUMS.txt:", missing)
        self.assertIn("scripts/mymod.luau", missing)
        self.assertEqual(self.read("scripts/mymod.luau"), "-- mymod 1")
        self.assertFalse(self.exists("scripts/helpme.luau"))

    def test_bundle_extracted_inside_runner_mods_folder_is_rejected_with_hint(self) -> None:
        # Exact Issue #312 layout: user extracted the VISE ZIP into <runner>\mods\
        # and then targeted <runner>\. Refuse cleanly with instructions instead of
        # leaving a duplicate VISE copy inside mods\ or failing cryptically.
        self.make_bundle("1")
        mods_bundle = self.runner / "mods"
        shutil.copytree(self.bundle, mods_bundle)
        self.bundle = mods_bundle
        output = self.run_installer("/install", expected=1)
        self.assertIn(r"inside the target runner's mods\ folder", output)
        self.assertIn("separate empty folder", output)
        self.assertFalse(self.exists("xinput1_4.dll"))

    def test_larp_more_better_launcher_redirects_to_bin_and_listed_forks_detect(self) -> None:
        self.make_bundle("1")
        root = self.runner
        (root / "larp.exe").unlink()
        launcher = root / "larp-launcher.exe"
        launcher.write_bytes(b"launcher")
        bin_dir = root / "bin"
        bin_dir.mkdir()
        (bin_dir / "larp.exe").write_bytes(b"runtime")
        (bin_dir / "larp-znver5.exe").write_bytes(b"znver5")
        self.runner = launcher
        output = self.run_installer("/install")
        self.assertIn("larp-more-better desktop launcher", output)
        self.assertIn("larp.exe", output)
        self.assertIn("larp-znver5.exe", output)
        self.assertTrue((bin_dir / "xinput1_4.dll").is_file())
        self.assertTrue((bin_dir / "plugins" / "vise-menu.asi").is_file())
        self.assertFalse((root / "xinput1_4.dll").exists())
        self.assertIn(
            "Press Insert or F4 in-game to open the VISE Trainer Menu. TKL/60% keyboards: Settings -> Toggle Key.",
            output,
        )

        alone = self.root / "launcher only"
        alone.mkdir()
        alone_launcher = alone / "larp-launcher.exe"
        alone_launcher.write_bytes(b"launcher")
        self.runner = alone_launcher
        rejected = self.run_installer("/install", 1)
        self.assertIn("No runner executable was found", rejected)
        self.assertFalse((alone / "xinput1_4.dll").exists())
        self.assertFalse((alone / "bin").exists())

        forks = self.root / "forks"
        forks.mkdir()
        names = (
            "vesper-amd.exe", "Vesper.exe", "aura.exe", "scarlett.exe", "revictory.exe",
            "gimzzy.exe", "gimmzy.exe", "thanos.exe", "MiniXS.exe", "sousa.exe",
            "dilih.exe", "jaxe.exe", "LARPSLOP.exe", "vodka-rdna.exe",
        )
        for name in names:
            (forks / name).write_bytes(b"stub")
        self.runner = forks
        listed = self.run_installer("/install")
        for name in names:
            self.assertIn(name, listed)
        self.assertTrue((forks / "xinput1_4.dll").is_file())

    def test_non_vise_xinput_orig_is_preserved_across_upgrade_and_uninstall(self) -> None:
        custom = _manage_tests.build_minimal_pe64(["XInputGetState", "KelvaroqInit"])
        (self.runner / "xinput1_4.dll").write_bytes(custom)
        first = self.install("1")
        self.assertIn("Preserved custom xinput1_4.dll as xinput1_4_orig.dll", first)
        self.assertEqual((self.runner / "xinput1_4_orig.dll").read_bytes(), custom)
        self.assertEqual(self.read("xinput1_4.dll"), "proxy 1")
        manifest = json.loads(self.read(".vise-install-manifest.json"))
        record = manifest["preserved_xinput_orig"]
        self.assertEqual(record["path"], "xinput1_4_orig.dll")
        self.assertEqual(record["action"], "preserved")
        self.assertEqual(record["sha256"], hashlib.sha256(custom).hexdigest())

        self.install("2")
        self.assertEqual((self.runner / "xinput1_4_orig.dll").read_bytes(), custom)
        self.assertEqual(self.read("xinput1_4.dll"), "proxy 2")
        carried = json.loads(self.read(".vise-install-manifest.json"))
        self.assertEqual(carried["preserved_xinput_orig"]["sha256"], record["sha256"])

        self.write("xinput1_4.dll", "vise_proxy_ truekeys")
        kept = self.install("3")
        self.assertIn("Existing non-VISE xinput1_4_orig.dll left unchanged", kept)
        self.assertEqual((self.runner / "xinput1_4_orig.dll").read_bytes(), custom)
        self.assertEqual(self.read("xinput1_4.dll"), "proxy 3")

        for bak in self.runner.glob("xinput1_4.dll.pre-vise.bak*"):
            bak.unlink()
        restored = self.run_installer("/uninstall")
        self.assertIn("Restored pre-existing xinput1_4.dll from xinput1_4_orig.dll", restored)
        self.assertEqual((self.runner / "xinput1_4.dll").read_bytes(), custom)
        self.assertFalse(self.exists("xinput1_4_orig.dll"))

    def test_vise_xinput_is_not_copied_and_a_vise_orig_is_replaced(self) -> None:
        marked = b"\x00" + "vise_core.dll".encode("utf-16le")
        (self.runner / "xinput1_4.dll").write_bytes(marked)
        skipped = self.install("1")
        self.assertIn("Existing xinput1_4.dll is a VISE binary", skipped)
        self.assertIn("not copied to xinput1_4_orig.dll", skipped)
        self.assertFalse(self.exists("xinput1_4_orig.dll"))
        self.assertEqual((self.runner / "xinput1_4.dll.pre-vise.bak").read_bytes(), marked)
        self.assertNotIn("preserved_xinput_orig", json.loads(self.read(".vise-install-manifest.json")))

        self.run_installer("/uninstall")
        self.runner.joinpath("xinput1_4.dll").unlink()
        self.install("2")
        self.install("3")
        self.assertFalse(self.exists("xinput1_4_orig.dll"))
        self.assertEqual(self.read("xinput1_4.dll"), "proxy 3")
        self.assertNotIn("preserved_xinput_orig", json.loads(self.read(".vise-install-manifest.json")))

        export_pe = _manage_tests.build_minimal_pe64(["vise_xinput_proxy_marker"])
        (self.runner / "xinput1_4.dll").write_bytes(export_pe)
        exported = self.install("4")
        self.assertIn("is a VISE binary", exported)
        self.assertFalse(self.exists("xinput1_4_orig.dll"))
        self.assertEqual(self.read("xinput1_4.dll"), "proxy 4")

        self.write("xinput1_4.dll", "custom-after-vise-orig")
        (self.runner / "xinput1_4_orig.dll").write_bytes(b"VISE_XINPUT stale")
        replaced = self.install("5")
        self.assertIn("Replaced a VISE xinput1_4_orig.dll", replaced)
        self.assertEqual(self.read("xinput1_4_orig.dll"), "custom-after-vise-orig")
        self.assertEqual(self.read("xinput1_4.dll"), "proxy 5")
        record = json.loads(self.read(".vise-install-manifest.json"))["preserved_xinput_orig"]
        self.assertEqual(record["action"], "replaced_vise_orig")
        self.assertEqual(record["sha256"], hashlib.sha256(b"custom-after-vise-orig").hexdigest())

    def test_kerosene_update_check_disabled_on_upgrade_even_when_hotkeys_kept(self) -> None:
        self.make_bundle("1")
        settings = "plugins/Kerosene/settings.ini"
        self.write(settings, "; update_check=1\nUPDATE_CHECK = 1 ; nag\nclean_key=auto\nupdate_check=1\n")
        self.run_installer("/install", 0, "--keep-kerosene-hotkeys")
        self.assertEqual(self.read(settings), "; update_check=1\nUPDATE_CHECK = 0 ; nag\nclean_key=auto\nupdate_check=0\n")
        self.run_installer("/install")
        self.assertNotIn("update_check=1\n", self.read(settings).replace("; update_check=1\n", ""))
        raw = b"\xef\xbb\xbf; header\r\nupdate_check=1\r\nclean_key=auto\r\n"
        (self.runner / settings).write_bytes(raw)
        self.run_installer("/install", 0, "--keep-kerosene-hotkeys")
        self.assertEqual((self.runner / settings).read_bytes(), raw.replace(b"update_check=1", b"update_check=0"))


    def test_kerosene_auto_extra_hotkeys_are_neutralized(self) -> None:
        settings = "plugins/Kerosene/settings.ini"
        original = "; keep\nupdate_check=0\nmenu_key=auto\nclean_key=auto\nghost_key=F7\n"
        self.make_bundle("1")
        self.write(settings, original)
        kept = self.run_installer("/install", 0, "--keep-kerosene-hotkeys")
        self.assertIn("Kerosene auto hotkeys left in place", kept)
        self.assertEqual(self.read(settings), original)

        neutralized = self.run_installer("/install")
        self.assertIn("Set Kerosene auto extra hotkeys to none", neutralized)
        self.assertEqual(
            self.read(settings),
            "; keep\nupdate_check=0\nmenu_key=auto\nclean_key=none\nghost_key=F7\n",
        )
        manifest = json.loads(self.read(".vise-install-manifest.json"))
        self.assertNotIn("plugins/Kerosene/settings.ini", manifest["installed_files"])

        self.run_installer("/uninstall")
        settings_path = self.runner / settings
        if settings_path.exists():
            settings_path.unlink()
        archive = self.root / "kerosene-hotkeys.zip"
        self.make_mock_kerosene_zip(archive)
        self.make_bundle("2")
        (self.bundle / "ViceHook.dll").write_bytes(b"vise vicehook 2")
        created = self.run_installer("/install", 0, "-Menu", "kerosene", "-KeroseneZip", str(archive))
        self.assertIn("extra hotkeys set to none", created)
        ini = self.read(settings)
        self.assertIn("menu_key=auto", ini)
        self.assertIn("update_check=0", ini)
        self.assertNotIn("clean_key=auto", ini)
        for key in (
            "clean_key", "ghost_key", "noclip_key", "first_person_key", "waypoint_key",
            "undo_teleport_key", "auto_drive_key", "vehicle_jump_key",
            "restore_character_key", "spooner_key",
        ):
            self.assertIn(f"{key}=none", ini)
        self.assertEqual(self.read("plugins/Kerosene.asi"), "kerosene asi 0.12.0")


if __name__ == "__main__":
    unittest.main(verbosity=2)
