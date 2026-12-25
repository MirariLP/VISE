# Redistributable sample inputs for `stream_prop.py`

100% independently authored, clean-room sample inputs for testing the
[`stream_prop.py`](../stream_prop.py) prop conversion pipeline offline without
extracting stock GTA VI game files.

- **License:** MIT (same as VISE; zero copyrighted or extracted game assets)
- **Tested with:** VISE 0.5.2+ targeting GTA VI build `1.0.2.1`

## Files

| File | Description |
| :-- | :-- |
| [`sample_box.obj`](sample_box.obj) | UV- and normal-mapped Wavefront OBJ of an 8 x 8 x 8 cm crate (`body` + `trim` materials, metres, +z up, +y front, origin at bottom centre). Ready for both offline pipeline tests and real in-game donors. |
| [`sample_box_lod1.obj`](sample_box_lod1.obj) | Lighter LOD1 cube (`body` material only) for `--lod-obj`. |
| `sample_donor.#dr` | Clean-room synthetic decoded drawable (4 shaders including a palette-compatible shader 3, 2 LODs, 2 geometries per LOD). Flags: `--dr-flags 0x126B,0x731`. |
| `sample_donor.#typ` | Clean-room synthetic `CMapTypes` archetype file containing `vise_sample_donor`. Flags: `--typ-flags 0x240,0x3`. |
| [`make_sample_donor.py`](make_sample_donor.py) | Deterministic pure-Python generator that reproduces `sample_donor.#dr` and `sample_donor.#typ` byte-for-byte from scratch. |

## Quickstart (offline pipeline test)

Convert `sample_box.obj` into a loose add-on pair (`addon/my_box.zdr` and
`addon/my_box.ztyp`) using the clean-room synthetic donor:

```text
py -I scripts/stream-prop/stream_prop.py \
    --obj scripts/stream-prop/samples/sample_box.obj \
    --lod-obj scripts/stream-prop/samples/sample_box_lod1.obj \
    --name my_box \
    --out out_sample_stream \
    --donor-dr scripts/stream-prop/samples/sample_donor.#dr \
    --dr-flags 0x126B,0x731 \
    --donor-typ scripts/stream-prop/samples/sample_donor.#typ \
    --typ-flags 0x240,0x3 \
    --donor-model vise_sample_donor \
    --palette body=4,1 \
    --textured trim@1
```

Run the automated end-to-end self-test:

```text
py -I scripts/stream-prop/test-stream-prop.py
```

## Offline fixture vs. in-game donor

`sample_donor.#dr` and `sample_donor.#typ` are structural fixtures built from
scratch so you can exercise `stream_prop.py` and inspect valid RSC8 `.zdr` and
`.ztyp` outputs without touching game files. Because they use placeholder
shader and texture descriptors rather than GTA VI's compiled shader pipelines
and texture dictionaries, swap `--donor-dr` and `--donor-typ` for a donor
extracted from your own copy of GTA VI (see
[`docs/custom-props.md`](../../../docs/custom-props.md)) when loading the prop
in-game. `sample_box.obj` itself works directly with both.
