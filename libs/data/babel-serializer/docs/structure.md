# babel structure (babel::)

The living roadmap for babel — both libraries, babel-data and babel-serializer, since the namespace and the format set are one.
Section headers carry a status tag:

- **[done]** — implemented and tested
- **[in progress]** — partially implemented
- **[planned]** — not started

Update the tags as formats land.
This document is design intent, not a guarantee of final API.

It is the roadmap and only that.
The rules that bind every format — the two layers, read-once-then-query, and what a reader takes as input — live in [coding-guidelines.md](coding-guidelines.md).
The design of a format that already exists lives in that format's own header, where the reader of it is.

## Top-level structure

A format's folder says what it parses; which of the two libraries it lives in says what it needs to link.

```text
babel-data/src/babel-data/
  data/        [in progress]   text / structured data formats over clean-core alone
    base64     [done]          codec (both alphabets; optional padding)
    json       [done]          reader
    markdown   [done]          block-level reader (no inline parsing)

babel-serializer/src/babel-serializer/
  data/        [in progress]   text / structured data formats needing more than clean-core
    sqlite     [done]          live database engine (read/write, transactions, incremental blob reads; fetch-on-demand backend)
  geometry/    [in progress]   mesh / geometry formats
    fbx        [done]          FBX reader, both encodings, over the vendored ufbx
    gltf       [done]          glTF 2.0 + GLB reader over pinned bytes (zero-copy buffers)
    obj        [done]          reader, and its MTL material files
  image/       [in progress]   image formats (read + write; committed libspng + stb backends, plus native codecs)
    png        [done]          low-level reader + writer (native IHDR fields; ancillary chunks read and written)
    jpg        [done]          low-level reader + writer (native SOF/JFIF fields; rich metadata [todo])
    hdr        [done]          low-level reader + writer, fully native — Radiance RGBE, f32 out
    pfm        [done]          low-level reader + writer, fully native — Portable FloatMap, f32 out
    dds        [done]          low-level reader, fully native — every subresource as pinned views; decode to rgba8 / rgba32f
    tga        [done]          low-level reader, fully native — raw / RLE, true-color / gray / color-mapped
    bcn        [done]          BC1 - BC7 block decoders, BC6H included
    image      [done]          aggregator: pixel buffer + format-dispatching read/encode/write
```

## data/ [in progress]

### base64 [done]

A plain codec, not a format reader — no `data` structure and no `read`, just four functions.
Design and tolerances: [base64.hh](../../babel-data/src/babel-data/data/base64.hh).

No refinements planned.

### json [done]

Reader only, into the flat document shape [json.hh](../../babel-data/src/babel-data/data/json.hh) describes.

- `[planned]` **writer** — a separate `babel::json::write` API with its own builder type, not the reader's `document`.
- `[planned]` **richer errors** — a `parse_error` with line/column; today a `cc::result` message carrying the byte offset.
- `[planned]` **lossless numbers** — recover exact integers, where today every number is a `double`.
  Costs an arena copy of the raw slice.
- `[planned]` **compact node** — union the string / container payload fields, separate today for clarity.

### markdown [done]

Reader only, and **block level only** — the deliberate cut that makes a first version tractable.
It shares json's flat document shape exactly, so knowing one reader is knowing the other; see [markdown.hh](../../babel-data/src/babel-data/data/markdown.hh).

- `[planned]` **inline parsing** — emphasis, links, code spans and images as child nodes under a paragraph.
  This is the single biggest cut, and it is why there is no `emphasis` / `link` / `code_span` node kind.
- `[planned]` **setext headings** (`===` / `---` underlines), which need one line of lookahead against the thematic-break reading.
- `[planned]` **indented code blocks** — cut for now because a naive 4-space rule collides with list-item content indentation.
- `[planned]` **tables, HTML blocks, link reference definitions**, and exact tab-stop handling; tabs count as 4 columns today.

### sqlite [done]

The first format that is not a one-shot stream parser: a live database engine behind a thin RAII wrapper, full read/write.
See [sqlite.hh](../src/babel-serializer/data/sqlite.hh) for the shape, and [coding-guidelines.md](coding-guidelines.md) for the always-available-API rule its fetch-on-demand backend forces.

- `[done]` **incremental blob I/O, transactions and connection configuration** — a read handle over one BLOB cell,
  an RAII transaction that commits on request and rolls back otherwise, and the journal-mode / busy-timeout / `foreign_keys` pragmas.
  Grown for `vdoc::file`, which needs to read a chunk without materializing its row and to publish a whole document in one transaction.
- `[planned]` **writing through a blob handle** — reading is what a content store needs first; writing is a separate capability.
- `[planned]` **typed query layer** — a compile-time-validated, typed query front end (in the spirit of `cc::format`) on top of the prepared-statement API.

### Other data formats [planned]

`[planned]` a hex codec, and further structured formats as needed.

## geometry/ [in progress]

### obj [done]

Reader only: a faithful, flat mirror of the Wavefront `.obj`, no triangulation and no dedup.
Its `.mtl` files read the same way, through `read_materials`: each material with the statements it holds, colors unconverted and texture names as written.
See [obj.hh](../src/babel-serializer/geometry/obj.hh).

No refinements planned for the reader itself.
A `.mtl` reader is listed below.

### gltf [done]

Reader for both glTF 2.0 containers, the JSON `.gltf` and the binary `.glb`, over pinned bytes for zero copy.
See [gltf.hh](../src/babel-serializer/geometry/gltf.hh) for the structure and the data path.
It established three of the rules in [coding-guidelines.md](coding-guidelines.md): bytes-instead-of-a-stream, one strong enum per index role, and the import-issue list.

- `[done]` **`KHR_lights_punctual`**, the first extension the reader interprets: `data::lights`, and `node::light` naming one.
  A file that requires it now loads; every other required extension still refuses the file, and every other used one is still an issue.
  It set the pattern the `KHR_materials_*` set follows: the extension's data lands in the plain struct it belongs to, defaults filled in, nothing validated.
- `[done]` **cameras**: `data::cameras`, and `node::camera` placing one.
- `[done]` **skins / animations**, read as stored: `data::skins` with their joints and inverse bind matrices, `node::skin`,
  and `data::animations` with their channels and samplers, every index validated.
  Evaluating a pose, sampling a keyframe or skinning a vertex is a consumer's job, not the reader's.
- `[planned]` **morph targets** — tolerated (ignored) today, so adding them breaks nothing.
- `[planned]` **sparse accessors** — a hard error today, deliberately: silently ignoring the sparse override hands back the wrong geometry.
- `[planned]` **typed decode** — normalized-integer dequantization, cross-component conversion (a `u16` accessor read as `f32`), and unpacking a padded matrix column layout into a tight `tg::mat3f`.
  The bytes and the metadata for all three are already exposed.
- `[planned]` **the `KHR_materials_*` material extensions**, parsed into `material` rather than skipped — transmission, ior, clearcoat, sheen, emissive_strength.
  The one planned item with a caller already waiting: shaped-viewer maps a glTF material onto OpenPBR.
  It chose OpenPBR over metallic-roughness precisely because those five land on `transmission_*`, `coat_*` and `fuzz_*` natively.
  None of them cross today, so that payoff is unrealised and every sv import says so in its issues.
  Typed fields on `material` rather than raw JSON, since the set is small, stable and specified.
- `[done]` **`EXT_meshopt_compression`**: a compressed bufferView is decoded during read, over the vendored meshoptimizer decoders, and `view_of` reads it like any other.
- `[done]` **extensions / extras raw access**: `read_options::keep_json_document` keeps `data::json`, every element records its `json_node`, and `data::json_of(element)` is the ref.
  Opt-in, since the document costs about as much memory again as the parsed structure.
  A stored `json::ref` dangles across a `cc::move(data)`; `json_of` called afresh does not.
- `[done]` **registered extensions**: `read_options::extensions` names the extensions a caller implements, so a file may require them.
  One that changes bytes registers a hook for bufferViews, accessors or both, and `view_of` reads what it decoded.
  EXT_meshopt_compression runs through the same hooks, as the reader's own registration.
  Images, textures and materials have no hooks: an extension on them adds information, which the caller reads through `json_of`.
- `[done]` **a node's composed local transform** — `node::local_transform()`, matrix or TRS as one `tg::affine_transform3f`.
  The reader still stores `matrix` or TRS in whichever form the file used; `local_transform()` composes it on demand.
- `[planned]` **writer**.

### stl [done]

Both containers, chosen by size rather than by the leading `solid` — a binary file's 80-byte header is free-form vendor text and often starts with it.
A faithful mirror: three positions per triangle in file order, each facet's declared normal, and binary's reserved per-triangle attribute field.
Nothing is welded, indexed or derived, because STL is a soup of independent triangles and building a mesh out of one belongs to whoever wants a mesh.

`[planned]` a writer.

### fbx [done]

Reader for both FBX encodings, binary and ASCII, and every version from 6100 on; see [fbx.hh](../src/babel-serializer/geometry/fbx.hh).
The structure is FBX's own object model: nodes with their composed transforms, and polygon meshes with per-corner attributes.
Beside them, Phong and Lambert materials as the property bags they are, file textures, and lights.
Materials connect to the node rather than the mesh, so `node_materials` is where a face's slot is resolved.
The scene's axes and unit are reported in `settings` and applied to nothing.

**The parse is ufbx's** ([extern/ufbx](../../../../extern/ufbx/dependency.yml), MIT or public domain), committed in-source and confined to `fbx.cc`; babel copies its scene out and frees it.
A native reader was the alternative, and ufbx won on what a reader of untrusted files most needs:

- it is built for untrusted input — scenes come back sanitized, and an invalid file or an exhausted allocator is a graceful error rather than a crash;
- its parsers, its Deflate included, are fuzzed both with AFL and semantically, at about 95% branch coverage;
- it is Godot 4.3's default FBX importer, so real files from every DCC tool have already been through it;
- it has no known CVEs — FBX's CVEs are all in Autodesk's own SDK;
- and FBX is a format a native reader would spend months on: two encodings, compressed arrays, a decade of versions, the pivot chain and three scale-inheritance modes.

ufbx is two files with no dependencies, which puts it in libspng's tier of the committed-in-source rule ([coding-guidelines.md](coding-guidelines.md)) rather than SQLite's fetched one.

- `[done]` **triangulation**, as a read option: ufbx's ear clip, which a fan gets wrong on a concave polygon.
- `[done]` **a read spread over a caller's scheduler**, and **a staged one**: `read_options::scheduler` runs ufbx's parallel decoding and the per-mesh copy on a `cc::async_scheduler`.
  `read_structure` skips the geometry, and `read_async` runs both, and the structure usually resolves well before the whole scene.
  Finer stages do not exist to offer: ufbx returns one finished scene per parse, and FBX writes which mesh belongs to which node after every object.
- `[planned]` **cameras** — a camera's pose is a node like any other; its projection is the missing part.
- `[planned]` **animation, skinning and blend shapes** — recorded today as `unsupported`, and the static pose is what comes back.
- `[planned]` **the PBR shader models** ufbx recognizes (3ds Max Physical, Maya StandardSurface, Blender's Principled export), as typed fields beside the raw property bag.
  Every FBX this reader has been tried on so far is Phong or Lambert, whose meaning is the exporting pipeline's.

### Other geometry formats [planned]

`[planned]` `.mtl` material libraries (referenced by OBJ), `.ply`.

## image/ [in progress]

Images are where the aggregator layer ships alongside the format layer rather than after it, and where babel's writer convention was set.
Both are rules now, in [coding-guidelines.md](coding-guidelines.md).

### png [done]

Low-level PNG reader + writer; see [png.hh](../src/babel-serializer/image/png.hh).

Runs on the vendored libspng, which is also what reads and writes the ancillary chunks: gAMA, sRGB, iCCP, tEXt / zTXt / iTXt and pHYs.
`channels` follows the file rather than a fixed output shape, and a tRNS chunk becomes an alpha channel.

16-bit files decode to `u16` samples and re-encode at that width, host-endian in memory and big-endian on disk.
Sub-byte depths (1/2/4) unpack to `u8`, so `bit_depth` is the only place they survive.

A PNG is untrusted input, so the decode caps image dimensions, the decoded pixel buffer and ancillary-chunk memory rather than believing a header.
All three ceilings are `spng_backend.cc` constants, and all three are errors rather than a truncated decode.
libspng ships no default worth having, and the chunks are deflate-compressed, so a few crafted kilobytes would otherwise inflate to gigabytes.
The pixel-buffer ceiling is the one a per-axis cap cannot stand in for: the axes bound neither their product nor the sample width, and the decoded size is answered from the IHDR alone.

Four decode behaviours babel's own encoder cannot produce are pinned by hand-built PNGs under `tests/image/fixtures/`, embedded as bytes by the script that generates them.
Palette, tRNS-becomes-alpha, sub-byte grey and Adam7 — every one of them decode-only, and so unreachable through a round-trip.
A fifth fixture is a hostile IHDR rather than a behaviour, and the ceilings it and the oversized-chunk test pin are what the decode's untrusted-input claim rests on.

- `[planned]` **the remaining chunks** — cHRM, bKGD, sBIT and tIME, each an added field rather than an API change.

### jpg [done]

Low-level JPEG reader + writer, same shape; see [jpg.hh](../src/babel-serializer/image/jpg.hh).

- `[planned]` **variable-length metadata** — the ICC profile reassembled across APP2 markers, the APP1 EXIF block, and the COM comments.
  The structural SOF/JFIF fields are already parsed natively.

### hdr [done]

Low-level Radiance HDR reader + writer, and the first image codec with **no backend under it at all**; see [hdr.hh](../src/babel-serializer/image/hdr.hh).
Both scanline encodings are read: the adaptive per-component RLE, and flat RGBE with the old `1 1 1 n` repeat marker.
Both resolution orders are normalized to a top-left origin, and every `KEY=value` header line survives.
Nothing here is `[todo]`.

- The shared exponent is the format's own lossiness, not a gap: three 8-bit mantissas against one exponent give ~0.2% of a pixel's largest channel.

### pfm [done]

Low-level Portable FloatMap reader + writer, also fully native; see [pfm.hh](../src/babel-serializer/image/pfm.hh).
PFM stores IEEE-754 bits, so the round-trip is **exact** — which is what makes it the format to reach for when values matter more than file size.
Reading normalizes both of the format's conventions away: rows come back top-first, samples in host byte order, with `byte_order` still reporting what the file used.

### dds [done]

Low-level DirectDraw Surface reader, fully native; see [dds.hh](../src/babel-serializer/image/dds.hh).
It reads over pinned bytes like `gltf`, because every subresource comes back as a view of the input rather than a copy — the blocks are already what a GPU uploads.
Legacy FourCC, legacy bit-mask and DX10 headers all resolve to one DXGI-shaped `pixel_format`, with the stored fields kept in `file_header`.
Arrays, cube maps (partial legacy ones included) and volumes are laid out in file order, and a header that implies more bytes than the file has is an error.

- `[done]` **decoding** — any subresource to rgba8 (every format but the float ones), or to rgba32f (every format), through `bcn`.
- `[planned]` **the remaining DXGI formats** — 10:10:10:2, 11:11:10, 16-bit unorm, and the rest of the uncompressed table, each a mapping plus a texel decoder.
  Legacy files reach 10:10:10:2 and the 16-bit one- and two-channel ones already, through the bit-mask path; 11:11:10 is a float format and RGBA16 is 64 bits, which no 32-bit mask describes.

### ktx2 [done]

Low-level KTX 2.0 reader; see [ktx2.hh](../src/babel-serializer/image/ktx2.hh).
Like `dds`, it reads over pinned bytes and hands back every mip level, array layer and cube face as a view of the input, with the format as Vulkan's `vkFormat`.
A Zstandard or zlib supercompressed level is decoded into its own buffer instead, level by level on `read_options::scheduler`, bounded by `max_decoded_bytes`.

- `[planned]` **Basis Universal transcoding** — BasisLZ and UASTC files are refused today, since babel carries no transcoder.
- `[planned]` **a read-only `babel::image` entry** — mip 0, as DDS has.
- `[planned]` **decoding a subresource through `bcn`**, as DDS does.

### tga [done]

Low-level Truevision TARGA reader, fully native; see [tga.hh](../src/babel-serializer/image/tga.hh).
Raw and run-length-encoded, true-color (15/16/24/32-bit), grayscale and color-mapped, with both origin bits normalized to top-left.
TGA has no magic number, which is why the aggregator tries it last: its 2.0 footer, then a header that parses.

- `[planned]` **the 2.0 extension area** — the alpha-type byte says whether a 32-bit image's fourth channel is alpha at all.

### bcn [done]

BCn block decoding, independent of any container; see [bcn.hh](../src/babel-serializer/image/bcn.hh).
BC1 - BC5 bit-replicate their endpoints, then interpolate exactly and round to nearest; BC6H and BC7 follow their specifications' integer arithmetic.
The tests pin hand-computed blocks, plus random BC7 and BC6H blocks checked against Pillow's decoder.
Pillow skips signed BC6H's sign extension after the inverse transform, and babel follows the specification there instead.

### image [done]

The aggregator: a plain pixel buffer, `detect_format` from the magic bytes, and format-dispatching `read` / `encode` / `write`.
See [image.hh](../src/babel-serializer/image/image.hh).

- `[done]` **the f32 sample path** — HDR and PFM decode to `component::f32`, and `encode` rejects an image whose `comp` the target format cannot store.
- `[done]` **16-bit samples** — a 16-bit PNG decodes to `component::u16` and re-encodes at that width.
- `[done]` **DDS and TGA, read-only** — DDS keeps mip 0, as 4 channels of `u8`, or `f32` for a float format; `encode` refuses both.

### Other image formats [planned]

`[planned]` further stb-supported containers (bmp / gif), and `.exr`.

## Aggregators

The "load an X across formats" layer.
One has landed.

- `[done]` **`load_image`** — it is `babel::image`, in the `image/` group above.
  It returns a plain pixel buffer and a format enum, never an `sg::texture`, which is what keeps babel below the graphics stack.
- `[planned]` **`load_mesh`** — dispatches across mesh formats and returns a triangle mesh.
  Wants a `tg::mesh`, on the typed-geometry roadmap and not built yet; until then the format readers hand back their native structures.
  With OBJ and glTF both landed there are now two native shapes for it to reconcile.
