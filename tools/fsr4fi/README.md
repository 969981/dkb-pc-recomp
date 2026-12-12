# Pack tools for `frame_gen_by = fsr4`

`runtime/vk_fsr4fi.c` makes the in-between frame with the passes of AMD's ML frame generation (Frame Generation
4.0.2). Nothing of AMD's is in this repository: the passes, their weights and their order come from a **pack** made on
your own machine from your own copy of AMD's library, and the pack stays under `build/`. The game's menu offers
`frame_gen_by = fsr4` off Windows, where DKB's setup makes the pack from AMD's DLL file with `static.py` (below). A pack
is code for the GPU: never use one someone else made.

- `mkpack.py <recording> <pack folder> [--hudless <recording>] [--sized]` makes the pack from a recording of the
  library at one output size. It refuses a recording that breaks what the runtime assumes (see its header). `--sized`
  names the plan and the tensor block by the size (`plan-<W>x<H>.txt`, `tensor-<W>x<H>.bin`), as `static.py` does.
  The writer also removes the 8-bit float capabilities and extension from every shader that has no 8-bit float
  type left (`fp8rewrite.py` `drop_unused_float8`), and writes in the plan what the shaders need from the device.
- `describe.py <dll> <description.json> <recording>[:<HUD-less recording>] ...` writes a **description** of one DLL
  file from recordings of it at several output sizes: the file's size and SHA-256, where each pass shader and the
  weights lie in it (offset, length, SHA-256), the plan's lists as one template whose numbered slots are the dispatch
  grids and copy extents, the images and the tensor block of each size, and the SHA-256 of every file of the pack. It
  refuses recordings that differ in more than those numbers, and a shader or the weights found in the file other than
  once. A description holds no shader and no weights: names, offsets, sizes, hashes and formats, the content of the
  library's 1x1 image, and per size the tensor block (1,472 bytes) the library filled in.
- `static.py <dll> <description.json> <pack folder> [--size WxH ...] [--tools <folder>]` makes the pack from the DLL
  file alone, without a recording: it checks the file's size and SHA-256 and every slice against the description,
  writes the pack with `mkpack.py`'s own writer (one plan and tensor block per size, the shaders and weights once) into
  `<pack folder>.tmp`, checks every file against the description's SHA-256 (the SPIR-V generator word zeroed, since it
  names the `spirv-as` version) and only then puts the folder in place. DKB's setup runs it on Linux
  (`installer/fsr4fi.py`, docs/dkb-framegen.md).
- `fp8rewrite.py`, `i64tex_rewrite.py`, `halfimage_rewrite.py` change the three things in AMD's shaders that a driver
  may not take: 8-bit float matrices (16-bit float matrices inside the shader, loaded and stored as bytes and converted
  in software by `fp8soft.py`; in a pack, the weights are loaded already decoded from a copy in `weights.bin`), a
  sampled image declared with a 64-bit integer type, and images declared with a 16-bit float type. `mkpack.py` runs
  them; each also runs on one file.

The 8-bit float conversions are most of the passes' GPU time. Since 2026-12-09 `fp8soft.decode` takes 20 matrix
operations instead of 45 and gives the same bits for every byte; on an RX 7900 XTX (RADV 26.3.1, 2560x1440) the passes
of a pack made with it took 5.2 ms a frame where a pack made before took 9.3. Since later that day a pack holds the
weights already decoded, so the passes decode only the 8-bit floats they write and read back themselves: 3.9 ms a
frame where a pack made with the shorter decode alone took 5.4, in one run each (`docs/dkb-framegen.md`).

They need `spirv-as` and `spirv-dis` (SPIRV-Tools): on PATH, or for `static.py` in the `--tools` folder first.

The description of AMD's FidelityFX SDK v2.4.0 file (`desc/fg-d002dabff8c5.json`, the first 12 hex digits of its
SHA-256) is in this repository, made from recordings at the eleven output sizes setup offers (1280x720,
1280x800, 1600x900, 1920x1080, 1920x1200, 2560x1080, 2560x1440, 2560x1600, 3440x1440, 3840x1600, 3840x2160). At each
of them the pack `static.py` made from the DLL file was byte for byte the pack `mkpack.py --sized` made from the
recording at that size (200 files; checked again after the pack gained `AMD-LICENSE.txt` and the lists of what its
shaders need, for which the description was written again).

## The recording

A recording is a folder with `trace.log` (the library's Vulkan calls: its images, buffers, pipelines and, per frame,
its clears, copies and dispatches with what each binds), the shaders it handed to the driver
(`pipe-NNN-<entry>.spv`) and the dumps of its constants, weights and 1x1 image (`buf-0.raw`, `buf-2.raw`,
`buf-4.raw`). The host that makes one is not part of this repository yet: it loads AMD's Windows library, so it runs
under Wine.

When the recording also has the shaders its own run compiled (`final-NNN.spv`), `mkpack.py` requires them to be
byte-identical to its rewrite (without the weights copy, which AMD's library does not have). A change to the rewrites,
such as the shorter 8-bit float decode and the 16-bit float matrices of 2026-12-09, changes those shaders, so a
recording made before it is refused: record again with the new rewrite and make the pack from that. The removal of
the unused 8-bit float declaration comes after that comparison, so it needs no new recording.

## The pack

A pack is a folder with `plan.txt`, the pass shaders (`pNNN.spv`), `weights.bin`, `tensor.bin` (the constant block
that depends on the size alone) and `i12.bin` (the content of the library's one image that has any), for one output
size. A pack `static.py` (or `mkpack.py --sized`) makes has instead a `plan-<W>x<H>.txt` and a `tensor-<W>x<H>.bin` for
each of its sizes; the game takes the plan named for its output size, else `plan.txt` (`runtime/fsr4fi_plan.h`
`fsr4fi_plan_open`), and refuses a sized plan whose `size` line says another size.
`weights.bin` is the library's weights followed by a copy of them as 16-bit floats, two bytes for each byte, so it is
three times the size of the weights (32 MB at 2560x1440) and the `buffer weights` line says so; the 16 passes with
8-bit float matrices load their weights from the copy, already decoded.
`AMD-LICENSE.txt` holds AMD's copyright and MIT notice, after two lines saying what in the folder it is for, because
the pass shaders, weights and constants come from AMD's frame generation library, and the licence file of AMD's
FidelityFX SDK (`docs/license.md`) lists the signed frame generation libraries under that MIT text.
`runtime/fsr4fi_plan.h` reads `plan.txt` and refuses a file that is not of this form:

```
fsr4fi-pack 2
size <output width> <output height>
sampler S0 <mag filter> <min filter> <address mode>
image I<n> <VkFormat> <width> <height>
buffer scratch <bytes>
buffer weights <bytes> weights.bin
imagedata I<n> i12.bin
const tensor tensor.bin
standin Hui I<n>
pipeline <n> pNNN.spv <entry point> <subgroup size, 0 for none> <binding>:<descriptor type>[:S0] ...
capability <SPIR-V capability name>
matrix <component> <scope> <rows> <columns> <use>
muladd <A> <B> <C> <result> <M> <N> <K> <scope> <operands>
list 0
clear I<n>
copy <source> <destination> <width> <height>
dispatch <pipeline> <x> <y> <z> <binding>=<resource> ...
list 1
...
```

The two lists are the operations of the even and the odd frames. A resource is one of the plan's images (`I<n>`),
`scratch`, `weights`, `tensor`, one of the blocks the runtime builds per frame (`frame`, `dilate`, `splat0`, `splat1`,
`splat2`, `fwdmv`: `runtime/fsr4fi_consts.h`), or one of the game's images: `Hpresent` (the shown picture), `Hdepth`,
`Hmotion`, `Hout` (the frame being made), `Hscene` (the picture before the HUD when the frame has one, else the shown
one) and `Hui` (the shown picture when the frame has one before the HUD, else the image the `standin` line names).

The `capability`, `matrix` and `muladd` lines list, once each, what the pack's shaders need from the device: every
`OpCapability`, every cooperative matrix type (component `f16`, `f32`, `f64`, `s8` to `s64` or `u8` to `u64`, the
scope as SPIR-V numbers it, 3 for a subgroup, and the use `a`, `b` or `acc`) and every `OpCooperativeMatrixMulAddKHR`
(its four component types, its sizes and scope, and its operand flags as a number). `runtime/vk_fsr4fi.c` refuses a
pack whose needs the device does not cover (`fsr4fi_device_covers` in `runtime/fsr4fi_plan.h`, whose comment says
what it checks and what it does not): on every driver but RADV each matrix type must be in the driver's list in the
role of its use, and a pack that lists `CooperativeMatrixConversionsNV` is refused, since the plan does not record the
conversions; on RADV, the one driver the passes have been run on, a type may be in any role and conversions are not
judged. It also refuses a pack of version 1, which does not list what its shaders need: make it again from the same
recording.

A pack is code for the GPU. Use only a pack you made yourself.

## Tests

`tests/fsr4fi_pack_test.py` and `tests/fsr4fi_rewrite_test.py` (`fsr4fi-pack`, `fsr4fi-rewrite` in
`tests/manifest.toml`) run on recordings and shaders they write themselves. `tests/fsr4fi_plan_test.py`
(`fsr4fi-plan`) reads the plans the pack test expects with the runtime's reader, and a pack `static.py` makes at three
sizes. It also holds what a device covers to a case table and to a plain reference over random plans and
devices. `tests/fsr4fi_describe_test.py` (`fsr4fi-describe`) writes recordings at several sizes and a stand-in "DLL" with
their shaders and weights in it, and checks the description and each refusal; `tests/fsr4fi_static_test.py`
(`fsr4fi-static`) checks that the static pack is byte for byte the `mkpack.py --sized` pack, and that a wrong file, a
wrong description, missing tools, a `spirv-as` that writes more than its generator word and an interrupted write all
leave the old pack as it was. `tests/installer_fsr4fi_test.py` (`installer-fsr4fi`) runs the setup step and the
launcher's preparation against a local server. The rewrite test also runs the
instructions `fp8soft.decode` and `fp8soft.encode` emit, one by one, over every byte and over floats at the edges of
rounding, against the plain Python references, and runs small modules and their rewrites on model buffers: weights
loaded through the copy against the bytes decoded, stores after a load and after a conversion, and the error each
shortcut gives when its assumption fails. Whether the driver computes those instructions as SPIR-V defines them is
checked only on the GPU (a recording made with the rewritten passes, compared with one made before, and frames the
game made with a pack, compared with AMD's library on the same inputs).
