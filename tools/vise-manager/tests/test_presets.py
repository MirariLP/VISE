"""Tests for vise_manager.presets (manifest scan, state, patch conflicts)."""

from __future__ import annotations

import importlib.util
import json
import random
import shutil
import sys
from functools import lru_cache
from pathlib import Path
from typing import Any

import pytest

from vise_manager import presets as presets_module
from vise_manager.models import (
    PRESET_MANIFEST_SCHEMA,
    PRESET_STATE_SCHEMA,
    PresetConflict,
    PresetError,
    PresetInfo,
)
from vise_manager.presets import (
    detect_patch_conflicts,
    patch_conflicts,
    save_preset_state,
    scan_presets,
    set_preset_enabled,
)

REPO_ROOT = Path(__file__).resolve().parents[3]
VPATCH_CHECK = REPO_ROOT / "tools" / "vpatch_check.py"
EXAMPLES = REPO_ROOT / "examples"


@lru_cache(maxsize=1)
def _vpc() -> Any:
    """Import the repository's tools/vpatch_check.py directly by path."""
    spec = importlib.util.spec_from_file_location("vise_manager_test_vpatch_check", VPATCH_CHECK)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


def _conflict_tuples(conflicts: list[Any]) -> list[tuple[str, str, str, str, str, str]]:
    return [
        (c.target, c.path, c.field, c.mod_a, c.mod_b, c.detail)
        for c in conflicts
    ]


def _vpc_conflicts_from_documents(documents: list[tuple[str, dict[str, Any]]]) -> list[Any]:
    vpc = _vpc()
    parsed = []
    for source, document in documents:
        doc, errors = vpc.parse_patch_text(json.dumps(document), source)
        assert not errors, errors
        assert doc is not None
        parsed.append(doc)
    return vpc.find_conflicts(parsed)


def _vpc_conflicts_from_dir(root: Path) -> list[Any]:
    vpc = _vpc()
    docs, messages, error_count = vpc.load_documents([str(root)], directories_only=True)
    assert error_count == 0, messages
    return vpc.find_conflicts(docs)


def _patch_doc(
    mod: str,
    target: str,
    ops: list[dict[str, Any]],
    priority: int = 0,
) -> dict[str, Any]:
    return {
        "schema": "vise.xml_patch.v1",
        "mod": mod,
        "priority": priority,
        "target": target,
        "ops": ops,
    }


def _write_preset(
    mods_root: Path,
    relative_dir: str,
    manifest: dict[str, Any] | None = None,
    *,
    patches: dict[str, dict[str, Any]] | None = None,
    raw_manifest: str | bytes | None = None,
) -> Path:
    folder = mods_root / relative_dir if relative_dir else mods_root
    folder.mkdir(parents=True, exist_ok=True)
    manifest_path = folder / "preset.json"
    if raw_manifest is not None:
        if isinstance(raw_manifest, bytes):
            manifest_path.write_bytes(raw_manifest)
        else:
            manifest_path.write_text(raw_manifest, encoding="utf-8", newline="")
    else:
        assert manifest is not None
        manifest_path.write_text(json.dumps(manifest), encoding="utf-8", newline="")
    for name, document in (patches or {}).items():
        (folder / name).write_text(json.dumps(document), encoding="utf-8", newline="")
    return folder


def _preset_manifest(preset_id: str, **overrides: Any) -> dict[str, Any]:
    manifest: dict[str, Any] = {
        "schema": PRESET_MANIFEST_SCHEMA,
        "id": preset_id,
        "title": preset_id.title(),
        "patches": ["patch.vpatch.json"],
    }
    manifest.update(overrides)
    return manifest


def _copy_tuning_demo(mods_root: Path) -> None:
    shutil.copytree(EXAMPLES / "tuning-presets-demo", mods_root / "patches")


# ---------------------------------------------------------------------------
# Manifest scanning
# ---------------------------------------------------------------------------


def test_scan_examples_defaults_and_radio_groups(tmp_path):
    mods = tmp_path / "mods"
    _copy_tuning_demo(mods)
    presets = scan_presets(mods)
    assert all(isinstance(p, PresetInfo) for p in presets)
    assert [p.id for p in presets] == ["arcade-drift", "hardcore-police", "stealth-witness"]

    by_id = {p.id: p for p in presets}
    arcade = by_id["arcade-drift"]
    assert arcade.title == "Arcade Drift"
    assert arcade.description.startswith("Scales top speed")
    assert arcade.group == ""
    assert arcade.conflicts_with == []
    assert arcade.default_enabled is False
    assert arcade.enabled is False
    assert arcade.relative_dir == "patches/arcade-drift"
    assert arcade.preset_dir == mods / "patches" / "arcade-drift"
    assert arcade.patches == ["handling.vpatch.json"]
    assert arcade.missing_patches == []

    hardcore = by_id["hardcore-police"]
    assert hardcore.group == "wanted-witness"
    assert hardcore.conflicts_with == ["stealth-witness"]
    assert hardcore.default_enabled is False
    assert hardcore.enabled is False
    assert hardcore.relative_dir == "patches/hardcore-police"

    stealth = by_id["stealth-witness"]
    assert stealth.group == "wanted-witness"
    assert stealth.conflicts_with == ["hardcore-police"]
    assert stealth.default_enabled is True
    assert stealth.enabled is True
    assert stealth.relative_dir == "patches/stealth-witness"


def test_scan_missing_root_returns_empty(tmp_path):
    assert scan_presets(tmp_path / "does-not-exist") == []
    file_root = tmp_path / "not-a-dir"
    file_root.write_text("x", encoding="utf-8")
    assert scan_presets(file_root) == []


def test_scan_state_overlay_and_radio_exclusion(tmp_path):
    mods = tmp_path / "mods"
    _write_preset(mods, "patches/alpha", _preset_manifest("alpha", group="g", default_enabled=True))
    _write_preset(mods, "patches/beta", _preset_manifest("beta", group="g", default_enabled=True))
    _write_preset(mods, "patches/gamma", _preset_manifest("gamma", group="g", default_enabled=False))
    _write_preset(mods, "patches/solo", _preset_manifest("solo", default_enabled=True))

    state_path = mods / ".vise_presets.json"

    def write_state(enabled: dict[str, Any], schema: str = PRESET_STATE_SCHEMA) -> None:
        state_path.write_text(
            json.dumps({"schema": schema, "enabled": enabled}),
            encoding="utf-8",
        )

    def enabled_map() -> dict[str, bool]:
        return {p.id: p.enabled for p in scan_presets(mods)}

    # No state: defaults, radio group keeps only the lowest id.
    assert enabled_map() == {
        "alpha": True,
        "beta": False,
        "gamma": False,
        "solo": True,
    }

    # Explicit-on beta beats default-on alpha even though beta has a higher id.
    write_state({"beta": True})
    assert enabled_map() == {
        "alpha": False,
        "beta": True,
        "gamma": False,
        "solo": True,
    }

    # Several explicit-on entries: lowest id wins.
    write_state({"alpha": True, "beta": True})
    assert enabled_map() == {
        "alpha": True,
        "beta": False,
        "gamma": False,
        "solo": True,
    }

    # Explicit off entries turn everything in the group off.
    write_state({"alpha": False, "beta": False, "gamma": False})
    assert enabled_map() == {
        "alpha": False,
        "beta": False,
        "gamma": False,
        "solo": True,
    }

    # Ungrouped preset can be turned off independently.
    write_state({"solo": False})
    assert enabled_map() == {
        "alpha": True,
        "beta": False,
        "gamma": False,
        "solo": False,
    }

    # Explicit-on gamma (default off) turns default-on alpha off.
    write_state({"gamma": True})
    assert enabled_map() == {
        "alpha": False,
        "beta": False,
        "gamma": True,
        "solo": True,
    }


def test_scan_invalid_state_falls_back_to_defaults(tmp_path):
    mods = tmp_path / "mods"
    _write_preset(mods, "patches/alpha", _preset_manifest("alpha", default_enabled=True))
    state_path = mods / ".vise_presets.json"

    def state() -> dict[str, bool]:
        return {p.id: p.enabled for p in scan_presets(mods)}

    # Wrong schema -> ignored.
    state_path.write_text(
        json.dumps({"schema": "vise.xml_preset_state.v2", "enabled": {"alpha": False}}),
        encoding="utf-8",
    )
    assert state() == {"alpha": True}

    # Malformed JSON -> ignored.
    state_path.write_text("{not json", encoding="utf-8")
    assert state() == {"alpha": True}

    # Wrong "enabled" type -> ignored.
    state_path.write_text(
        json.dumps({"schema": PRESET_STATE_SCHEMA, "enabled": []}),
        encoding="utf-8",
    )
    assert state() == {"alpha": True}

    # Non-bool entries are skipped individually.
    state_path.write_text(
        json.dumps({"schema": PRESET_STATE_SCHEMA, "enabled": {"alpha": "no"}}),
        encoding="utf-8",
    )
    assert state() == {"alpha": True}

    # Unknown ids are ignored.
    state_path.write_text(
        json.dumps({"schema": PRESET_STATE_SCHEMA, "enabled": {"unknown": False}}),
        encoding="utf-8",
    )
    assert state() == {"alpha": True}

    # Oversized state file is ignored.
    state_path.write_text(
        json.dumps(
            {
                "schema": PRESET_STATE_SCHEMA,
                "enabled": {"alpha": False, "padding": "x" * 70000},
            }
        ),
        encoding="utf-8",
    )
    assert state() == {"alpha": True}

    # Duplicate keys are rejected by the parser -> defaults.
    state_path.write_text(
        '{"schema":"vise.xml_preset_state.v1","enabled":{"alpha":true,"alpha":false}}',
        encoding="utf-8",
    )
    assert state() == {"alpha": True}


def test_scan_manifest_validation_and_skips(tmp_path):
    mods = tmp_path / "mods"
    good_patch = _patch_doc("good", "common:/data/x.meta", [])

    # Valid baseline, plus a valid manifest with an empty group, a BOM manifest,
    # a manifest with missing patches and two duplicate-id manifests.
    _write_preset(
        mods,
        "patches/good",
        _preset_manifest("good"),
        patches={"patch.vpatch.json": good_patch},
    )
    _write_preset(
        mods,
        "patches/empty-group",
        _preset_manifest("empty-group", group=""),
        patches={"patch.vpatch.json": good_patch},
    )
    _write_preset(
        mods,
        "patches/bom",
        raw_manifest=(
            b"\xef\xbb\xbf"
            + json.dumps(_preset_manifest("bom")).encode("utf-8")
        ),
        patches={"patch.vpatch.json": good_patch},
    )
    _write_preset(
        mods,
        "patches/missing",
        _preset_manifest("missing", patches=["present.vpatch.json", "absent.vpatch.json"]),
        patches={"present.vpatch.json": good_patch},
    )
    _write_preset(mods, "patches/dup_a", _preset_manifest("dupid"))
    _write_preset(mods, "patches/dup_z", _preset_manifest("dupid"))

    # Root-level preset.json: relative_dir is "".
    _write_preset(
        mods,
        "",
        _preset_manifest("root-preset"),
        patches={"patch.vpatch.json": good_patch},
    )

    invalid_cases: dict[str, dict[str, Any] | str | bytes] = {
        "wrong-schema": _preset_manifest("wrong-schema", schema="vise.xml_preset.v2"),
        "upper-id": _preset_manifest("Upper"),
        "leading-hyphen": _preset_manifest("-bad"),
        "long-id": _preset_manifest("a" * 65),
        "empty-title": _preset_manifest("empty-title", title=""),
        "long-title": _preset_manifest("long-title", title="t" * 256),
        "control-title": _preset_manifest("control-title", title="bad\n"),
        "long-description": _preset_manifest("long-description", description="d" * 1025),
        "control-description": _preset_manifest("control-description", description="bad\x7f"),
        "bad-group": _preset_manifest("bad-group", group="Bad Group"),
        "upper-group": _preset_manifest("upper-group", group="Good"),
        "bad-default": _preset_manifest("bad-default", default_enabled="yes"),
        "no-patches": _preset_manifest("no-patches", patches=None),
        "empty-patches": _preset_manifest("empty-patches", patches=[]),
        "wrong-ext": _preset_manifest("wrong-ext", patches=["a.json"]),
        "traversal-patch": _preset_manifest("traversal-patch", patches=["../a.vpatch.json"]),
        "slash-patch": _preset_manifest("slash-patch", patches=["sub/a.vpatch.json"]),
        "dup-patch": _preset_manifest(
            "dup-patch", patches=["a.vpatch.json", "a.vpatch.json"]
        ),
        "nonstring-patch": _preset_manifest("nonstring-patch", patches=[3]),
        "not-object": "[1, 2]",
        "malformed-json": "{",
        "duplicate-key": (
            '{"schema":"vise.xml_preset.v1","id":"dup-key","id":"dup-key",'
            '"title":"T","patches":["a.vpatch.json"]}'
        ),
        "oversized": _preset_manifest("oversized", description="x" * 70000),
    }
    for folder, manifest in invalid_cases.items():
        if isinstance(manifest, dict):
            # dict with patches=None means omit the field entirely
            cleaned = {k: v for k, v in manifest.items() if v is not None}
            _write_preset(mods, f"patches/invalid_{folder}", cleaned)
        elif isinstance(manifest, str):
            _write_preset(mods, f"patches/invalid_{folder}", raw_manifest=manifest)
        else:
            _write_preset(mods, f"patches/invalid_{folder}", raw_manifest=manifest)

    # Dot directories are skipped.
    _write_preset(mods, "patches/.hidden", _preset_manifest("dot-hidden"))
    _write_preset(mods, ".hidden-root", _preset_manifest("dot-root"))

    # Depth boundary: 8 directory levels below mods_root are scanned, 9 are not.
    # mods_root / patches (1) / l1 (2) ... l7 (8) -> found
    found_deep = mods.joinpath("patches", *[f"l{i}" for i in range(1, 8)])
    _write_preset(mods, found_deep.relative_to(mods).as_posix(), _preset_manifest("deep-ok"))
    # mods_root / patches (1) / m1 (2) ... m8 (9) -> skipped
    skipped_deep = mods.joinpath("patches", *[f"m{i}" for i in range(1, 9)])
    _write_preset(mods, skipped_deep.relative_to(mods).as_posix(), _preset_manifest("deep-no"))

    presets = scan_presets(mods)
    ids = [p.id for p in presets]
    assert ids == [
        "bom",
        "dupid",
        "empty-group",
        "good",
        "deep-ok",
        "missing",
        "root-preset",
    ]
    by_id = {p.id: p for p in presets}

    assert by_id["root-preset"].relative_dir == ""
    assert by_id["root-preset"].preset_dir == mods
    assert by_id["empty-group"].group == ""
    assert by_id["bom"].title == "Bom"
    assert by_id["missing"].missing_patches == [
        "absent.vpatch.json"
    ]
    assert by_id["good"].missing_patches == []
    assert by_id["bom"].missing_patches == []
    assert by_id["root-preset"].missing_patches == []
    assert by_id["dupid"].relative_dir == "patches/dup_a"
    assert by_id["dupid"].missing_patches == ["patch.vpatch.json"]


def test_scan_skips_symlinked_directories(tmp_path):
    real = tmp_path / "real"
    _write_preset(real, "preset", _preset_manifest("linked"))
    mods = tmp_path / "mods"
    mods.mkdir()
    try:
        (mods / "linked").symlink_to(real / "preset", target_is_directory=True)
    except (OSError, NotImplementedError) as exc:
        if sys.platform != "win32" or getattr(exc, "winerror", None) != 1314:
            pytest.skip("symlinks are not available on this system")
        # Exercise the same traversal boundary with an unprivileged directory junction.
        import _winapi
        _winapi.CreateJunction(str(real / "preset"), str(mods / "linked"))
        assert (mods / "linked" / "preset.json").is_file()
    assert scan_presets(mods) == []


# ---------------------------------------------------------------------------
# State saving and toggling
# ---------------------------------------------------------------------------


def _dummy_preset(preset_id: str, enabled: bool, group: str = "") -> PresetInfo:
    return PresetInfo(
        id=preset_id,
        title=preset_id.title(),
        description="",
        group=group,
        conflicts_with=[],
        default_enabled=enabled,
        enabled=enabled,
        preset_dir=Path("."),
        relative_dir="",
        patches=[],
        missing_patches=[],
    )


def test_save_preset_state_atomic_compact_sorted(tmp_path):
    mods = tmp_path / "mods"
    mods.mkdir()
    presets = [
        _dummy_preset("beta", True),
        _dummy_preset("alpha", False),
        _dummy_preset("gamma", True),
    ]
    destination = save_preset_state(mods, presets)
    expected_path = mods / ".vise_presets.json"
    assert destination == expected_path
    assert destination.read_bytes() == (
        b'{"schema":"vise.xml_preset_state.v1",'
        b'"enabled":{"alpha":false,"beta":true,"gamma":true}}'
    )
    assert not (mods / ".vise_presets.json.tmp").exists()

    # Overwriting writes the new state atomically and still leaves no .tmp.
    presets[0].enabled = False
    save_preset_state(mods, presets)
    assert destination.read_bytes() == (
        b'{"schema":"vise.xml_preset_state.v1",'
        b'"enabled":{"alpha":false,"beta":false,"gamma":true}}'
    )
    assert not (mods / ".vise_presets.json.tmp").exists()


def test_save_preset_state_failure_cleans_tmp_and_keeps_old(tmp_path, monkeypatch):
    mods = tmp_path / "mods"
    mods.mkdir()
    state_path = mods / ".vise_presets.json"
    state_path.write_bytes(b"old-state")

    def fail_replace(src, dst):
        raise OSError("replace failed")

    monkeypatch.setattr(presets_module.os, "replace", fail_replace)
    with pytest.raises(PresetError):
        save_preset_state(mods, [_dummy_preset("alpha", True)])

    assert state_path.read_bytes() == b"old-state"
    assert not (mods / ".vise_presets.json.tmp").exists()


def test_save_preset_state_rejects_file_mods_root(tmp_path):
    mods = tmp_path / "mods"
    mods.write_text("not a dir", encoding="utf-8")
    with pytest.raises(PresetError):
        save_preset_state(mods, [])


def test_set_preset_enabled_flow(tmp_path):
    mods = tmp_path / "mods"
    _copy_tuning_demo(mods)
    state_path = mods / ".vise_presets.json"

    with pytest.raises(PresetError):
        set_preset_enabled(mods, "unknown-id", True)
    assert not state_path.exists()

    refreshed = set_preset_enabled(mods, "hardcore-police", True)
    assert {p.id: p.enabled for p in refreshed} == {
        "arcade-drift": False,
        "hardcore-police": True,
        "stealth-witness": False,
    }
    assert state_path.read_bytes() == (
        b'{"schema":"vise.xml_preset_state.v1",'
        b'"enabled":{"arcade-drift":false,"hardcore-police":true,'
        b'"stealth-witness":false}}'
    )

    refreshed = set_preset_enabled(mods, "stealth-witness", True)
    assert {p.id: p.enabled for p in refreshed} == {
        "arcade-drift": False,
        "hardcore-police": False,
        "stealth-witness": True,
    }

    # Ungrouped preset can be enabled alongside the group winner.
    refreshed = set_preset_enabled(mods, "arcade-drift", True)
    assert {p.id: p.enabled for p in refreshed} == {
        "arcade-drift": True,
        "hardcore-police": False,
        "stealth-witness": True,
    }

    before = state_path.read_bytes()
    with pytest.raises(PresetError):
        set_preset_enabled(mods, "nope", False)
    assert state_path.read_bytes() == before

    refreshed = set_preset_enabled(mods, "stealth-witness", False)
    assert {p.id: p.enabled for p in refreshed} == {
        "arcade-drift": True,
        "hardcore-police": False,
        "stealth-witness": False,
    }


# ---------------------------------------------------------------------------
# Conflict detection & parity with tools/vpatch_check.py
# ---------------------------------------------------------------------------


def test_patch_conflicts_examples_parity(tmp_path):
    mods = tmp_path / "mods"
    _copy_tuning_demo(mods)
    ours = detect_patch_conflicts(mods)
    expected = _vpc_conflicts_from_dir(mods)
    assert len(ours) == 6
    assert _conflict_tuples(ours) == _conflict_tuples(expected)
    assert all(isinstance(c, PresetConflict) for c in ours)

    # Spot check field/detail naming and sources.
    assert ours[0].field == "#text"
    assert ours[0].detail == "set_text"
    assert ours[1].field == "#text"
    assert ours[1].detail == "bitset overlap"
    assert ours[0].source_a == "patches/stealth-witness/witness.vpatch.json"
    assert ours[0].source_b == "patches/hardcore-police/police.vpatch.json"
    assert ours[0].target == "common:/data/tune/wanted.meta"


def test_patch_conflicts_xml_patch_demo_parity(tmp_path):
    mods = tmp_path / "mods"
    shutil.copytree(EXAMPLES / "xml-patch-demo" / "mods", mods)
    ours = detect_patch_conflicts(mods)
    expected = _vpc_conflicts_from_dir(mods)
    assert _conflict_tuples(ours) == _conflict_tuples(expected)
    assert ours == []


def test_patch_conflicts_priority_mod_and_target_ordering():
    documents = [
        (
            "p/zeta.vpatch.json",
            _patch_doc(
                "zeta",
                "common:/data/b.meta",
                [{"op": "set_text", "path": "P", "value": "1"}],
                priority=1,
            ),
        ),
        (
            "p/alpha.vpatch.json",
            _patch_doc(
                "alpha",
                "common:/data/b.meta",
                [{"op": "set_text", "path": "P", "value": "1"}],
                priority=10,
            ),
        ),
        (
            "p/beta.vpatch.json",
            _patch_doc(
                "beta",
                "common:/data/b.meta",
                [{"op": "set_text", "path": "P", "value": "1"}],
                priority=1,
            ),
        ),
        (
            "p/aaa.vpatch.json",
            _patch_doc(
                "aaa",
                "common:/data/a.meta",
                [{"op": "set_text", "path": "Q", "value": "1"}],
                priority=0,
            ),
        ),
        (
            "p/bbb.vpatch.json",
            _patch_doc(
                "bbb",
                "common:/data/a.meta",
                [{"op": "set_text", "path": "Q", "value": "1"}],
                priority=0,
            ),
        ),
    ]
    ours = patch_conflicts(documents)
    expected = _vpc_conflicts_from_documents(documents)
    assert _conflict_tuples(ours) == _conflict_tuples(expected)
    assert [
        (c.target, c.mod_a, c.mod_b) for c in ours
    ] == [
        ("common:/data/a.meta", "aaa", "bbb"),
        ("common:/data/b.meta", "beta", "zeta"),
        ("common:/data/b.meta", "zeta", "alpha"),
    ]


def test_patch_conflicts_op_rules():
    target = "common:/data/x.meta"
    documents = [
        (
            "modA.vpatch.json",
            _patch_doc(
                "modA",
                target,
                [
                    {"op": "set_attr", "path": "Node", "attr": "value", "value": "1"},
                    {"op": "set_attr", "path": "Node", "attr": "other", "value": "1"},
                    {"op": "set_text", "path": "TextNode", "value": "1"},
                    {"op": "bitset_set", "path": "Flags", "mask": "0x01"},
                    {"op": "bitset_set", "path": "Flags", "mask": "0x02"},
                    {"op": "bitset_clear", "path": "Bits", "attr": "mask", "mask": "0x01"},
                    {"op": "scale_attr", "path": "Scaled", "attr": "value", "factor": 2},
                    {"op": "add_attr", "path": "Added", "attr": "value", "delta": 1},
                    {"op": "append_child", "path": "Parent", "xml": "<Item>x</Item>"},
                    {
                        "op": "upsert_item",
                        "path": "Parent",
                        "match_child": "Id",
                        "xml": "<Item><Id>1</Id></Item>",
                    },
                    {"op": "remove_node", "path": "Gone"},
                ],
                priority=1,
            ),
        ),
        (
            "modB.vpatch.json",
            _patch_doc(
                "modB",
                target,
                [
                    {"op": "set_attr", "path": "Node", "attr": "value", "value": "2"},
                    {"op": "set_attr", "path": "Node", "attr": "value", "value": "3"},
                    {"op": "set_attr", "path": "Node", "attr": "other", "value": "2"},
                    {"op": "set_text", "path": "TextNode", "value": "2"},
                    {"op": "set_text", "path": "Node", "value": "2"},
                    {"op": "bitset_set", "path": "Flags", "mask": "0x02"},
                    {"op": "bitset_clear", "path": "Flags", "mask": "0x01"},
                    {"op": "bitset_set", "path": "Bits", "attr": "mask", "mask": "0x01"},
                    {"op": "bitset_set", "path": "Bits", "mask": "0x01"},
                    {"op": "scale_attr", "path": "Scaled", "attr": "value", "factor": 2},
                    {"op": "add_attr", "path": "Added", "attr": "value", "delta": 2},
                    {"op": "append_child", "path": "Parent", "xml": "<Item>z</Item>"},
                    {
                        "op": "upsert_item",
                        "path": "Parent",
                        "match_child": "Id",
                        "xml": "<Item><Id>2</Id></Item>",
                    },
                    {"op": "remove_node", "path": "Gone"},
                ],
                priority=2,
            ),
        ),
        (
            "modC.vpatch.json",
            _patch_doc(
                "modC",
                target,
                [
                    {"op": "set_attr", "path": "Node", "attr": "value", "value": "4"},
                    {"op": "remove_node", "path": "TextNode"},
                ],
                priority=3,
            ),
        ),
    ]
    ours = patch_conflicts(documents)
    expected = _vpc_conflicts_from_documents(documents)
    assert _conflict_tuples(ours) == _conflict_tuples(expected)
    assert [
        (c.path, c.field, c.mod_a, c.mod_b, c.detail) for c in ours
    ] == [
        ("Node", "@value", "modA", "modB", "set_attr"),
        ("Node", "@other", "modA", "modB", "set_attr"),
        ("TextNode", "#text", "modA", "modB", "set_text"),
        ("Flags", "#text", "modA", "modB", "bitset overlap"),
        ("Bits", "@mask", "modA", "modB", "bitset overlap"),
        ("Gone", "#node", "modA", "modB", "remove_node"),
        ("Node", "@value", "modB", "modC", "set_attr"),
    ]
    assert [(c.source_a, c.source_b) for c in ours] == [
        ("modA.vpatch.json", "modB.vpatch.json"),
        ("modA.vpatch.json", "modB.vpatch.json"),
        ("modA.vpatch.json", "modB.vpatch.json"),
        ("modA.vpatch.json", "modB.vpatch.json"),
        ("modA.vpatch.json", "modB.vpatch.json"),
        ("modA.vpatch.json", "modB.vpatch.json"),
        ("modB.vpatch.json", "modC.vpatch.json"),
    ]


def _assert_conflict_parity(documents: list[tuple[str, dict[str, Any]]]) -> list[PresetConflict]:
    ours = patch_conflicts(documents)
    expected = _vpc_conflicts_from_documents(documents)
    assert _conflict_tuples(ours) == _conflict_tuples(expected)
    return ours


def test_patch_conflicts_bitset_variants():
    target = "common:/data/bits.meta"

    # set vs set (even overlapping) is not a conflict
    documents = [
        (
            "a.vpatch.json",
            _patch_doc(
                "modA",
                target,
                [{"op": "bitset_set", "path": "Flags", "mask": "0x0F"}],
            ),
        ),
        (
            "b.vpatch.json",
            _patch_doc(
                "modB",
                target,
                [{"op": "bitset_set", "path": "Flags", "mask": "255"}],
            ),
        ),
    ]
    assert _assert_conflict_parity(documents) == []

    # clear vs clear is not a conflict
    documents = [
        (
            "a.vpatch.json",
            _patch_doc(
                "modA",
                target,
                [{"op": "bitset_clear", "path": "Flags", "mask": "0x0F"}],
            ),
        ),
        (
            "b.vpatch.json",
            _patch_doc(
                "modB",
                target,
                [{"op": "bitset_clear", "path": "Flags", "mask": "0x0F"}],
            ),
        ),
    ]
    assert _assert_conflict_parity(documents) == []

    # set vs clear overlap (hex vs decimal) -> one conflict with #text field
    documents = [
        (
            "a.vpatch.json",
            _patch_doc(
                "modA",
                target,
                [{"op": "bitset_set", "path": "Flags", "mask": "0x0F"}],
            ),
        ),
        (
            "b.vpatch.json",
            _patch_doc(
                "modB",
                target,
                [{"op": "bitset_clear", "path": "Flags", "mask": "1"}],
            ),
        ),
    ]
    conflicts = _assert_conflict_parity(documents)
    assert [
        (c.mod_a, c.mod_b, c.detail, c.field, c.path) for c in conflicts
    ] == [("modA", "modB", "bitset overlap", "#text", "Flags")]

    # clear vs set non-overlapping -> no conflict
    documents = [
        (
            "a.vpatch.json",
            _patch_doc(
                "modA",
                target,
                [{"op": "bitset_clear", "path": "Flags", "mask": "0x0F"}],
            ),
        ),
        (
            "b.vpatch.json",
            _patch_doc(
                "modB",
                target,
                [{"op": "bitset_set", "path": "Flags", "mask": "0x10"}],
            ),
        ),
    ]
    assert _assert_conflict_parity(documents) == []

    # attr bitsets use "@attr" and never collide with text bitsets
    documents = [
        (
            "a.vpatch.json",
            _patch_doc(
                "modA",
                target,
                [
                    {
                        "op": "bitset_clear",
                        "path": "Bits",
                        "attr": "mask",
                        "mask": "0x01",
                    }
                ],
            ),
        ),
        (
            "b.vpatch.json",
            _patch_doc(
                "modB",
                target,
                [
                    {"op": "bitset_set", "path": "Bits", "mask": "0x01"},
                    {"op": "bitset_set", "path": "Bits", "attr": "mask", "mask": "0x01"},
                ],
            ),
        ),
    ]
    conflicts = _assert_conflict_parity(documents)
    assert [(c.mod_a, c.mod_b, c.field) for c in conflicts] == [
        ("modA", "modB", "@mask")
    ]

    # Same mod across patch files does not conflict with itself, but its
    # aggregated bits still collide with another mod; source_a is the file
    # that touched the overlapping bit.
    documents = [
        (
            "a1.vpatch.json",
            _patch_doc(
                "modA",
                target,
                [{"op": "bitset_set", "path": "Flags", "mask": "0x01"}],
            ),
        ),
        (
            "a2.vpatch.json",
            _patch_doc(
                "modA",
                target,
                [{"op": "bitset_set", "path": "Flags", "mask": "0x02"}],
            ),
        ),
        (
            "b.vpatch.json",
            _patch_doc(
                "modB",
                target,
                [
                    {"op": "bitset_clear", "path": "Flags", "mask": "0x02"},
                    {"op": "bitset_clear", "path": "Flags", "mask": "0x04"},
                ],
            ),
        ),
    ]
    conflicts = _assert_conflict_parity(documents)
    assert [(c.mod_a, c.mod_b, c.detail) for c in conflicts] == [
        ("modA", "modB", "bitset overlap")
    ]
    assert conflicts[0].source_a == "a2.vpatch.json"
    assert conflicts[0].source_b == "b.vpatch.json"


def test_patch_conflicts_cross_write_sequence():
    target = "common:/data/seq.meta"
    documents = [
        (
            "a.vpatch.json",
            _patch_doc(
                "modA",
                target,
                [{"op": "set_attr", "path": "N", "attr": "value", "value": "1"}],
            ),
        ),
        (
            "b.vpatch.json",
            _patch_doc(
                "modB",
                target,
                [{"op": "set_attr", "path": "N", "attr": "value", "value": "2"}],
                priority=1,
            ),
        ),
        (
            "c.vpatch.json",
            _patch_doc(
                "modC",
                target,
                [{"op": "set_attr", "path": "N", "attr": "value", "value": "3"}],
                priority=2,
            ),
        ),
        (
            "a2.vpatch.json",
            _patch_doc(
                "modA",
                target,
                [{"op": "set_attr", "path": "N", "attr": "value", "value": "4"}],
                priority=3,
            ),
        ),
    ]
    ours = patch_conflicts(documents)
    expected = _vpc_conflicts_from_documents(documents)
    assert _conflict_tuples(ours) == _conflict_tuples(expected)
    assert [(c.mod_a, c.mod_b) for c in ours] == [
        ("modA", "modB"),
        ("modB", "modC"),
        ("modC", "modA"),
    ]


def test_patch_conflicts_skips_invalid_documents():
    target = "common:/data/x.meta"
    baseline = _patch_doc(
        "aaa",
        target,
        [{"op": "set_attr", "path": "Node", "attr": "value", "value": "1"}],
    )
    invalid_docs: list[dict[str, Any]] = [
        {"schema": "vise.xml_patch.v2", **baseline},
        {k: v for k, v in baseline.items() if k != "mod"},
        {**baseline, "target": "not-a-vfs-path"},
        {**baseline, "priority": True},
        {**baseline, "ops": [{"op": "set_attr", "path": "Node", "attr": "value"}]},
        {**baseline, "ops": [{"op": "bitset_set", "path": "Node", "mask": "zzz"}]},
        {**baseline, "ops": [{"op": "append_child", "path": "Node", "xml": "<Item>"}]},
    ]
    documents = [("anchor.vpatch.json", baseline)]
    for index, doc in enumerate(invalid_docs):
        documents.append((f"invalid{index}.vpatch.json", doc))
    assert patch_conflicts(documents) == []

    valid_other = _patch_doc(
        "zzz",
        target,
        [{"op": "set_attr", "path": "Node", "attr": "value", "value": "2"}],
    )
    documents.append(("zzz.vpatch.json", valid_other))
    ours = patch_conflicts(documents)
    expected = _vpc_conflicts_from_documents(
        [("anchor.vpatch.json", baseline), ("zzz.vpatch.json", valid_other)]
    )
    assert _conflict_tuples(ours) == _conflict_tuples(expected)
    assert len(ours) == 1
    assert (ours[0].mod_a, ours[0].mod_b) == ("aaa", "zzz")


def test_patch_conflicts_validation_parity():
    vpc = _vpc()
    target = "common:/data/x.meta"
    baseline = _patch_doc(
        "aaa",
        target,
        [{"op": "set_attr", "path": "Node", "attr": "value", "value": "1"}],
    )
    base_doc, base_errors = vpc.parse_patch_text(json.dumps(baseline), "base.vpatch.json")
    assert not base_errors and base_doc is not None

    def candidate(op: dict[str, Any]) -> dict[str, Any]:
        return _patch_doc(
            "zzz",
            target,
            [op, {"op": "set_attr", "path": "Node", "attr": "value", "value": "2"}],
        )

    candidates: list[dict[str, Any]] = [
        # valid ops / fragments
        candidate({"op": "set_attr", "path": "Node", "attr": "other", "value": "2"}),
        candidate({"op": "set_text", "path": "Node", "value": "x"}),
        candidate({"op": "remove_node", "path": "Node"}),
        candidate({"op": "bitset_set", "path": "Node", "mask": "0x1"}),
        candidate({"op": "bitset_clear", "path": "Node", "attr": "flags", "mask": "3"}),
        candidate({"op": "scale_attr", "path": "Node", "attr": "value", "factor": 1.5}),
        candidate({"op": "add_attr", "path": "Node", "attr": "value", "delta": 0.5}),
        candidate({"op": "append_child", "path": "P", "xml": "  <Item>ok</Item>  "}),
        candidate({"op": "append_child", "path": "P", "xml": "<Item a='1'>&amp;&#65;</Item>"}),
        candidate(
            {
                "op": "upsert_item",
                "path": "P",
                "match_child": "Id",
                "xml": "<Item><Id>1</Id></Item>",
            }
        ),
        candidate({"op": "set_text", "path": "Item[text()=]", "value": "x"}),
        candidate({"op": "set_text", "path": "Item[@a=b][0]", "value": "x"}),
        # invalid selectors
        candidate({"op": "set_text", "path": "/Node", "value": "x"}),
        candidate({"op": "set_text", "path": "Node/", "value": "x"}),
        candidate({"op": "set_text", "path": "Node//Child", "value": "x"}),
        candidate({"op": "set_text", "path": "Node[", "value": "x"}),
        candidate({"op": "set_text", "path": "Node[01]", "value": "x"}),
        candidate({"op": "set_text", "path": "Node[@=x]", "value": "x"}),
        candidate({"op": "set_text", "path": "Node[=x]", "value": "x"}),
        # invalid op requirements / types
        {"schema": "vise.xml_patch.v1", "mod": "zzz", "target": target, "ops": [{"op": "set_attr", "path": "Node", "attr": "", "value": "2"}]},
        candidate({"op": "set_attr", "path": "Node", "attr": "value"}),
        candidate({"op": "scale_attr", "path": "Node", "attr": "value"}),
        candidate({"op": "add_attr", "path": "Node", "attr": "value"}),
        candidate({"op": "set_text", "path": "Node"}),
        candidate({"op": "bitset_set", "path": "Node"}),
        candidate({"op": "bitset_set", "path": "Node", "mask": ""}),
        candidate({"op": "bitset_set", "path": "Node", "mask": "0x"}),
        candidate({"op": "bitset_set", "path": "Node", "mask": "-1"}),
        candidate({"op": "unknown_op", "path": "Node"}),
        candidate({"op": "set_attr", "path": "Node", "attr": 1, "value": "2"}),
        candidate({"op": "scale_attr", "path": "Node", "attr": "value", "factor": True}),
        candidate({"op": "scale_attr", "path": "Node", "attr": "value", "factor": float("nan")}),
        candidate({"op": "scale_attr", "path": "Node", "attr": "value", "factor": 1, "min": 5, "max": 1}),
        # invalid XML fragments
        candidate({"op": "append_child", "path": "P", "xml": ""}),
        candidate({"op": "append_child", "path": "P", "xml": "text only"}),
        candidate({"op": "append_child", "path": "P", "xml": "<Item>"}),
        candidate({"op": "append_child", "path": "P", "xml": "<Item></Other>"}),
        candidate({"op": "append_child", "path": "P", "xml": "<Item/><Item/>"}),
        candidate({"op": "append_child", "path": "P", "xml": "<Item x='1' x='2'/>"}),
        candidate({"op": "append_child", "path": "P", "xml": "<Item>&bogus;</Item>"}),
        candidate({"op": "append_child", "path": "P", "xml": "<Item>&#0;</Item>"}),
        candidate({"op": "append_child", "path": "P", "xml": "<Item>&#xD800;</Item>"}),
        candidate({"op": "append_child", "path": "P", "xml": "<!-- c --><Item/>"}),
        candidate({"op": "append_child", "path": "P", "xml": "<Item><Nested></Item>"}),
        candidate({"op": "upsert_item", "path": "P", "xml": "<Item/>"}),
        candidate({"op": "upsert_item", "path": "P", "match_child": "Id", "xml": "<Item/>"}),
        # invalid document-level values
        {**candidate({"op": "set_text", "path": "Node", "value": "x"}), "schema": "vise.xml_patch.v2"},
        {**candidate({"op": "set_text", "path": "Node", "value": "x"}), "priority": True},
        {**candidate({"op": "set_text", "path": "Node", "value": "x"}), "priority": 1.5},
        {**candidate({"op": "set_text", "path": "Node", "value": "x"}), "priority": 2147483648},
        {**candidate({"op": "set_text", "path": "Node", "value": "x"}), "target": "bad-target"},
        {**candidate({"op": "set_text", "path": "Node", "value": "x"}), "target": "common:/../x"},
        {**candidate({"op": "set_text", "path": "Node", "value": "x"}), "ops": {}},
    ]

    for candidate_doc in candidates:
        vpc_doc, errors = vpc.parse_patch_text(json.dumps(candidate_doc), "cand.vpatch.json")
        ours = patch_conflicts([("base.vpatch.json", baseline), ("cand.vpatch.json", candidate_doc)])
        if errors or vpc_doc is None:
            assert ours == [], (candidate_doc, errors, ours)
        else:
            expected = vpc.find_conflicts([base_doc, vpc_doc])
            assert _conflict_tuples(ours) == _conflict_tuples(expected), (
                candidate_doc,
                errors,
            )

    # A valid no-op candidate is accepted and produces no conflict.
    noop = _patch_doc("zzz", target, [])
    vpc_doc, errors = vpc.parse_patch_text(json.dumps(noop), "noop.vpatch.json")
    assert not errors and vpc_doc is not None
    assert patch_conflicts([("base.vpatch.json", baseline), ("noop.vpatch.json", noop)]) == []


def test_patch_conflicts_random_parity():
    rng = random.Random(20261224)
    paths = ["A", "B", "C", "Item[@type=WITNESS]", "Item[0]", "Group/Child"]

    for _ in range(25):
        documents: list[tuple[str, dict[str, Any]]] = []
        for index in range(rng.randint(2, 8)):
            mod = rng.choice(["modA", "modB", "modC"])
            priority = rng.choice([0, 10, 10, 20])
            target = rng.choice(["common:/data/a.meta", "common:/data/b.meta"])
            ops: list[dict[str, Any]] = []
            for _ in range(rng.randint(1, 6)):
                kind = rng.choice(
                    [
                        "set_attr",
                        "set_text",
                        "remove_node",
                        "bitset_set",
                        "bitset_clear",
                        "scale_attr",
                        "add_attr",
                        "append_child",
                    ]
                )
                path = rng.choice(paths)
                if kind == "set_attr":
                    ops.append(
                        {
                            "op": kind,
                            "path": path,
                            "attr": rng.choice(["value", "flags", "enabled"]),
                            "value": "x",
                        }
                    )
                elif kind == "set_text":
                    ops.append({"op": kind, "path": path, "value": "x"})
                elif kind == "remove_node":
                    ops.append({"op": kind, "path": path})
                elif kind in ("bitset_set", "bitset_clear"):
                    op: dict[str, Any] = {
                        "op": kind,
                        "path": path,
                        "mask": rng.choice(["0x1", "0x2", "0x4", "3", "0xF0"]),
                    }
                    if rng.random() < 0.5:
                        op["attr"] = rng.choice(["value", "flags"])
                    ops.append(op)
                elif kind == "scale_attr":
                    ops.append({"op": kind, "path": path, "attr": "value", "factor": 1.5})
                elif kind == "add_attr":
                    ops.append({"op": kind, "path": path, "attr": "value", "delta": 0.5})
                else:
                    ops.append({"op": kind, "path": path, "xml": "<Item>x</Item>"})
            source = f"patches/p{index}.vpatch.json"
            documents.append((source, _patch_doc(mod, target, ops, priority=priority)))

        ours = patch_conflicts(documents)
        expected = _vpc_conflicts_from_documents(documents)
        assert _conflict_tuples(ours) == _conflict_tuples(expected)


def test_detect_patch_conflicts_enabled_only_ownership(tmp_path):
    mods = tmp_path / "mods"
    _copy_tuning_demo(mods)

    # Default: stealth-witness enabled, hardcore-police disabled (radio group).
    assert len(detect_patch_conflicts(mods)) == 6
    assert detect_patch_conflicts(mods, enabled_only=True) == []

    # Enabling hardcore-police turns stealth-witness off; still no enabled-only conflict.
    set_preset_enabled(mods, "hardcore-police", True)
    assert len(detect_patch_conflicts(mods)) == 6
    assert detect_patch_conflicts(mods, enabled_only=True) == []

    # Standalone patch is always active, even in enabled-only mode.
    standalone_dir = mods / "patches" / "standalone"
    standalone_dir.mkdir(parents=True)
    standalone_doc = _patch_doc(
        "standalone",
        "common:/data/tune/wanted.meta",
        [
            {
                "op": "set_text",
                "path": "CDispatchResponse/MinWantedLevel",
                "value": "3",
            }
        ],
        priority=300,
    )
    (standalone_dir / "extra.vpatch.json").write_text(
        json.dumps(standalone_doc), encoding="utf-8"
    )
    enabled_conflicts = detect_patch_conflicts(mods, enabled_only=True)
    assert len(enabled_conflicts) == 1
    assert (enabled_conflicts[0].mod_a, enabled_conflicts[0].mod_b) == (
        "hardcore-police",
        "standalone",
    )
    assert enabled_conflicts[0].source_a == "patches/hardcore-police/police.vpatch.json"
    assert enabled_conflicts[0].source_b == "patches/standalone/extra.vpatch.json"
    assert len(detect_patch_conflicts(mods)) == 7

    # Disabling every preset leaves only the standalone patch active.
    set_preset_enabled(mods, "hardcore-police", False)
    assert detect_patch_conflicts(mods, enabled_only=True) == []


def test_detect_patch_conflicts_preset_owned_but_disabled(tmp_path):
    mods = tmp_path / "mods"
    owner_dir = mods / "patches" / "owner"
    owner_dir.mkdir(parents=True)
    manifest = _preset_manifest(
        "owner", default_enabled=False, patches=["owner.vpatch.json"]
    )
    (owner_dir / "preset.json").write_text(json.dumps(manifest), encoding="utf-8")
    owner_patch = _patch_doc(
        "owner",
        "common:/data/x.meta",
        [{"op": "set_text", "path": "N", "value": "1"}],
    )
    (owner_dir / "owner.vpatch.json").write_text(json.dumps(owner_patch), encoding="utf-8")
    # A .vpatch.json in the same folder that the preset does not list is standalone.
    standalone_patch = _patch_doc(
        "standalone",
        "common:/data/x.meta",
        [{"op": "set_text", "path": "N", "value": "2"}],
    )
    (owner_dir / "standalone.vpatch.json").write_text(
        json.dumps(standalone_patch), encoding="utf-8"
    )

    all_conflicts = detect_patch_conflicts(mods)
    assert [(c.mod_a, c.mod_b) for c in all_conflicts] == [("owner", "standalone")]
    # Disabled preset's patch is skipped; standalone stays active alone.
    assert detect_patch_conflicts(mods, enabled_only=True) == []

    # Enabling the preset makes its patch active -> conflict appears.
    set_preset_enabled(mods, "owner", True)
    enabled_conflicts = detect_patch_conflicts(mods, enabled_only=True)
    assert [(c.mod_a, c.mod_b) for c in enabled_conflicts] == [("owner", "standalone")]


def test_detect_patch_conflicts_ordering_and_sources(tmp_path):
    mods = tmp_path / "mods"
    patches: list[tuple[str, dict[str, Any]]] = [
        (
            "patches/b/b.vpatch.json",
            _patch_doc(
                "zeta",
                "common:/data/b.meta",
                [{"op": "set_text", "path": "P", "value": "1"}],
                priority=1,
            ),
        ),
        (
            "patches/a/a.vpatch.json",
            _patch_doc(
                "alpha",
                "common:/data/b.meta",
                [{"op": "set_text", "path": "P", "value": "1"}],
                priority=10,
            ),
        ),
        (
            "patches/c/c.vpatch.json",
            _patch_doc(
                "beta",
                "common:/data/b.meta",
                [{"op": "set_text", "path": "P", "value": "1"}],
                priority=1,
            ),
        ),
        (
            "patches/d/d.vpatch.json",
            _patch_doc(
                "aaa",
                "common:/data/a.meta",
                [{"op": "set_text", "path": "Q", "value": "1"}],
                priority=0,
            ),
        ),
        (
            "patches/e/e.vpatch.json",
            _patch_doc(
                "bbb",
                "common:/data/a.meta",
                [{"op": "set_text", "path": "Q", "value": "1"}],
                priority=0,
            ),
        ),
    ]
    for relative, document in patches:
        path = mods / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(document), encoding="utf-8")

    ours = detect_patch_conflicts(mods)
    expected = _vpc_conflicts_from_dir(mods)
    assert _conflict_tuples(ours) == _conflict_tuples(expected)
    assert [(c.target, c.mod_a, c.mod_b) for c in ours] == [
        ("common:/data/a.meta", "aaa", "bbb"),
        ("common:/data/b.meta", "beta", "zeta"),
        ("common:/data/b.meta", "zeta", "alpha"),
    ]
    assert [(c.source_a, c.source_b) for c in ours] == [
        ("patches/d/d.vpatch.json", "patches/e/e.vpatch.json"),
        ("patches/c/c.vpatch.json", "patches/b/b.vpatch.json"),
        ("patches/b/b.vpatch.json", "patches/a/a.vpatch.json"),
    ]


def test_detect_patch_conflicts_skips_invalid_patch_files(tmp_path):
    mods = tmp_path / "mods"
    patch_dir = mods / "patches"
    patch_dir.mkdir(parents=True)
    a_doc = _patch_doc(
        "modA",
        "common:/data/x.meta",
        [{"op": "set_text", "path": "N", "value": "1"}],
    )
    b_doc = _patch_doc(
        "modB",
        "common:/data/x.meta",
        [{"op": "set_text", "path": "N", "value": "2"}],
    )
    (patch_dir / "a.vpatch.json").write_text(json.dumps(a_doc), encoding="utf-8")
    (patch_dir / "b.vpatch.json").write_text(json.dumps(b_doc), encoding="utf-8")
    (patch_dir / "broken.vpatch.json").write_text("{not json", encoding="utf-8")
    (patch_dir / "bom.vpatch.json").write_bytes(
        b"\xef\xbb\xbf" + json.dumps(b_doc).encode("utf-8")
    )
    (patch_dir / "nul.vpatch.json").write_bytes(b'{"a": "\x00"}')
    (patch_dir / "bad_schema.vpatch.json").write_text(
        json.dumps({**b_doc, "schema": "vise.xml_patch.v2"}), encoding="utf-8"
    )
    (patch_dir / "not_json.vpatch.json").write_text("[1, 2]", encoding="utf-8")

    ours = detect_patch_conflicts(mods)
    vpc = _vpc()
    docs, _messages, _error_count = vpc.load_documents([str(mods)], directories_only=True)
    expected = vpc.find_conflicts(docs)
    assert _conflict_tuples(ours) == _conflict_tuples(expected)
    assert [(c.mod_a, c.mod_b) for c in ours] == [("modA", "modB")]
    assert detect_patch_conflicts(tmp_path / "missing") == []


def test_package_presets_and_conflicts_with_pkg_prefix(tmp_path):
    mods = tmp_path / "mods"
    packages = tmp_path / "packages"

    # Active package with a preset and a standalone patch
    pkg_a = packages / "vice_tuning" / "patches"
    _write_preset(
        pkg_a,
        "handling",
        _preset_manifest("pkg-drift", default_enabled=False, patches=["drift.vpatch.json"]),
        patches={
            "drift.vpatch.json": _patch_doc(
                "pkgDrift",
                "common:/data/handling.meta",
                [{"op": "set_text", "path": "TopSpeed", "value": "200"}],
            )
        },
    )
    # Disabled sub-patch inside active package must be ignored by conflict detection
    disabled_sub = pkg_a / ".disabled"
    disabled_sub.mkdir(parents=True)
    (disabled_sub / "off.vpatch.json").write_text(
        json.dumps(
            _patch_doc(
                "offSub",
                "common:/data/handling.meta",
                [{"op": "set_text", "path": "TopSpeed", "value": "999"}],
            )
        ),
        encoding="utf-8",
    )

    # Disabled package must be ignored completely
    _write_preset(
        packages / ".disabled" / "disabled_pkg" / "patches",
        "ignored",
        _preset_manifest("disabled-pkg-preset", patches=["ig.vpatch.json"]),
        patches={
            "ig.vpatch.json": _patch_doc(
                "disabledPkg",
                "common:/data/handling.meta",
                [{"op": "set_text", "path": "TopSpeed", "value": "500"}],
            )
        },
    )

    # Works even before mods/ exists
    pkg_only = scan_presets(mods, packages_root=packages)
    assert len(pkg_only) == 1
    assert pkg_only[0].id == "pkg-drift"
    assert pkg_only[0].relative_dir == "@pkg/vice_tuning/patches/handling"
    assert pkg_only[0].enabled is False

    # Add a conflicting loose patch in mods/patches/
    (mods / "patches").mkdir(parents=True)
    (mods / "patches" / "loose.vpatch.json").write_text(
        json.dumps(
            _patch_doc(
                "looseMod",
                "common:/data/handling.meta",
                [{"op": "set_text", "path": "TopSpeed", "value": "150"}],
            )
        ),
        encoding="utf-8",
    )

    # All-patches conflict check finds the @pkg conflict (and ignores disabled sub/pkg)
    all_conflicts = detect_patch_conflicts(mods, packages_root=packages)
    assert len(all_conflicts) == 1
    assert {all_conflicts[0].source_a, all_conflicts[0].source_b} == {
        "patches/loose.vpatch.json",
        "@pkg/vice_tuning/patches/handling/drift.vpatch.json",
    }

    # With enabled_only=True, disabled pkg-drift preset produces no conflict
    assert detect_patch_conflicts(mods, enabled_only=True, packages_root=packages) == []

    # Enabling pkg-drift persists into mods/.vise_presets.json and surfaces the conflict
    updated = set_preset_enabled(mods, "pkg-drift", True, packages_root=packages)
    assert updated[0].enabled is True
    en_conflicts = detect_patch_conflicts(mods, enabled_only=True, packages_root=packages)
    assert len(en_conflicts) == 1
    assert en_conflicts[0].source_b == "@pkg/vice_tuning/patches/handling/drift.vpatch.json" or (
        en_conflicts[0].source_a == "@pkg/vice_tuning/patches/handling/drift.vpatch.json"
    )
