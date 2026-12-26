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

    # One-folder VISE mod package zip -> packages/<id>/ ONLY (zero duplication into mods/)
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
    assert set(installed_pkg) == {
        "packages/roblox_jason/vise.mod.json",
        "packages/roblox_jason/scripts/main.luau",
        "packages/roblox_jason/stream/addon/roblox_jason_head.zdr",
        "packages/roblox_jason/stream/addon/roblox_jason_head.ztyp",
        "packages/roblox_jason/textures/roblox_jason_diff.dgtex",
    }
    assert (runner / "packages" / "roblox_jason" / "stream" / "addon" / "roblox_jason_head.zdr").read_bytes() == b"RSC8HEAD"
    assert (runner / "packages" / "roblox_jason" / "textures" / "roblox_jason_diff.dgtex").read_bytes() == b"DGTXDIFF"
    assert not (runner / "mods" / "stream" / "roblox_jason").exists()
    assert not (runner / "mods" / "textures" / "roblox_jason_diff.dgtex").exists()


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


def test_inspect_package_contents_and_toggle_subitems(tmp_path) -> None:
    import json
    from vise_manager.mods import inspect_package_contents, toggle_asset, toggle_package_subitem

    runner = tmp_path / "runner"
    pkg = runner / "packages" / "com.vice.rig_pack"
    (pkg / "scripts" / "lib").mkdir(parents=True)
    (pkg / "plugins").mkdir(parents=True)
    (pkg / "stream" / "addon").mkdir(parents=True)
    (pkg / "stream" / ".disabled").mkdir(parents=True)
    (pkg / "textures").mkdir(parents=True)
    (pkg / "patches").mkdir(parents=True)
    (pkg / "overrides" / "common" / "data").mkdir(parents=True)
    (pkg / "assets").mkdir(parents=True)

    (pkg / "vise.mod.json").write_text(
        json.dumps(
            {
                "schema": "vise.mod.v1",
                "id": "com.vice.rig_pack",
                "name": "Vice Rig Pack",
                "version": "2.1.0",
                "entry": "scripts/main.luau",
                "plugins": ["plugins/rig_native.asi"],
                "load_order": 5,
            }
        ),
        encoding="utf-8",
    )
    (pkg / "scripts" / "main.luau").write_text("return true\n", encoding="utf-8")
    (pkg / "scripts" / "lib" / "helpers.luau").write_text("return {}\n", encoding="utf-8")
    (pkg / "plugins" / "rig_native.asi").write_bytes(b"MZ-DECLARED")
    (pkg / "plugins" / "sneaky.asi").write_bytes(b"MZ-UNDECLARED")
    (pkg / "stream" / "addon" / "head.zdr").write_bytes(b"RSC8HEAD")
    (pkg / "stream" / ".disabled" / "emote.zcd").write_bytes(b"RSC8ANIM")
    (pkg / "textures" / "diff.dgtex").write_bytes(b"DGTX1")
    (pkg / "patches" / "tune.vpatch.json").write_text("{}", encoding="utf-8")
    (pkg / "overrides" / "common" / "data" / "peds.meta").write_text("<xml/>", encoding="utf-8")
    (pkg / "assets" / "preview.png").write_bytes(b"PNG")

    info = inspect_package_contents(pkg, True)
    assert info["has_manifest"] is True
    assert info["id"] == "com.vice.rig_pack"
    assert info["name"] == "Vice Rig Pack"
    assert info["version"] == "2.1.0"
    assert info["entry"] == "scripts/main.luau"
    assert info["plugins"] == ["plugins/rig_native.asi"]
    assert info["load_order"] == 5
    assert info["counts"] == {
        "scripts": 2,
        "plugins": 2,
        "models": 1,
        "textures": 1,
        "anims": 1,
        "stream": 0,
        "patches": 1,
        "overrides": 1,
        "assets": 1,
        "total": 10,
    }

    by_rel = {(c["sub_category"], c["relative"]): c for c in info["children"]}
    assert by_rel[("scripts", "scripts/main.luau")]["toggleable"] is False
    assert by_rel[("scripts", "scripts/lib/helpers.luau")]["badge"] == "LUAU"
    assert by_rel[("plugins", "plugins/rig_native.asi")]["undeclared"] is False
    assert by_rel[("plugins", "plugins/sneaky.asi")]["undeclared"] is True
    assert by_rel[("plugins", "plugins/sneaky.asi")]["warning"]
    assert by_rel[("stream", "addon/head.zdr")]["enabled"] is True
    assert by_rel[("stream", "addon/head.zdr")]["toggleable"] is True
    assert by_rel[("stream", "emote.zcd")]["enabled"] is False
    assert by_rel[("stream", "emote.zcd")]["badge"] == "ANIM"
    assert by_rel[("textures", "diff.dgtex")]["badge"] == "TEXTURE"
    assert by_rel[("patches", "tune.vpatch.json")]["badge"] == "PATCH"
    assert by_rel[("overrides", "common/data/peds.meta")]["badge"] == "VFS"
    assert by_rel[("assets", "assets/preview.png")]["toggleable"] is False

    # Toggle sub-items on an active package (stream, textures, patches, overrides)
    t_stream = toggle_package_subitem(runner, "com.vice.rig_pack", "stream", "addon/head.zdr", False)
    assert t_stream["enabled"] is False
    assert (pkg / "stream" / ".disabled" / "addon" / "head.zdr").is_file()
    assert not (pkg / "stream" / "addon").exists()  # empty parent pruned

    t_tex = toggle_package_subitem(runner, "com.vice.rig_pack", "textures", "diff.dgtex", False)
    assert t_tex["enabled"] is False
    assert (pkg / "textures" / ".disabled" / "diff.dgtex").is_file()

    t_patch = toggle_package_subitem(runner, "com.vice.rig_pack", "patches", "tune.vpatch.json", False)
    assert t_patch["enabled"] is False
    assert (pkg / "patches" / ".disabled" / "tune.vpatch.json").is_file()

    t_ov = toggle_package_subitem(runner, "com.vice.rig_pack", "overrides", "common/data/peds.meta", False)
    assert t_ov["enabled"] is False
    assert (pkg / "overrides" / ".disabled" / "common" / "data" / "peds.meta").is_file()

    # Disable the whole package, then re-enable a sub-item inside packages/.disabled/<id>/!
    toggle_asset(runner, "package", "com.vice.rig_pack", False)
    disabled_pkg = runner / "packages" / ".disabled" / "com.vice.rig_pack"
    assert disabled_pkg.is_dir()
    t_re = toggle_package_subitem(runner, "com.vice.rig_pack", "stream", "addon/head.zdr", True)
    assert t_re["pkg_enabled"] is False
    assert t_re["enabled"] is True
    assert (disabled_pkg / "stream" / "addon" / "head.zdr").is_file()

    # Non-toggleable sub-categories and traversal refused
    for bad_args in (
        ("com.vice.rig_pack", "scripts", "main.luau", False),
        ("com.vice.rig_pack", "plugins", "rig_native.asi", False),
        ("com.vice.rig_pack", "assets", "preview.png", False),
        ("com.vice.rig_pack", "stream", "../escape.zdr", False),
        ("../evil", "stream", "addon/head.zdr", False),
        ("com.vice.rig_pack", "textures", "not_tex.png", False),
        ("com.vice.rig_pack", "patches", "not_patch.json", False),
        ("com.vice.rig_pack", "overrides", "flat.meta", False),
    ):
        with pytest.raises(ModToggleError):
            toggle_package_subitem(runner, *bad_args)


def test_toggle_asset_group_all_mixed_invalid_and_rollback(tmp_path, monkeypatch) -> None:
    import shutil as _shutil
    from vise_manager.mods import toggle_asset_group

    runner = tmp_path / "runner"
    (runner / "mods" / "stream" / "cars").mkdir(parents=True)
    (runner / "mods" / "stream" / ".disabled" / "cars").mkdir(parents=True)
    (runner / "mods" / "stream" / "cars" / "adder.zdr").write_bytes(b"A")
    (runner / "mods" / "stream" / "cars" / "cheetah.zdr").write_bytes(b"C")
    (runner / "mods" / "stream" / ".disabled" / "cars" / "banshee.zdr").write_bytes(b"B")

    group_items = [
        ("model", "cars/adder.zdr"),
        ("model", "cars/cheetah.zdr"),
        ("model", "cars/banshee.zdr"),
    ]

    # Mixed group -> enable all skips already-enabled adder/cheetah and enables banshee
    enabled_res = toggle_asset_group(runner, group_items, True)
    assert len(enabled_res) == 3
    assert all(item.enabled is True for item in enabled_res)
    assert (runner / "mods" / "stream" / "cars" / "banshee.zdr").read_bytes() == b"B"
    assert not (runner / "mods" / "stream" / ".disabled" / "cars").exists()

    # All-enabled -> disable all moves every file cleanly
    disabled_res = toggle_asset_group(runner, group_items, False)
    assert all(item.enabled is False for item in disabled_res)
    assert not (runner / "mods" / "stream" / "cars").exists()
    assert (runner / "mods" / "stream" / ".disabled" / "cars" / "adder.zdr").is_file()

    # Invalid item in batch must fail upfront with ZERO filesystem changes
    with pytest.raises(ModToggleError):
        toggle_asset_group(
            runner,
            [("model", "cars/adder.zdr"), ("model", "cars/missing.zdr")],
            True,
        )
    assert not (runner / "mods" / "stream" / "cars" / "adder.zdr").exists()
    assert (runner / "mods" / "stream" / ".disabled" / "cars" / "adder.zdr").is_file()

    with pytest.raises(ModToggleError):
        toggle_asset_group(runner, [], True)

    # Mid-batch move failure rolls back previously moved files atomically
    real_move = _shutil.move
    calls = {"count": 0}

    def flaky_move(src, dst):
        calls["count"] += 1
        if calls["count"] == 2:
            raise OSError("disk locked")
        return real_move(src, dst)

    monkeypatch.setattr("vise_manager.mods.shutil.move", flaky_move)
    with pytest.raises(ModToggleError, match="disk locked"):
        toggle_asset_group(runner, group_items, True)
    assert not (runner / "mods" / "stream" / "cars" / "adder.zdr").exists()
    assert (runner / "mods" / "stream" / ".disabled" / "cars" / "adder.zdr").read_bytes() == b"A"


def test_install_mod_file_auto_wrap_grouping_and_protection(tmp_path) -> None:
    import json
    import zipfile
    from vise_manager.mods import install_mod_file

    runner = tmp_path / "runner"
    runner.mkdir()
    staging = tmp_path / "zips"
    staging.mkdir()

    # 1. Manifest package with dotted id (matching mod_package.hpp)
    dotted_zip = staging / "dotted.zip"
    with zipfile.ZipFile(dotted_zip, "w") as zf:
        zf.writestr(
            "vise.mod.json",
            json.dumps({"schema": "vise.mod.v1", "id": "com.vice.drift.v2", "name": "Drift V2", "entry": "scripts/main.luau"}),
        )
        zf.writestr("scripts/main.luau", "return 1\n")
    written = install_mod_file(runner, dotted_zip)
    assert "packages/com.vice.drift.v2/vise.mod.json" in written
    assert "packages/com.vice.drift.v2/scripts/main.luau" in written

    # 2. Protected core file rejected at ANY depth inside any ZIP
    for bad_name, entry in (
        ("deep_core.zip", "mods/sub/deep/vise_core.dll"),
        ("preset_ini.zip", "my_preset/preset.json"),
    ):
        zpath = staging / bad_name
        with zipfile.ZipFile(zpath, "w") as zf:
            if bad_name == "preset_ini.zip":
                zf.writestr("my_preset/preset.json", "{}")
                zf.writestr("my_preset/nested/vise.ini", "[vise]\n")
            else:
                zf.writestr(entry, b"EVIL")
        with pytest.raises(ModToggleError, match="protected"):
            install_mod_file(runner, zpath)

    # 3. Non-manifest ZIP with top-level stream/ & textures/ -> auto-generated vise.mod.json in packages/
    auto_dirs_zip = staging / "vice_cars_pack.zip"
    with zipfile.ZipFile(auto_dirs_zip, "w") as zf:
        zf.writestr("stream/cheetah.zdr", b"RSC8CAR")
        zf.writestr("textures/cheetah.dgtex", b"DGTXCAR")
    res_auto = install_mod_file(runner, auto_dirs_zip)
    assert "packages/vice_cars_pack/vise.mod.json" in res_auto
    assert "packages/vice_cars_pack/stream/cheetah.zdr" in res_auto
    assert "packages/vice_cars_pack/textures/cheetah.dgtex" in res_auto
    auto_meta = json.loads((runner / "packages" / "vice_cars_pack" / "vise.mod.json").read_text(encoding="utf-8"))
    assert auto_meta == {
        "schema": "vise.mod.v1",
        "id": "vice_cars_pack",
        "name": "Vice Cars Pack",
        "version": "1.0.0",
    }

    # 4. Non-manifest ZIP mixing flat stream + patch without .asi -> auto-wrapped package
    mixed_zip = staging / "neon_kit.zip"
    with zipfile.ZipFile(mixed_zip, "w") as zf:
        zf.writestr("neon_car.zdr", b"RSC8NEON")
        zf.writestr("neon.vpatch.json", "{}")
    res_mixed = install_mod_file(runner, mixed_zip)
    assert "packages/neon_kit/vise.mod.json" in res_mixed
    assert "packages/neon_kit/stream/neon_car.zdr" in res_mixed
    assert "packages/neon_kit/patches/neon.vpatch.json" in res_mixed

    # 5. >= 2 loose stream files with addon/ immediate parent preserved -> mods/stream/<slug>/addon/...
    addon_zip = staging / "lucia_outfit.zip"
    with zipfile.ZipFile(addon_zip, "w") as zf:
        zf.writestr("lucia_outfit/addon/lucia_top.zdr", b"TOP")
        zf.writestr("lucia_outfit/addon/lucia_top.ztyp", b"TYP")
    res_addon = install_mod_file(runner, addon_zip)
    assert set(res_addon) == {
        "mods/stream/lucia_outfit/addon/lucia_top.zdr",
        "mods/stream/lucia_outfit/addon/lucia_top.ztyp",
    }

    # 6. >= 2 flat stream files -> mods/stream/<slug>/...
    multi_stream = staging / "wheel_pack.zip"
    with zipfile.ZipFile(multi_stream, "w") as zf:
        zf.writestr("wheel_a.zdr", b"WA")
        zf.writestr("wheel_b.zdr", b"WB")
    assert set(install_mod_file(runner, multi_stream)) == {
        "mods/stream/wheel_pack/wheel_a.zdr",
        "mods/stream/wheel_pack/wheel_b.zdr",
    }

    # 7. >= 2 .dgtex textures -> mods/textures/<slug>/...
    multi_tex = staging / "hd_roads.zip"
    with zipfile.ZipFile(multi_tex, "w") as zf:
        zf.writestr("asphalt.dgtex", b"D1")
        zf.writestr("curb.dgtex", b"D2")
    assert set(install_mod_file(runner, multi_tex)) == {
        "mods/textures/hd_roads/asphalt.dgtex",
        "mods/textures/hd_roads/curb.dgtex",
    }

    # 8. >= 2 .vpatch.json files (no preset.json) -> mods/patches/<slug>/...
    multi_patch = staging / "weather_tweaks.zip"
    with zipfile.ZipFile(multi_patch, "w") as zf:
        zf.writestr("rain.vpatch.json", "{}")
        zf.writestr("fog.vpatch.json", "{}")
    assert set(install_mod_file(runner, multi_patch)) == {
        "mods/patches/weather_tweaks/rain.vpatch.json",
        "mods/patches/weather_tweaks/fog.vpatch.json",
    }

    # 9. Single-file ZIP flat routing remains unchanged
    single_zip = staging / "one_model.zip"
    with zipfile.ZipFile(single_zip, "w") as zf:
        zf.writestr("single_car.zdr", b"ONE")
    assert install_mod_file(runner, single_zip) == ["mods/stream/single_car.zdr"]


def test_install_mod_file_real_world_layouts_and_security_parity(tmp_path) -> None:
    import json
    import zipfile
    from vise_manager.mods import install_mod_file

    runner = tmp_path / "runner"
    runner.mkdir()
    staging = tmp_path / "zips"
    staging.mkdir()

    # 1. Flat .asi + .ini + locales/ + skipped dev/doc/macOS junk files
    asi_zip = staging / "exhaust.zip"
    with zipfile.ZipFile(asi_zip, "w") as zf:
        zf.writestr("BetterExhaust.asi", b"MZ-EXH")
        zf.writestr("BetterExhaust.ini", "[cfg]\nval=1\n")
        zf.writestr("locales/en.json", "{}")
        zf.writestr("README.md", "# Readme")
        zf.writestr("helper.py", "print(1)")
        zf.writestr("BetterExhaust.pdb", b"PDB")
        zf.writestr("__MACOSX/._BetterExhaust.asi", b"MAC")
    skipped: list[str] = []
    installed = install_mod_file(runner, asi_zip, skipped_out=skipped)
    assert set(installed) == {
        "plugins/BetterExhaust.asi",
        "plugins/BetterExhaust.ini",
        "plugins/locales/en.json",
    }
    assert set(skipped) == {"README.md", "helper.py", "BetterExhaust.pdb", "__MACOSX/._BetterExhaust.asi"}

    # 2. ViceHook mods/*.asi + mods/*.ini + bundled ViceHook.dll skipped + mods/<ModData>/ kept
    vh_zip = staging / "cool_vicehook.zip"
    with zipfile.ZipFile(vh_zip, "w") as zf:
        zf.writestr("mods/CoolMod.asi", b"MZ-VH")
        zf.writestr("mods/CoolMod.ini", "[cool]\n")
        zf.writestr("mods/ViceHook.dll", b"MZ-LOADER")
        zf.writestr("mods/CoolModData/weapons.txt", "gun=1\n")
    skipped_vh: list[str] = []
    installed_vh = install_mod_file(runner, vh_zip, skipped_out=skipped_vh)
    assert set(installed_vh) == {
        "plugins/CoolMod.asi",
        "plugins/CoolMod.ini",
        "mods/CoolModData/weapons.txt",
    }
    assert skipped_vh == ["mods/ViceHook.dll"]
    assert not (runner / "mods" / "ViceHook.dll").exists()

    # 3. Larp/mods/ wrapper layout
    larp_zip = staging / "leonida_fpv.zip"
    with zipfile.ZipFile(larp_zip, "w") as zf:
        zf.writestr("Larp/mods/LeonidaFPV.asi", b"MZ-FPV")
        zf.writestr("Larp/mods/LeonidaFPV.ini", "[fpv]\n")
        zf.writestr("Larp/dinput8.dll", b"MZ-DINP")
    skipped_larp: list[str] = []
    installed_larp = install_mod_file(runner, larp_zip, skipped_out=skipped_larp)
    assert set(installed_larp) == {"plugins/LeonidaFPV.asi", "plugins/LeonidaFPV.ini"}
    assert skipped_larp == ["Larp/dinput8.dll"]

    # 4. Flat .luau with lib/ + assets wraps cleanly into packages/<slug>/
    luau_pkg_zip = staging / "mini_hud.zip"
    with zipfile.ZipFile(luau_pkg_zip, "w") as zf:
        zf.writestr("main.luau", "return true\n")
        zf.writestr("lib/math.luau", "return {}\n")
        zf.writestr("assets/icon.png", b"\x89PNG")
    installed_luau_pkg = install_mod_file(runner, luau_pkg_zip)
    assert set(installed_luau_pkg) == {
        "packages/mini_hud/vise.mod.json",
        "packages/mini_hud/scripts/main.luau",
        "packages/mini_hud/scripts/lib/math.luau",
        "packages/mini_hud/assets/icon.png",
    }
    meta = json.loads((runner / "packages" / "mini_hud" / "vise.mod.json").read_text(encoding="utf-8"))
    assert meta["entry"] == "scripts/main.luau"

    # 5. Archive containing ONLY dev/doc files or blocked executables is refused
    dev_only = staging / "dev_only.zip"
    with zipfile.ZipFile(dev_only, "w") as zf:
        zf.writestr("README.md", "hi")
        zf.writestr("tool.py", "pass")
        zf.writestr("notes.txt", "notes")
    with pytest.raises(ModToggleError, match="No installable mod files"):
        install_mod_file(runner, dev_only)

    bad_exe = staging / "has_exe.zip"
    with zipfile.ZipFile(bad_exe, "w") as zf:
        zf.writestr("Good.asi", b"MZ")
        zf.writestr("setup.exe", b"MZ-EXE")
    with pytest.raises(ModToggleError, match="Blocked executable"):
        install_mod_file(runner, bad_exe)
    assert not (runner / "plugins" / "Good.asi").exists()

    # 6. Bare protected foreign loaders / executables refused
    for bare in ("dinput8.dll", "ScriptHookV.dll", "ViceHook.dll", "SHA256SUMS.txt", "evil.bat"):
        f = staging / bare
        f.write_bytes(b"BAD")
        with pytest.raises(ModToggleError):
            install_mod_file(runner, f)


def test_grouped_loose_asset_count_collapses_stream_addon_folder(tmp_path: Path) -> None:
    from vise_manager.bridge import ManagerBridge
    from vise_manager.mods import count_grouped_loose_assets, list_assets, summarize_existing_mods

    runner = tmp_path / "runner_grouped"
    addon = runner / "mods" / "stream" / "addon"
    addon.mkdir(parents=True)
    for i in range(60):
        (addon / f"prop_{i:03d}.zdr").write_bytes(b"RSC8")
    (addon / "meta.zmap").write_bytes(b"ZMAP")
    (runner / "mods" / "stream" / "addon" / "car_pack").mkdir()
    for i in range(5):
        (runner / "mods" / "stream" / "addon" / "car_pack" / f"car_{i}.zdr").write_bytes(b"RSC8")
    (runner / "packages" / "parq").mkdir(parents=True)
    (runner / "packages" / "parq" / "vise.mod.json").write_text(
        '{"schema":"vise.mod.v1","id":"parq","name":"Parq","version":"0.4.4","entry":"scripts/main.luau"}',
        encoding="utf-8",
    )
    (runner / "plugins").mkdir(parents=True)
    (runner / "plugins" / "Custom.asi").write_bytes(b"MZ")
    (runner / "scripts").mkdir(parents=True)
    (runner / "scripts" / "hud.luau").write_text("return true\n", encoding="utf-8")
    (runner / "larp.exe").write_bytes(b"MZ")

    assets = list_assets(runner)
    # 2 loose buckets (mods/stream/addon + mods/stream/addon/car_pack), not 66 raw files.
    assert count_grouped_loose_assets(assets) == 2

    summary = summarize_existing_mods(runner)
    assert summary["models"] == 65
    assert summary["stream"] == 1
    assert summary["packages"] == 1
    assert summary["grouped_loose_assets"] == 2
    assert summary["grouped_total"] == 5  # 1 plugin + 1 script + 1 package + 2 grouped loose

    bridge = ManagerBridge(
        env={"LOCALAPPDATA": str(tmp_path / "local"), "APPDATA": str(tmp_path / "roaming")},
        settings_path=tmp_path / "local" / "VISE" / "manager-settings.json",
    )
    added = bridge.add_custom_runner_path(str(runner))
    assert added["ok"] is True
    inst = next(i for i in added["state"]["installs"] if i["runner_dir"].lower() == str(runner.resolve()).lower())
    assert inst["loose_asset_count"] == 2
    assert inst["asset_count"] == 3  # 1 package + 2 grouped loose items
    assert inst["raw_asset_file_count"] == 66
    assert inst["existing_mod_count"] == 5
