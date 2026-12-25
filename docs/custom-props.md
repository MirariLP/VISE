# Custom props: your own model in the game, worn on a body

Two parts that work together or alone:

- **`scripts/stream-prop/stream_prop.py`** turns a Wavefront OBJ into a prop
  model the game can stream: `<name>.zdr` (the drawable) and `<name>.ztyp` (an
  archetype file that makes `<name>` a model). Drop both into
  `<runner>/mods/stream/addon/` so `vise-vfs` can register them and request
  the archetype file through the game's MapTypesStore on the title thread.
  Scripts can spawn the prop by name once the archetype has loaded.
- **`scripts/lib/body_prop.luau`** wears an object on a ped: pinned to a bone so
  it moves with the body, at a place given in the ped's own frame, kept there
  however the ped stands or moves.

For your own images on the model instead of the donor's palette, see
[Custom textures](custom-textures.md): `scripts/stream-texture` builds `.dgtex`
texture files for `vise-textures.asi` and points the cloned model's shader 0
slots at them.

## Quickstart: try the pipeline with clean-room sample inputs

Want to test `stream_prop.py` before extracting a donor from your own game?
[`scripts/stream-prop/samples/`](../scripts/stream-prop/samples/README.md) ships
a small, 100% clean-room MIT-licensed sample set (zero stock game assets,
tested on VISE 0.5.2+ for title build `1.0.2.1`):

- [`sample_box.obj`](../scripts/stream-prop/samples/sample_box.obj) and
  [`sample_box_lod1.obj`](../scripts/stream-prop/samples/sample_box_lod1.obj):
  an 8 x 8 x 8 cm UV- and normal-mapped crate with `body` and `trim` materials.
- `sample_donor.#dr` (`--dr-flags 0x126B,0x731`) and `sample_donor.#typ`
  (`--typ-flags 0x240,0x3`, `--donor-model vise_sample_donor`): minimal
  synthetic donor fixtures generated from scratch by
  [`make_sample_donor.py`](../scripts/stream-prop/samples/make_sample_donor.py).

Convert the sample box into a loose add-on pair (`addon/my_box.zdr` and
`addon/my_box.ztyp`):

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

Or run the automated end-to-end offline self-test on those sample inputs:

```text
py -I scripts/stream-prop/test-stream-prop.py
```

`sample_donor.#dr` and `sample_donor.#typ` are structural fixtures for offline
pipeline verification (they use placeholder shader and texture descriptors).
When you are ready to load `sample_box.obj` or your own OBJ in-game, extract a
real donor from your own copy of GTA VI as shown below.

## 1. Get a donor from your own game

The tool builds on a stock prop (the *donor*): its shaders and textures stay,
the mesh, bounds and level-of-detail distances are yours. Nothing of the game
is shipped with VISE; extract the donor from your own copy with
[OpenRAGE](https://github.com/Two-Play/openrage):

```text
openrage --game <GTA VI folder> extract "levels.rpf/levels/americas/props/electronics/am_electronics.rpf/Prop_Am_Camera_Action_01a.#dr" -o donor
openrage --game <GTA VI folder> extract "levels.rpf/levels/americas/props/electronics/am_electronics_metadata.rpf/am_electronics.#typ" -o donor
```

That is the default donor: a small action camera (6 x 8 x 8 cm) whose shader 3
holds a 5 x 5 colour chart, so a model coloured from the chart needs no
textures of its own. Its resource flags are built in; for another donor pass
the two numbers `openrage info <path>` prints on its `Flags` line
(`--dr-flags`, `--typ-flags`) and its model name (`--donor-model`).

## 2. Make the model

Model in metres with +z up and +y as the prop's front; the origin is where the
prop stands (where it is attached). Name a material per colour and pick a
swatch of the chart for each (column, row from 0 to 4):

| row \ column | 0 | 1 | 2 | 3 | 4 |
| :-- | :-- | :-- | :-- | :-- | :-- |
| 0 | light grey | grey-green | dark brown | rust | teal |
| 1 | near white | mid grey | green | slate | near black |
| 2 | dark slate | blue grey | bright green | blue | dusty pink |
| 3 | charcoal | dark green | gold | plum | dark red |
| 4 | yellow | amber | white | sky blue | red |

```text
py -I scripts/stream-prop/stream_prop.py --obj my_cam.obj --name my_cam \
    --out <runner>/mods/stream \
    --donor-dr donor/Prop_Am_Camera_Action_01a.#dr --donor-typ donor/am_electronics.#typ \
    --palette body=4,1 rubber=0,3 lens=0,2 logo=1,4 light=4,4
```

That writes `mods/stream/addon/my_cam.zdr` and `mods/stream/addon/my_cam.ztyp`.
The writer pads each RSC8 section larger than 64 KiB to a whole 64 KiB block
and stores the padded size in its header.
Without `--palette`, the OBJ's own texture coordinates are used on the shader
given by `--shader`.

Chart colours are matte, like moulded plastic: the donor's body shader (shader
0, the one its body geometry is drawn with) draws them, set to draw with the
chart and the chart's rough finish instead of the camera's own texture and
glossy finish. Every material on that shader then needs a swatch. Other
materials can use their own texture coordinates on another donor shader, such
as the stock camera's lens glass (`--textured material@shader`), or one spot of
another shader's textures (`--spot material=u,v@shader`, its colour, gloss and
metal there). A body camera with a glass lens:

```text
    --palette body=4,1 rubber=0,3 trim=0,2 logo=1,4 light=4,3 \
    --textured glass@1
```

Materials on different shaders become different geometries of the donor, so a
model can use as many shaders as the donor has geometries (three for the
default donor), and each part goes only into a geometry the donor draws with
that shader or one of the same name. The stock camera's third geometry, its
printed label, has the same vertex layout as the body, but the game does not
draw a body there (the drawable keeps numbers for each geometry of its own,
which the tool leaves as they are): with the body and the lens taken, a third
shader is refused. Give the glass part texture coordinates across the middle of
the picture (0.27 to 0.73), as the stock lens has.

`--lod-obj far1.obj far2.obj` gives lighter models for the farther levels of
detail (the last one serves the rest); the same material options apply.

The game streams textures in after the model: for the first seconds a new
prop may show flat grey before its colours load.

- `--stock-typ` puts the new archetype into a copy of the donor's archetype
  file instead (`mods/stream/am_electronics.ztyp`, standing in for the stock
  file when the game loads it). Two mods that do this to the same file
  replace each other.
- `--replace` writes `mods/stream/<donor model>.zdr` only: every object of that
  stock model then shows your mesh, no new name needed.

Keep the model about the donor's size: its archetype's bounds and level of
detail distance (100 m) are copied as they are.

## 3. Spawn it and wear it

```luau
local BodyProp = require("body_prop")

local cam = BodyProp.new({
    models = { "my_cam", "prop_am_camera_action_01a" }, -- the first one the game knows
    side = 0.08, forward = 0.16, height = 0.40,         -- metres: right, ahead, up (the ped's frame)
    pitch = -7, roll = 0,                               -- degrees: the top leans into the chest
    lift = 0.038,                                       -- the model's origin below its middle
    log = function(m) vise.log("my_mod: " .. m) end,
})

vise.on_tick(function(dt)
    cam:update(dt, true) -- false takes it off; a third argument wears it on another ped
end)
vise.on_unload(function(reason)
    cam:remove(reason)
end)
```

The bone is picked for you or given as `bone = <index>`. Picked, it is the
bone nearest the place among those on the body's middle line in a run like a
spine (each the next index and 4-20 cm above the one before): the player has
helper bones near the middle line of the chest that do not bend with it, and
an object pinned to one floats off the body when it leans or crouches. Bone
axes differ from bone to bone, so the module pins the object at the bone once,
reads where it went, and pins it again with the offset and turn that put it
where you asked. How the game reads the turn of
`ENTITY::ATTACH_ENTITY_TO_ENTITY` is measured once (one test pin) and kept in
the script's storage.

The place is where you asked *as the ped stands*. A ped standing still is not
still: the idle animation sways its chest about 3 cm and turns it up to ten
degrees against the ped's own frame, so a place worked out at one moment can
be that far off (half inside the shirt, or round the side of the chest). The
module puts the object on the first time the ped stands still, looks again
once a second while it stands still, and after `looks` looks (default 6) pins
it at the middle of them (the median of each number). From then on the object
sits at one place on the bone, moving with the chest, and that place is kept
in the script's storage (`place_key`, default `body_prop_place:<first model>`)
with the ped's model, the bone and the options: the next load pins the object
there at once, however the ped stands or moves. Change an option and it is
measured again. Two `BodyProp`s that wear the same model at different places
need their own `place_key`s, or each keeps measuring over the other's place. `vise.log` shows `in place: the pin is 0.6 cm from bone 114`
and later `place kept: the middle of 6 still looks, 2.3 cm from the first`.

A chest slopes back toward the collar: an upright prop touches the shirt only
at its bottom edge and looks stuck on. Lean its top in (a negative `pitch`,
about -7 for a body camera on a uniform shirt) and move `forward` until its
back rests on the clothes, a centimetre at a time: the pocket flaps and the
name tag stand out further than the shirt.

Models streamed by `vise-vfs` from `mods/stream`: `vise-vfs` builds before
0.5.2 took over the game's model streaming some seconds after scripts started,
and an object asked for before that loaded the game's own model, which then
stayed for the whole game (`vise.log`: `[stream:skipped_loaded]`). 0.5.2
attaches its stream layer early, which should end that. For an older build,
`start_wait = 30` makes objects wait, while the model to be asked for is not
loaded, until the module has run 30 seconds.

`VISE::_CREATE_OBJECT` gives no handle, and the game can make the object long
after it was asked for, while its model loads. Objects are asked for as static
props, which the game makes with their origin at the very spot asked for (in
mid-air at the chest): an object of the model within 10 cm of that spot is
taken as the answer. The module keeps every request that was not answered: a
late object is worn if none is yet (also one of an earlier model in `models`
that the module had moved on from), and deleted if one is already worn or none
is wanted any more (up to five minutes after the request), so no spare copies
are left lying in the world. `remove` deletes the ones already there; one still
loading when the script unloads can come after it and stay. Two `BodyProp`s in
one script never take each other's object, and an object of the model near
the ped is only taken over (one an earlier load of the script left) when it is
attached to that ped.

Every pin is checked with `ENTITY::IS_ENTITY_ATTACHED_TO_ENTITY` before the
module goes on. After three pins that do not hold, four requests that bring
nothing, repeated unreadable calibration frames, or no rotation order the
game's pins can be read in, the module stops making new spawn requests
(`vise.log` says so once, `is_worn()` stays false); a late object arriving for
an already-open request can still resume attachment.

## Checking

- `vise.log` shows `[vise-vfs] [stream:registered_addon] ...my_cam.zdr` and
  `...my_cam.ztyp` at start-up.
- `[stream:requested_map_types] ...my_cam.ztyp` shows that MapTypesStore
  accepted the permanent request. Loading happens asynchronously.
- `STREAMING::IS_MODEL_VALID` (`u64->b`) with `vise.mm3_64("my_cam")` is true
  once the game knows the model.
- `py -I scripts/test-stream-prop.py` runs the tool's unit tests (no game files).
- `py -I scripts/stream-prop/test-stream-prop.py` runs the end-to-end sample
  pipeline self-test against
  [`scripts/stream-prop/samples/`](../scripts/stream-prop/samples/README.md)
  (no game files).
- `vise-mod-test tests/luau-lib/body_prop --lib scripts/lib --natives profiles/natives.1.0.2.1.json`
  runs the library's tests against a fake game whose chest sways (CTest
  `vise.offline.luau_lib.body_prop`).
