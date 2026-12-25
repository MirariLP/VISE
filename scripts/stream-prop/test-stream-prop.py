#!/usr/bin/env python3
"""End-to-end offline self-test for scripts/stream-prop using clean-room samples.

Zero external dependencies (pure Python stdlib unittest). Exercises
stream_prop.py as a CLI subprocess against scripts/stream-prop/samples/ and
validates the emitted RSC8 .zdr and .ztyp headers, geometry buffers, shader
texture keys, and CMapTypes archetype entries.
"""

from __future__ import annotations

import pathlib
import struct
import subprocess
import sys
import tempfile
import unittest

STREAM_PROP_DIR = pathlib.Path(__file__).resolve().parent
SAMPLES_DIR = STREAM_PROP_DIR / "samples"
STREAM_PROP_SCRIPT = STREAM_PROP_DIR / "stream_prop.py"

sys.path.insert(0, str(STREAM_PROP_DIR))
sys.path.insert(0, str(SAMPLES_DIR))

import drawable_write  # noqa: E402
import make_sample_donor  # noqa: E402
import map_types  # noqa: E402
import rsc8  # noqa: E402
import zdr  # noqa: E402
from mesh import obj_materials, read_obj  # noqa: E402
from rhash import joaat, mm3_64  # noqa: E402


def _run_cli(args: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, "-I", str(STREAM_PROP_SCRIPT), *args],
        capture_output=True,
        text=True,
        check=False,
    )


def _unpack_rsc8(data: bytes) -> tuple[int, int, int, int, bytes, bytes]:
    magic, version, sys_flags, gfx_flags = struct.unpack_from("<4I", data, 0)
    sys_size = sys_flags & rsc8.SYSTEM_SIZE_MASK
    gfx_size = gfx_flags & rsc8.GRAPHICS_SIZE_MASK
    sys_part = data[rsc8.HEADER_SIZE:rsc8.HEADER_SIZE + sys_size]
    gfx_part = data[rsc8.HEADER_SIZE + sys_size:]
    return magic, version, sys_flags, gfx_flags, sys_part, gfx_part


class SampleFixtureTests(unittest.TestCase):
    def test_sample_obj_geometry_and_materials(self):
        box_path = SAMPLES_DIR / "sample_box.obj"
        lod1_path = SAMPLES_DIR / "sample_box_lod1.obj"
        self.assertTrue(box_path.is_file())
        self.assertTrue(lod1_path.is_file())

        self.assertEqual(obj_materials(box_path), ["body", "trim"])
        self.assertEqual(obj_materials(lod1_path), ["body"])

        box_mesh = read_obj(box_path)
        self.assertEqual(len(box_mesh.tris), 22)
        lo, hi = box_mesh.bounds()
        self.assertAlmostEqual(lo[0], -0.04, places=5)
        self.assertAlmostEqual(hi[0], 0.04, places=5)
        self.assertAlmostEqual(lo[1], -0.04, places=5)
        self.assertAlmostEqual(hi[1], 0.044, places=5)
        self.assertAlmostEqual(lo[2], 0.0, places=5)
        self.assertAlmostEqual(hi[2], 0.08, places=5)

        lod1_mesh = read_obj(lod1_path)
        self.assertEqual(len(lod1_mesh.tris), 12)

    def test_checked_in_sample_donors_match_clean_room_generator(self):
        dr_expected, dr_flags = make_sample_donor.build_sample_donor_dr()
        typ_expected, typ_flags = make_sample_donor.build_sample_donor_typ()

        dr_disk = (SAMPLES_DIR / "sample_donor.#dr").read_bytes()
        typ_disk = (SAMPLES_DIR / "sample_donor.#typ").read_bytes()

        self.assertEqual(dr_disk, dr_expected, "sample_donor.#dr out of sync with make_sample_donor.py")
        self.assertEqual(typ_disk, typ_expected, "sample_donor.#typ out of sync with make_sample_donor.py")
        self.assertEqual(dr_flags, (0x126B, 0x731))
        self.assertEqual(typ_flags, (0x240, 0x3))


class StreamPropPipelineTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.out_dir = pathlib.Path(self._tmp.name)
        self.sample_obj = str(SAMPLES_DIR / "sample_box.obj")
        self.sample_lod1 = str(SAMPLES_DIR / "sample_box_lod1.obj")
        self.donor_dr = str(SAMPLES_DIR / "sample_donor.#dr")
        self.donor_typ = str(SAMPLES_DIR / "sample_donor.#typ")
        self.base_donor_args = [
            "--donor-dr", self.donor_dr,
            "--dr-flags", "0x126B,0x731",
            "--donor-typ", self.donor_typ,
            "--typ-flags", "0x240,0x3",
            "--donor-model", make_sample_donor.SAMPLE_DONOR_MODEL,
        ]

    def tearDown(self):
        self._tmp.cleanup()

    def test_addon_pipeline_with_palette_textured_and_lod(self):
        res = _run_cli([
            "--obj", self.sample_obj,
            "--lod-obj", self.sample_lod1,
            "--lod-dist", "10,25",
            "--name", "vise_sample_crate",
            "--out", str(self.out_dir),
            *self.base_donor_args,
            "--palette", "body=4,1",
            "--textured", "trim@1",
        ])
        self.assertEqual(res.returncode, 0, f"CLI failed:\nstdout={res.stdout}\nstderr={res.stderr}")

        zdr_path = self.out_dir / "addon" / "vise_sample_crate.zdr"
        ztyp_path = self.out_dir / "addon" / "vise_sample_crate.ztyp"
        self.assertTrue(zdr_path.is_file())
        self.assertTrue(ztyp_path.is_file())

        # Validate .zdr RSC8 header and parsed Drawable structure
        zdr_bytes = zdr_path.read_bytes()
        magic, version, sys_flags, gfx_flags, sys_part, gfx_part = _unpack_rsc8(zdr_bytes)
        self.assertEqual(magic, rsc8.MAGIC)
        self.assertEqual(version, 0x1FB1)
        self.assertEqual(len(gfx_part), gfx_flags & rsc8.GRAPHICS_SIZE_MASK)
        self.assertEqual(len(zdr_bytes), rsc8.HEADER_SIZE + len(sys_part) + len(gfx_part))

        r = zdr.Resource(sys_part + gfx_part, len(sys_part))
        dr = zdr.Drawable(r)
        self.assertEqual(dr.name, make_sample_donor.SAMPLE_DONOR_MODEL)
        self.assertEqual(dr.shader_count, 4)

        # Bounds match sample_box.obj
        self.assertAlmostEqual(dr.bmin[0], -0.04, places=5)
        self.assertAlmostEqual(dr.bmax[0], 0.04, places=5)
        self.assertAlmostEqual(dr.bmin[2], 0.0, places=5)
        self.assertAlmostEqual(dr.bmax[2], 0.08, places=5)
        self.assertGreater(dr.radius, 0.05)

        # LOD distances updated
        self.assertAlmostEqual(zdr.f32(r.sys, 112), 10.0, places=5)
        self.assertAlmostEqual(zdr.f32(r.sys, 116), 25.0, places=5)

        # LOD 0 has 2 geometries: geom 0 (body, 12 tris) and geom 1 (trim, 10 tris)
        lod0_geoms = dr.lods[0][0].geometries
        self.assertEqual(len(lod0_geoms), 2)
        (_, _, tris0, _), _, _ = zdr.clusters(r, lod0_geoms[0])
        (_, _, tris1, _), _, _ = zdr.clusters(r, lod0_geoms[1])
        self.assertEqual(tris0, 12)
        self.assertEqual(tris1, 10)

        # LOD 1 has geom 0 (body, 12 tris) and geom 1 (degenerate 1-tri placeholder)
        lod1_geoms = dr.lods[1][0].geometries
        (_, _, lod1_tris0, _), _, _ = zdr.clusters(r, lod1_geoms[0])
        (_, _, lod1_tris1, _), _, _ = zdr.clusters(r, lod1_geoms[1])
        self.assertEqual(lod1_tris0, 12)
        self.assertEqual(lod1_tris1, 1)

        # Palette texture keys were copied from shader 3 to shader 0
        sh_list = r.sp(dr.group + 16)
        recs0 = drawable_write.texture_records(r, r.sp(sh_list + 0 * 8))
        recs3 = drawable_write.texture_records(r, r.sp(sh_list + 3 * 8))
        for slot in (drawable_write.DIFFUSE_TEX, drawable_write.SPECULAR_TEX):
            self.assertEqual(zdr.u64(r.sys, recs0[slot] + 8), zdr.u64(r.sys, recs3[slot] + 8))

        # Validate .ztyp RSC8 header and CMapTypes archetype
        ztyp_bytes = ztyp_path.read_bytes()
        t_magic, t_ver, _t_sf, t_gf, t_sys, t_gfx = _unpack_rsc8(ztyp_bytes)
        self.assertEqual(t_magic, rsc8.MAGIC)
        self.assertEqual(t_ver, 0x1F03)
        self.assertEqual(t_gf, 0x3)
        self.assertEqual(len(t_gfx), 0)

        meta = map_types.Meta(t_sys)
        _, ptrs = map_types._archetypes(meta)
        self.assertEqual(len(ptrs), 1)
        at = meta.where(ptrs[0])
        self.assertEqual(meta.u32(at + 120), joaat("vise_sample_crate"))
        self.assertEqual(meta.u32(at + 136), joaat("vise_sample_crate"))
        self.assertEqual(meta.u64(at + 8), mm3_64("vise_sample_crate"))
        self.assertEqual(meta.u64(at + 32), mm3_64("vise_sample_crate"))
        self.assertEqual(meta.u64(at + 160), mm3_64("vise-addon:vise_sample_crate"))

    def test_stock_typ_mode_preserves_donor_and_appends_new_archetype(self):
        res = _run_cli([
            "--obj", self.sample_obj,
            "--name", "vise_sample_stock_addon",
            "--out", str(self.out_dir),
            *self.base_donor_args,
            "--spot", "trim=0.5,0.5@1",
            "--stock-typ",
        ])
        self.assertEqual(res.returncode, 0, f"CLI failed:\nstdout={res.stdout}\nstderr={res.stderr}")

        zdr_path = self.out_dir / "addon" / "vise_sample_stock_addon.zdr"
        ztyp_path = self.out_dir / "sample_donor.ztyp"
        self.assertTrue(zdr_path.is_file())
        self.assertTrue(ztyp_path.is_file())

        t_magic, t_ver, _, _, t_sys, _ = _unpack_rsc8(ztyp_path.read_bytes())
        self.assertEqual(t_magic, rsc8.MAGIC)
        self.assertEqual(t_ver, 0x1F03)
        meta = map_types.Meta(t_sys)
        _, ptrs = map_types._archetypes(meta)
        self.assertEqual(len(ptrs), 2)
        names_joaat = [meta.u32(meta.where(p) + 120) for p in ptrs]
        self.assertEqual(names_joaat, [joaat(make_sample_donor.SAMPLE_DONOR_MODEL), joaat("vise_sample_stock_addon")])

    def test_replace_mode_writes_only_donor_zdr(self):
        res = _run_cli([
            "--obj", self.sample_obj,
            "--out", str(self.out_dir),
            "--donor-dr", self.donor_dr,
            "--dr-flags", "0x126B,0x731",
            "--donor-model", make_sample_donor.SAMPLE_DONOR_MODEL,
            "--replace",
        ])
        self.assertEqual(res.returncode, 0, f"CLI failed:\nstdout={res.stdout}\nstderr={res.stderr}")

        zdr_path = self.out_dir / f"{make_sample_donor.SAMPLE_DONOR_MODEL}.zdr"
        self.assertTrue(zdr_path.is_file())
        self.assertFalse((self.out_dir / "addon").exists())

        magic, version, _, _, sys_part, gfx_part = _unpack_rsc8(zdr_path.read_bytes())
        self.assertEqual(magic, rsc8.MAGIC)
        self.assertEqual(version, 0x1FB1)
        r = zdr.Resource(sys_part + gfx_part, len(sys_part))
        dr = zdr.Drawable(r)
        (_, _, tris0, _), _, _ = zdr.clusters(r, dr.lods[0][0].geometries[0])
        self.assertEqual(tris0, 22)


if __name__ == "__main__":
    unittest.main()
