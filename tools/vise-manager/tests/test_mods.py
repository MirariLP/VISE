"""Tests for vise_manager.mods (plugin/script toggles and proxy switch)."""

from __future__ import annotations

import pytest

from vise_manager.mods import (
    is_proxy_enabled,
    list_plugins,
    list_scripts,
    set_proxy_enabled,
    toggle_plugin,
    toggle_script,
)
from vise_manager.models import ModToggleError, PluginItem, ScriptItem


def test_list_plugins_enabled_and_disabled(make_runner):
    runner = make_runner()
    (runner / "plugins" / ".disabled").mkdir()
    (runner / "plugins" / ".disabled" / "old.asi").write_bytes(b"asi:old")
    (runner / "plugins" / ".disabled" / "readme.txt").write_text("x", encoding="utf-8")
    (runner / "plugins" / "notes.json").write_text("{}", encoding="utf-8")
    (runner / "plugins" / "sub").mkdir()
    (runner / "plugins" / "sub" / "nested.asi").write_bytes(b"nested")

    items = list_plugins(runner)
    assert all(isinstance(item, PluginItem) for item in items)
    assert [(i.name, i.enabled) for i in items] == [
        ("hello.asi", True),
        ("vise-luau.asi", True),
        ("vise-menu.asi", True),
        ("old.asi", False),
    ]
    assert items[0].path == runner / "plugins" / "hello.asi"
    assert items[0].size == len(b"asi:hello.asi")
    assert items[-1].path == runner / "plugins" / ".disabled" / "old.asi"


def test_list_scripts_ignores_lib_and_other_folders(make_runner):
    runner = make_runner()
    (runner / "scripts" / "lib").mkdir()
    (runner / "scripts" / "lib" / "helper.luau").write_text("return 1\n", encoding="utf-8")
    (runner / "scripts" / "examples").mkdir()
    (runner / "scripts" / "examples" / "demo.luau").write_text("print('demo')\n", encoding="utf-8")
    (runner / "scripts" / ".disabled").mkdir()
    (runner / "scripts" / ".disabled" / "off.luau").write_text("print('off')\n", encoding="utf-8")
    (runner / "scripts" / "readme.txt").write_text("x", encoding="utf-8")

    items = list_scripts(runner)
    assert all(isinstance(item, ScriptItem) for item in items)
    assert [(i.name, i.enabled, i.relative) for i in items] == [
        ("example.luau", True, "example.luau"),
        ("off.luau", False, "off.luau"),
    ]
    assert items[0].is_module is False
    assert items[0].path == runner / "scripts" / "example.luau"
    assert items[0].size == (runner / "scripts" / "example.luau").stat().st_size
    assert items[1].path == runner / "scripts" / ".disabled" / "off.luau"


def test_list_missing_dirs_returns_empty(tmp_path):
    assert list_plugins(tmp_path / "nope") == []
    assert list_scripts(tmp_path / "nope") == []
    empty = tmp_path / "runner"
    empty.mkdir()
    assert list_plugins(empty) == []
    assert list_scripts(empty) == []


def test_toggle_plugin_disable_and_enable(make_runner):
    runner = make_runner()
    original = (runner / "plugins" / "hello.asi").read_bytes()

    disabled = toggle_plugin(runner, "hello.asi", False)
    assert disabled.enabled is False
    assert disabled.name == "hello.asi"
    assert disabled.path == runner / "plugins" / ".disabled" / "hello.asi"
    assert not (runner / "plugins" / "hello.asi").exists()
    assert (runner / "plugins" / ".disabled" / "hello.asi").read_bytes() == original
    assert disabled.size == len(original)

    enabled = toggle_plugin(runner, "hello.asi", True)
    assert enabled.enabled is True
    assert enabled.path == runner / "plugins" / "hello.asi"
    assert (runner / "plugins" / "hello.asi").read_bytes() == original
    assert not (runner / "plugins" / ".disabled" / "hello.asi").exists()


def test_toggle_plugin_creates_disabled_dir_and_completes_extension(make_runner):
    runner = make_runner()
    assert not (runner / "plugins" / ".disabled").exists()
    item = toggle_plugin(runner, "hello", False)
    assert item.name == "hello.asi"
    assert item.enabled is False
    assert (runner / "plugins" / ".disabled" / "hello.asi").is_file()

    item = toggle_plugin(runner, "hello", True)
    assert item.enabled is True
    assert (runner / "plugins" / "hello.asi").is_file()


def test_toggle_plugin_refuses_bad_names(make_runner):
    runner = make_runner()
    before = sorted(p.name for p in (runner / "plugins").iterdir())
    for bad in (
        "",
        "   ",
        "../evil.asi",
        "..\\evil.asi",
        "sub/evil.asi",
        "sub\\evil.asi",
        "C:evil.asi",
        "evil.txt",
        ".hidden.asi",
        "CON.asi",
        "nul.asi",
        "a..b.asi",
        "evil.asi.",
        "bad\x00.asi",
        "bad\n.asi",
    ):
        with pytest.raises(ModToggleError):
            toggle_plugin(runner, bad, False)
    assert sorted(p.name for p in (runner / "plugins").iterdir()) == before


def test_toggle_plugin_missing_source_raises(make_runner):
    runner = make_runner()
    with pytest.raises(ModToggleError):
        toggle_plugin(runner, "missing.asi", False)
    with pytest.raises(ModToggleError):
        toggle_plugin(runner, "missing.asi", True)
    # Enabling an already-enabled plugin has no disabled source.
    with pytest.raises(ModToggleError):
        toggle_plugin(runner, "hello.asi", True)


def test_toggle_plugin_refuses_to_clobber(make_runner):
    runner = make_runner()
    (runner / "plugins" / ".disabled").mkdir()
    active = runner / "plugins" / "hello.asi"
    disabled = runner / "plugins" / ".disabled" / "hello.asi"
    disabled.write_bytes(b"disabled copy")
    active_bytes = active.read_bytes()

    with pytest.raises(ModToggleError):
        toggle_plugin(runner, "hello.asi", False)
    with pytest.raises(ModToggleError):
        toggle_plugin(runner, "hello.asi", True)

    assert active.read_bytes() == active_bytes
    assert disabled.read_bytes() == b"disabled copy"


def test_toggle_script_disable_enable_and_refusals(make_runner):
    runner = make_runner()
    original = (runner / "scripts" / "example.luau").read_bytes()
    (runner / "scripts" / "lib").mkdir()
    (runner / "scripts" / "lib" / "helper.luau").write_text("return 1\n", encoding="utf-8")

    item = toggle_script(runner, "example.luau", False)
    assert isinstance(item, ScriptItem)
    assert item.enabled is False
    assert item.name == "example.luau"
    assert item.relative == "example.luau"
    assert item.path == runner / "scripts" / ".disabled" / "example.luau"
    assert not (runner / "scripts" / "example.luau").exists()
    assert (runner / "scripts" / ".disabled" / "example.luau").read_bytes() == original
    assert (runner / "scripts" / "lib" / "helper.luau").is_file()

    item = toggle_script(runner, "example.luau", True)
    assert item.enabled is True
    assert item.path == runner / "scripts" / "example.luau"
    assert (runner / "scripts" / "example.luau").read_bytes() == original

    for bad in ("../example.luau", "sub/example.luau", "example.txt", ".hidden.luau", ""):
        with pytest.raises(ModToggleError):
            toggle_script(runner, bad, False)
    with pytest.raises(ModToggleError):
        toggle_script(runner, "missing.luau", False)
    with pytest.raises(ModToggleError):
        toggle_script(runner, "helper.luau", False)  # scripts/lib is not top-level


def test_toggle_script_refuses_to_clobber(make_runner):
    runner = make_runner()
    (runner / "scripts" / ".disabled").mkdir()
    active = runner / "scripts" / "example.luau"
    disabled = runner / "scripts" / ".disabled" / "example.luau"
    disabled.write_bytes(b"disabled script")
    active_bytes = active.read_bytes()

    with pytest.raises(ModToggleError):
        toggle_script(runner, "example.luau", False)
    with pytest.raises(ModToggleError):
        toggle_script(runner, "example.luau", True)
    assert active.read_bytes() == active_bytes
    assert disabled.read_bytes() == b"disabled script"


def test_proxy_toggle_roundtrip(make_runner):
    runner = make_runner(enabled=True)
    original = (runner / "xinput1_4.dll").read_bytes()
    assert is_proxy_enabled(runner) is True

    assert set_proxy_enabled(runner, False) is False
    assert is_proxy_enabled(runner) is False
    assert not (runner / "xinput1_4.dll").exists()
    assert (runner / "xinput1_4.dll.off").read_bytes() == original

    # Idempotent disable when already disabled.
    assert set_proxy_enabled(runner, False) is False

    assert set_proxy_enabled(runner, True) is True
    assert is_proxy_enabled(runner) is True
    assert (runner / "xinput1_4.dll").read_bytes() == original
    assert not (runner / "xinput1_4.dll.off").exists()

    # Idempotent enable when already enabled.
    assert set_proxy_enabled(runner, True) is True


def test_proxy_toggle_from_disabled_runner(make_runner):
    runner = make_runner(enabled=False)
    assert is_proxy_enabled(runner) is False
    assert set_proxy_enabled(runner, True) is True
    assert (runner / "xinput1_4.dll").is_file()
    assert not (runner / "xinput1_4.dll.off").exists()


def test_proxy_toggle_refuses_to_clobber(make_runner):
    runner = make_runner(enabled=True)
    active = runner / "xinput1_4.dll"
    off = runner / "xinput1_4.dll.off"
    off.write_bytes(b"off copy")
    active_bytes = active.read_bytes()

    with pytest.raises(ModToggleError):
        set_proxy_enabled(runner, True)
    with pytest.raises(ModToggleError):
        set_proxy_enabled(runner, False)

    assert active.read_bytes() == active_bytes
    assert off.read_bytes() == b"off copy"
    # With both files present, the proxy is not considered cleanly enabled.
    assert is_proxy_enabled(runner) is False


def test_proxy_toggle_missing_files_and_runner(tmp_path):
    runner = tmp_path / "empty"
    runner.mkdir()
    with pytest.raises(ModToggleError):
        set_proxy_enabled(runner, False)
    with pytest.raises(ModToggleError):
        set_proxy_enabled(runner, True)

    with pytest.raises(ModToggleError):
        set_proxy_enabled(tmp_path / "does-not-exist", False)
    with pytest.raises(ModToggleError):
        set_proxy_enabled(tmp_path / "does-not-exist", True)


def test_install_mod_file_routes_single_files_and_zips(tmp_path: Path) -> None:
    import zipfile
    from vise_manager.mods import install_mod_file

    runner = tmp_path / "runner"
    runner.mkdir()
    staging = tmp_path / "drops"
    staging.mkdir()

    # Single files by extension
    asi = staging / "cool.asi"
    asi.write_bytes(b"MZ")
    luau = staging / "radar.luau"
    luau.write_text("print(1)\n", encoding="utf-8")
    dgtex = staging / "road.dgtex"
    dgtex.write_bytes(b"DGTX")
    vpatch = staging / "handling.vpatch.json"
    vpatch.write_text("{}", encoding="utf-8")
    zdr = staging / "adder.zdr"
    zdr.write_bytes(b"RSC8")

    assert install_mod_file(runner, asi) == ["plugins/cool.asi"]
    assert install_mod_file(runner, luau) == ["scripts/radar.luau"]
    assert install_mod_file(runner, dgtex) == ["mods/textures/road.dgtex"]
    assert install_mod_file(runner, vpatch) == ["mods/patches/handling.vpatch.json"]
    assert install_mod_file(runner, zdr) == ["mods/stream/adder.zdr"]

    # Duplicate without overwrite raises ModToggleError
    with pytest.raises(ModToggleError):
        install_mod_file(runner, asi, overwrite=False)
    assert install_mod_file(runner, asi, overwrite=True) == ["plugins/cool.asi"]

    # Preset pack zip -> mods/patches/<slug>/
    preset_zip = staging / "fast-cars.zip"
    with zipfile.ZipFile(preset_zip, "w") as zf:
        zf.writestr("fast-cars/preset.json", '{"schema":"vise.xml_preset.v1"}')
        zf.writestr("fast-cars/speed.vpatch.json", "{}")
    installed_preset = install_mod_file(runner, preset_zip)
    assert "mods/patches/fast-cars/preset.json" in installed_preset
    assert (runner / "mods" / "patches" / "fast-cars" / "speed.vpatch.json").is_file()

    # Structured zip -> plugins/ and scripts/
    struct_zip = staging / "pack.zip"
    with zipfile.ZipFile(struct_zip, "w") as zf:
        zf.writestr("plugins/extra.asi", b"MZ")
        zf.writestr("scripts/helper.luau", b"return 1")
    installed_struct = install_mod_file(runner, struct_zip)
    assert set(installed_struct) == {"plugins/extra.asi", "scripts/helper.luau"}

    # Traversal zip rejected
    bad_zip = staging / "evil.zip"
    with zipfile.ZipFile(bad_zip, "w") as zf:
        zf.writestr("../pwn.dll", b"bad")
    with pytest.raises(ModToggleError):
        install_mod_file(runner, bad_zip)

    # One-folder VISE mod package zip -> packages/<id>/ + projected stream/ & textures/
    pkg_zip = staging / "roblox_jason-v1.0.0.zip"
    with zipfile.ZipFile(pkg_zip, "w") as zf:
        zf.writestr(
            "roblox_jason/vise.mod.json",
            '{"schema":"vise.mod.v1","id":"roblox_jason","name":"Roblox Jason","entry":"scripts/main.luau"}',
        )
        zf.writestr("roblox_jason/scripts/main.luau", "return true\n")
        zf.writestr("roblox_jason/stream/addon/roblox_jason_head.zdr", b"RSC8HEAD")
        zf.writestr("roblox_jason/stream/addon/roblox_jason_head.ztyp", b"RSC8TYP")
        zf.writestr("roblox_jason/textures/roblox_jason_diff.dgtex", b"DGTXDIFF")
    installed_pkg = install_mod_file(runner, pkg_zip)
    assert "packages/roblox_jason/vise.mod.json" in installed_pkg
    assert "packages/roblox_jason/scripts/main.luau" in installed_pkg
    assert "mods/stream/roblox_jason/addon/roblox_jason_head.zdr" in installed_pkg
    assert "mods/stream/roblox_jason/addon/roblox_jason_head.ztyp" in installed_pkg
    assert "mods/textures/roblox_jason_diff.dgtex" in installed_pkg
    assert (runner / "mods" / "stream" / "roblox_jason" / "addon" / "roblox_jason_head.zdr").read_bytes() == b"RSC8HEAD"
    assert (runner / "mods" / "textures" / "roblox_jason_diff.dgtex").read_bytes() == b"DGTXDIFF"


def test_list_toggle_and_summarize_existing_models_and_assets(tmp_path: Path) -> None:
    from vise_manager.mods import list_assets, summarize_existing_mods, toggle_asset

    runner = tmp_path / "runner"
    (runner / "mods" / "stream" / "vehicles").mkdir(parents=True)
    (runner / "mods" / "stream" / "vehicles" / "cheetah.zdr").write_bytes(b"RSC8CAR")
    (runner / "mods" / "stream" / "custom_anim.zcd").write_bytes(b"RSC8ANIM")
    (runner / "mods" / "stream" / "README.txt").write_text("ignore me", encoding="utf-8")
    (runner / "mods" / "textures").mkdir(parents=True)
    (runner / "mods" / "textures" / "vice_roads.dgtex").write_bytes(b"DGTEX")
    (runner / "mods" / "common" / "data").mkdir(parents=True)
    (runner / "mods" / "common" / "data" / "handling.meta").write_text("<xml/>", encoding="utf-8")
    (runner / "packages" / "jason_rig").mkdir(parents=True)
    (runner / "packages" / "jason_rig" / "vise.mod.json").write_text(
        '{"schema":"vise.mod.v1","id":"jason_rig","name":"Jason Custom Rig","version":"1.2.0","entry":"scripts/main.luau"}',
        encoding="utf-8",
    )
    (runner / "plugins").mkdir(parents=True)
    (runner / "plugins" / "vise-menu.asi").write_bytes(b"CORE")
    (runner / "plugins" / "custom_trainer.asi").write_bytes(b"USER")
    (runner / "scripts").mkdir(parents=True)
    (runner / "scripts" / "freecam.luau").write_text("print('ok')\n", encoding="utf-8")

    assets = list_assets(runner)
    by_rel = {(a.category, a.relative): a for a in assets}
    assert ("model", "vehicles/cheetah.zdr") in by_rel
    assert ("anim", "custom_anim.zcd") in by_rel
    assert ("texture", "vice_roads.dgtex") in by_rel
    assert ("package", "jason_rig") in by_rel
    assert by_rel[("package", "jason_rig")].name == "Jason Custom Rig"
    assert by_rel[("package", "jason_rig")].detail == "v1.2.0"
    assert ("override", "common/data/handling.meta") in by_rel
    assert not any("README.txt" in a.name for a in assets)

    summary = summarize_existing_mods(runner)
    assert summary["models"] == 1
    assert summary["anims"] == 1
    assert summary["textures"] == 1
    assert summary["packages"] == 1
    assert summary["overrides"] == 1
    assert summary["user_plugins"] == 1
    assert summary["scripts"] == 1
    assert summary["total"] == 7

    # Toggle a 3D model off -> mods/stream/.disabled/vehicles/cheetah.zdr, then back on
    off = toggle_asset(runner, "model", "vehicles/cheetah.zdr", False)
    assert off.enabled is False
    assert (runner / "mods" / "stream" / ".disabled" / "vehicles" / "cheetah.zdr").read_bytes() == b"RSC8CAR"
    assert not (runner / "mods" / "stream" / "vehicles" / "cheetah.zdr").exists()

    on = toggle_asset(runner, "model", "vehicles/cheetah.zdr", True)
    assert on.enabled is True
    assert (runner / "mods" / "stream" / "vehicles" / "cheetah.zdr").read_bytes() == b"RSC8CAR"

    # Toggle a texture and a package off and back on
    tex_off = toggle_asset(runner, "texture", "vice_roads.dgtex", False)
    assert tex_off.enabled is False
    assert (runner / "mods" / "textures" / ".disabled" / "vice_roads.dgtex").is_file()
    assert toggle_asset(runner, "texture", "vice_roads.dgtex", True).enabled is True

    pkg_off = toggle_asset(runner, "package", "jason_rig", False)
    assert pkg_off.enabled is False
    assert (runner / "packages" / ".disabled" / "jason_rig" / "vise.mod.json").is_file()
    assert toggle_asset(runner, "package", "jason_rig", True).enabled is True

    # Traversal and reserved names refused
    with pytest.raises(ModToggleError):
        toggle_asset(runner, "model", "../evil.zdr", False)
    with pytest.raises(ModToggleError):
        toggle_asset(runner, "override", "stream/cheetah.zdr", False)
