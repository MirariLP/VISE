#!/usr/bin/env python3
"""Generate clean-room MIT-licensed synthetic donor fixtures for stream_prop.py.

Produces:
  - sample_donor.#dr  (decoded synthetic drawable: system + graphics sections)
  - sample_donor.#typ (decoded synthetic CMapTypes archetype resource)

These files are 100% independently authored structural fixtures containing zero
copyrighted or extracted game data. They allow mod authors and CI to exercise
the full stream_prop.py pipeline offline (including --palette, --textured,
--spot, --lod-obj, --stock-typ, and --replace).
"""

from __future__ import annotations

import pathlib
import struct
import sys

SAMPLES_DIR = pathlib.Path(__file__).resolve().parent
STREAM_PROP_DIR = SAMPLES_DIR.parent
if str(STREAM_PROP_DIR) not in sys.path:
    sys.path.insert(0, str(STREAM_PROP_DIR))

import drawable_write  # noqa: E402
import map_types  # noqa: E402
import rsc8  # noqa: E402
import zdr  # noqa: E402
from mesh import Mesh  # noqa: E402
from rhash import joaat, mm3_64  # noqa: E402

SAMPLE_DONOR_MODEL = "vise_sample_donor"

# Synthetic shader name hashes (clean-room arbitrary non-zero constants).
# Shader 0 and shader 3 share the same shader name so --palette resolves
# shader 0 as the body shader and copies shader 3's colour-chart texture keys.
SHADER_NAME_BODY = 0x10000001
SHADER_NAME_TRIM = 0x10000002
SHADER_NAME_EXTRA = 0x10000003

# Synthetic vertex slots: (slot_index, byte_size, encoding, header_kind_tag)
#   slot 0:  packed 24/24/16-bit position (8 bytes)
#   slot 4:  octahedral normal (4 bytes)
#   slot 8:  RGBA vertex colour (4 bytes, enc=28)
#   slot 28: float2 UV (8 bytes, enc=16)
SYNTHETIC_SLOTS = (
    (0, 8, 0, 1),
    (4, 4, 0, 2),
    (8, 4, 28, 3),
    (28, 8, 16, 4),
)


class _Arena:
    """Simple 16-byte-aligned bump allocator for building a clean-room section."""

    def __init__(self, initial_size: int = 0):
        self.buf = bytearray(initial_size)

    def alloc(self, size: int, align: int = 16) -> int:
        pad = -len(self.buf) % align
        if pad:
            self.buf.extend(bytes(pad))
        off = len(self.buf)
        self.buf.extend(bytes(size))
        return off

    def put(self, data: bytes, align: int = 16) -> int:
        off = self.alloc(len(data), align)
        self.buf[off:off + len(data)] = data
        return off

    def pad_to(self, align: int = 16) -> None:
        pad = -len(self.buf) % align
        if pad:
            self.buf.extend(bytes(pad))


def _dummy_triangle_mesh() -> Mesh:
    m = Mesh()
    a = m.vert((-0.02, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0))
    b = m.vert((0.02, 0.0, 0.0), (0.0, 1.0, 0.0), (1.0, 0.0))
    c = m.vert((0.0, 0.0, 0.04), (0.0, 1.0, 0.0), (0.5, 1.0))
    m.tri(a, b, c, (0.0, 1.0, 0.0))
    return m


def _initial_vb_and_slots(mesh: Mesh):
    """Build an initial 128-byte VB header + vertex data and slot descriptors."""
    n = len(mesh.pos)
    slots = []
    at = 128
    old_vb_hdr = bytearray(128)
    for idx, (slot, size, enc, tag) in enumerate(SYNTHETIC_SLOTS):
        slots.append((slot, at, size, enc))
        struct.pack_into("<I", old_vb_hdr, idx * 4, (at << 7) | tag)
        at += n * size
    struct.pack_into("<f", old_vb_hdr, 124, 1.0)
    vb, offsets, vwords = drawable_write.vertex_buffer(
        bytes(old_vb_hdr), slots, mesh, {8: drawable_write.COLOUR}
    )
    return vb, slots, offsets, vwords


def build_sample_donor_dr() -> tuple[bytes, tuple[int, int]]:
    """Return (raw_dr_bytes, (sys_flags, gfx_flags)) for sample_donor.#dr."""
    sys_a = _Arena(0x100)  # Drawable header at offset 0
    gfx_a = _Arena(0)

    def ptr_sys(at: int, to: int) -> None:
        struct.pack_into("<Q", sys_a.buf, at, zdr.SYS + to)

    def ptr_gfx(at: int, to: int) -> None:
        struct.pack_into("<Q", sys_a.buf, at, zdr.GFX + to)

    # Drawable name string at +168
    name_off = sys_a.put(SAMPLE_DONOR_MODEL.encode("ascii") + b"\x00", align=16)
    ptr_sys(168, name_off)

    # Initial bounding sphere and box
    struct.pack_into("<3ff3f", sys_a.buf, 32, 0.0, 0.0, 0.04, 0.07, -0.04, -0.04, 0.0)
    struct.pack_into("<3f", sys_a.buf, 64, 0.04, 0.04, 0.08)

    # Shader group with 4 shaders:
    #   0: body (SHADER_NAME_BODY)
    #   1: trim (SHADER_NAME_TRIM)
    #   2: extra (SHADER_NAME_EXTRA)
    #   3: palette chart (SHADER_NAME_BODY, PALETTE_SHADER = 3)
    shader_specs = (
        (SHADER_NAME_BODY, 0x0001000000000010, 0x0001000000000011),
        (SHADER_NAME_TRIM, 0x0001000000000020, 0x0001000000000021),
        (SHADER_NAME_EXTRA, 0x0001000000000030, 0x0001000000000031),
        (SHADER_NAME_BODY, 0x0001000000000040, 0x0001000000000041),
    )
    group_off = sys_a.alloc(0x40, align=16)
    shader_list_off = sys_a.alloc(len(shader_specs) * 8, align=16)
    ptr_sys(16, group_off)
    ptr_sys(group_off + 16, shader_list_off)
    struct.pack_into("<H", sys_a.buf, group_off + 24, len(shader_specs))

    for i, (sh_name, diff_key, spec_key) in enumerate(shader_specs):
        sh_off = sys_a.alloc(0x40, align=16)
        info_off = sys_a.alloc(0x40, align=16)
        tl_off = sys_a.alloc(0x20, align=16)
        ptr_sys(shader_list_off + i * 8, sh_off)
        struct.pack_into("<I", sys_a.buf, sh_off, sh_name)
        ptr_sys(sh_off + 16, tl_off)
        ptr_sys(sh_off + 32, info_off)

        sys_a.buf[info_off + 1] = 2  # 2 texture slots
        sys_a.buf[info_off + 4] = 2  # 2 parameters
        for slot_idx, (param_name, key) in enumerate(
            ((drawable_write.DIFFUSE_TEX, diff_key), (drawable_write.SPECULAR_TEX, spec_key))
        ):
            struct.pack_into("<II", sys_a.buf, info_off + 8 + slot_idx * 8, param_name, slot_idx << 2)
            tex_off = sys_a.alloc(0x40, align=16)
            rec_block = sys_a.alloc(0x30, align=16)
            rec_off = rec_block + 0x10  # allow -16 and -8 reads before record
            ptr_sys(tl_off + slot_idx * 8, tex_off)
            ptr_sys(tex_off + 48, rec_off)
            struct.pack_into("<I", sys_a.buf, rec_off - 16, 6)  # record kind
            struct.pack_into("<I", sys_a.buf, rec_off - 8, key & 0xFFFF)  # check value
            struct.pack_into("<Q", sys_a.buf, rec_off + 8, key)

    # 2 LODs (LOD 0 and LOD 1), each with 1 model and 2 geometries (shaders 0 and 1)
    dummy = _dummy_triangle_mesh()
    lod_distances = (8.0, 16.0, 0.0, 0.0)
    for lod_idx in range(2):
        struct.pack_into("<f", sys_a.buf, 112 + lod_idx * 4, lod_distances[lod_idx])
        lod_off = sys_a.alloc(0x20, align=16)
        model_list_off = sys_a.alloc(0x10, align=16)
        model_off = sys_a.alloc(0x40, align=16)
        ptr_sys(80 + lod_idx * 8, lod_off)
        ptr_sys(lod_off, model_list_off)
        struct.pack_into("<H", sys_a.buf, lod_off + 8, 1)
        ptr_sys(model_list_off, model_off)

        geom_shaders = (0, 1)
        geom_list_off = sys_a.alloc(len(geom_shaders) * 8, align=16)
        boxes_off = sys_a.alloc((1 + len(geom_shaders)) * 32, align=16)
        shader_idx_off = sys_a.alloc(len(geom_shaders) * 2, align=16)

        ptr_sys(model_off + 8, geom_list_off)
        struct.pack_into("<H", sys_a.buf, model_off + 16, len(geom_shaders))
        struct.pack_into("<H", sys_a.buf, model_off + 20, 0)  # bones
        ptr_sys(model_off + 24, boxes_off)
        ptr_sys(model_off + 32, shader_idx_off)

        for gi, sh_idx in enumerate(geom_shaders):
            struct.pack_into("<H", sys_a.buf, shader_idx_off + gi * 2, sh_idx)
            geom_off = sys_a.alloc(0x60, align=16)
            vb_struct_off = sys_a.alloc(0x50, align=16)
            ib_struct_off = sys_a.alloc(0x30, align=16)
            desc_off = sys_a.alloc(0x20, align=16)
            fmt_off = sys_a.alloc(0x140, align=16)

            ptr_sys(geom_list_off + gi * 8, geom_off)
            ptr_sys(geom_off + 8, vb_struct_off)
            ptr_sys(geom_off + 64, desc_off)
            ptr_sys(desc_off, ib_struct_off)
            ptr_sys(vb_struct_off + 64, fmt_off)

            vb_bytes, slots, offsets, vwords = _initial_vb_and_slots(dummy)
            ib_bytes, nc, ntris, nrefs = drawable_write.index_buffer(dummy)

            vb_gfx_off = gfx_a.put(vb_bytes, align=256)
            ib_gfx_off = gfx_a.put(ib_bytes, align=256)

            # Populate VB & IB Buffer structs
            struct.pack_into("<IH", sys_a.buf, vb_struct_off + 8, len(vb_bytes) // 4, 4)
            ptr_gfx(vb_struct_off + 24, vb_gfx_off)
            struct.pack_into("<IH", sys_a.buf, ib_struct_off + 8, len(ib_bytes) // 4, 4)
            ptr_gfx(ib_struct_off + 24, ib_gfx_off)
            struct.pack_into("<II", sys_a.buf, desc_off + 8, nc | (ntris << 16), nrefs << 8)
            struct.pack_into("<Q", sys_a.buf, geom_off + 48, drawable_write.fnv64(vb_bytes + ib_bytes) & ~0xFF)

            # Populate vertex format struct
            for slot, _off, size, enc in slots:
                struct.pack_into("<I", sys_a.buf, fmt_off + slot * 4, offsets[slot])
                sys_a.buf[fmt_off + 0xD0 + slot] = size
                sys_a.buf[fmt_off + 0x104 + slot] = enc
            struct.pack_into("<I", sys_a.buf, fmt_off + 0x138, (len(dummy.pos) << 10) | (vwords << 4))

    sys_a.pad_to(16)
    gfx_a.pad_to(16)

    sys_size = len(sys_a.buf)
    gfx_size = len(gfx_a.buf)
    assert sys_size <= rsc8.PAGE_SIZE and sys_size % 16 == 0
    assert gfx_size <= rsc8.PAGE_SIZE and gfx_size % 16 == 0

    # Low nibbles (0xB, 0x1) match the GTA VI RSC8 drawable version 0x1FB1.
    sys_flags = sys_size | 0xB
    gfx_flags = gfx_size | 0x1
    return bytes(sys_a.buf) + bytes(gfx_a.buf), (sys_flags, gfx_flags)


def build_sample_donor_typ(names: tuple[str, ...] = (SAMPLE_DONOR_MODEL,)) -> tuple[bytes, tuple[int, int]]:
    """Return (raw_typ_bytes, (sys_flags, gfx_flags)) for sample_donor.#typ."""
    base = map_types.BASE
    arch_fields = [
        (map_types.meta_hash("name"), 120, 74),
        (map_types.meta_hash("assetName"), 136, 74),
        (map_types.meta_hash("guid"), 160, 23),
        (map_types.meta_hash("id"), 168, 8),
    ]
    root_fields = [
        (map_types.meta_hash("archetypes"), 24, 82),
    ]

    out = _Arena(0x60)
    out.buf[0x10:0x18] = map_types.GTA6_TAG

    items = bytearray()
    for name in names:
        it = bytearray(184)
        struct.pack_into("<Q", it, 8, mm3_64(name))
        struct.pack_into("<Q", it, 32, mm3_64(name))
        struct.pack_into("<I", it, 120, joaat(name))
        struct.pack_into("<I", it, 136, joaat(name))
        items += it
    items_at = out.put(bytes(items), align=16)

    ptrs = b"".join(struct.pack("<Q", 1 | ((i * 184) << 20)) for i in range(len(names)))
    ptrs_at = out.put(ptrs, align=16)

    root = bytearray(80)
    struct.pack_into("<QHH", root, 24, 2, len(names), len(names))
    root_at = out.put(bytes(root), align=16)

    entry_offsets = []
    for fields in (arch_fields, root_fields):
        e = b"".join(struct.pack("<IiB3xI", h, off, kind, 0) for h, off, kind in fields)
        entry_offsets.append(out.put(e, align=16))

    structs = bytearray()
    for s_name, s_size, ep, fields in (
        ("CBaseArchetypeDef", 184, entry_offsets[0], arch_fields),
        ("CMapTypes", 80, entry_offsets[1], root_fields),
    ):
        s = bytearray(32)
        struct.pack_into("<I", s, 0, map_types.meta_hash(s_name))
        struct.pack_into("<Q", s, 0x10, base + ep)
        struct.pack_into("<I", s, 0x18, s_size)
        struct.pack_into("<H", s, 0x1E, len(fields))
        structs += s
    structs_at = out.put(bytes(structs), align=16)

    blocks = bytearray(
        b"".join(
            struct.pack("<IIQ", map_types.meta_hash(b_name), b_len, base + b_at)
            for b_name, b_len, b_at in (
                ("CBaseArchetypeDef", len(items), items_at),
                ("ptrs", len(ptrs), ptrs_at),
                ("CMapTypes", 80, root_at),
            )
        )
    )
    struct.pack_into("<I", blocks, 16, map_types.POINTER_BLOCK_TYPE)
    blocks_at = out.put(bytes(blocks), align=16)

    struct.pack_into("<I", out.buf, 0x20, 3)  # root pointer: block 3, offset 0
    struct.pack_into("<QQQ", out.buf, 0x28, base + structs_at, base, base + blocks_at)
    struct.pack_into("<HHH", out.buf, 0x48, 2, 0, 3)

    out.pad_to(16)
    typ_bytes = bytes(out.buf)
    # Low nibbles (0x0, 0x3) match the GTA VI RSC8 meta version 0x1F03.
    return typ_bytes, (len(typ_bytes), 0x3)


def main() -> None:
    dr_bytes, dr_flags = build_sample_donor_dr()
    typ_bytes, typ_flags = build_sample_donor_typ()

    dr_path = SAMPLES_DIR / "sample_donor.#dr"
    typ_path = SAMPLES_DIR / "sample_donor.#typ"
    dr_path.write_bytes(dr_bytes)
    typ_path.write_bytes(typ_bytes)

    print(f"Wrote {dr_path} ({len(dr_bytes)} bytes), --dr-flags 0x{dr_flags[0]:X},0x{dr_flags[1]:X}")
    print(f"Wrote {typ_path} ({len(typ_bytes)} bytes), --typ-flags 0x{typ_flags[0]:X},0x{typ_flags[1]:X}")


if __name__ == "__main__":
    main()
