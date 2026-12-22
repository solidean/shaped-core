# babel-serializer cheat sheet

Serialization / deserialization of various formats.
Namespace `babel`; headers included by full path from `src/`.
> Each format parses into an unopinionated, read-once structure, and reading takes a `cc::read_stream`.
> The deviation: `gltf` and `dds` take a `cc::pinned_data<byte const>` so their payloads are zero-copy subviews of the input.
> [docs/coding-guidelines.md](docs/coding-guidelines.md) owns both rules.

```cpp
#include <babel-serializer/all.hh>   // umbrella (sqlite + obj + stl + gltf + fbx + png + jpg + hdr + pfm + dds + tga + bcn + image + chrome_trace, plus all of babel-data)
```

---

**Recording domain:** `babel`, declared one library down in babel-data.
Each format here shadows it: `babel.obj`, `babel.stl`, `babel.gltf`, `babel.fbx`, `babel.png`, `babel.jpg`, `babel.hdr`, `babel.pfm`, `babel.dds`, `babel.tga`, `babel.image`, `babel.sqlite`.
Every `CC_LOG_*` and `CC_RECORD_*` site in this library is attributed to it; see [logging](../../base/clean-core/docs/logging.md).

## Geometry

Meshes and scenes, each in its format's own structure.

### OBJ (`babel::obj`)

```cpp
#include <babel-serializer/geometry/obj.hh>

cc::result<babel::obj::data> read(cc::read_stream& in);          // + string_view / span overloads

babel::obj::data m = read(src).value();
m.positions;  // cc::vector<tg::pos3f>   — v  (optional w dropped)
m.texcoords;  // cc::vector<tg::vec2f>   — vt (optional third coord dropped)
m.normals;    // cc::vector<tg::vec3f>   — vn
m.corners;    // cc::vector<babel::obj::corner>  — every face corner, flattened
m.faces;      // cc::vector<babel::obj::face>    — each a run of corners (polygons preserved)
m.objects;    // cc::vector<babel::obj::group>   — 'o' spans over faces
m.groups;     // cc::vector<babel::obj::group>   — 'g' spans over faces
m.materials;  // cc::vector<babel::obj::group>   — 'usemtl' spans over faces
m.material_libraries; // cc::vector<cc::string>  — 'mtllib' names
```

```cpp
struct corner { i32 position; i32 texcoord; i32 normal; }; // 0-based indices; -1 = attribute absent
struct face   { i32 first_corner; i32 corner_count; };     // corners[first_corner .. +corner_count)
struct group  { cc::string name; i32 first_face; i32 face_count; }; // faces[first_face .. +face_count)

// iterate a face's corners:
for (auto ci = f.first_corner; ci < f.first_corner + f.corner_count; ++ci)
    auto const p = m.positions[m.corners[ci].position];
```

### STL (`babel::stl`)

```cpp
#include <babel-serializer/geometry/stl.hh>

babel::stl::container detect_container(cc::span<cc::byte const> bytes); // ascii | binary; decided by SIZE
cc::result<babel::stl::data> read(cc::span<cc::byte const> bytes);      // + string_view / read_stream overloads

babel::stl::data m = read(bytes).value();
m.source;            // container — which one it turned out to be
m.name;              // cc::string        — the ascii `solid` name; always empty for binary
m.normals;           // cc::vector<tg::vec3f> — one per triangle, AS WRITTEN (zero means "derive it")
m.positions;         // cc::vector<tg::pos3f> — 3 per triangle, in file order
m.attribute_counts;  // cc::vector<u16>   — binary only; the reserved field exporters abuse for color
m.triangle_count();  // positions.size() / 3;  m.is_empty()
```

Gotchas:

- **A binary file is detected by its SIZE, not by its leading keyword.**
  Its 80-byte header is free-form vendor text and plenty of exporters write "solid" into it, so only `84 + 50 * count == size` tells the truth.
- **A truncated binary file is an error rather than an empty solid.**
  Without that check it would fall through to the ascii parse, whose header line reads as a `solid` and whose remaining bytes spell no `facet`.
- **Nothing is welded, indexed or derived.** STL is a soup of independent triangles and this keeps it one; a zero normal stays zero.

### glTF 2.0 / GLB (`babel::gltf`)

Takes **bytes, not a stream**: every embedded buffer comes back as a `cc::pinned_data` subview sharing the input's owner.

```cpp
#include <babel-serializer/geometry/gltf.hh>

babel::gltf::container detect_container(cc::span<cc::byte const> bytes); // gltf | glb; never fails

struct read_options {   // by value; the default touches nothing outside the input
    cc::function_ref<cc::result<cc::pinned_data<cc::byte const>>(cc::string_view uri)> resolve_uri;
    cc::span<gltf::extension const> extensions;        // extensions YOU implement: a file may require them (below)
    bool keep_json_document = false;                   // keep data::json, which json_of reads; off, every ref is invalid
};

cc::result<babel::gltf::data> read(cc::pinned_data<cc::byte const> bytes, read_options = {}); // ZERO-COPY
cc::result<babel::gltf::data> read(cc::pinned_data<cc::byte> const& bytes, read_options = {});
cc::result<babel::gltf::data> read(cc::read_stream& in, read_options = {});       // slurps, then pins (moves)
cc::result<babel::gltf::data> read(cc::span<cc::byte const> bytes, read_options = {}); // COPIES into a pin
cc::result<babel::gltf::data> read(cc::string_view text, read_options = {});           // COPIES into a pin

// getting a pin from bytes you already own — cc::make_pinned_data moves, it does not copy
auto pinned = cc::pinned_data<cc::byte const>(cc::make_pinned_data(cc::move(bytes)));
```

```cpp
auto const doc = babel::gltf::read(pinned).value();
doc.source;            // container::gltf | container::glb
doc.asset;             // asset_info { version, min_version, generator, copyright }

// what the read did NOT give you — a successful read with issues is normal for a real asset
doc.issues;                 // cc::vector<issue> { issue_kind kind; cc::string message; }, in notice order
doc.has_issues();           // bool
doc.has_issue_of(babel::gltf::issue_kind::unsupported); // unsupported | unresolved | malformed
doc.issue_report();         // cc::string, one "kind: message" line per issue; "" when clean

doc.extensions_used;   // cc::vector<cc::string>; a required extension other than KHR_lights_punctual, EXT_meshopt_compression,
                       // the six KHR_materials_* below, or a registered extension fails the read
// a registered extension: hookless when it only adds information (read it via json_of), hooks when it changes bytes
gltf::extension{.name = "VENDOR_x", .decode_buffer_view = f, .decode_accessor = g}; // f, g: function_refs, outlive the read
//   f(buffer_view_decode{doc, view, extension}) / g(accessor_decode{doc, accessor, extension}) -> decoded_bytes:
//   bytes (view_of then reads them), nullopt (left undecoded, an issue; view_of refuses), or an error (the read fails)
doc.accessors[i].decoded_by / .decoded;   // which extension decoded it, and its tightly packed elements
doc.json_of(doc.materials[i])["extensions"]["VENDOR_x"]; // json::ref to ANY element's own JSON object, with keep_json_document
doc.json_root();       // the document root; both refs point into doc, so they die with it
doc.buffer_views[i].meshopt;  // optional<meshopt_compression>: EXT_meshopt_compression as written (mode, filter, count, stride)
doc.buffer_views[i].decoded;  // its bytes, decoded during read; view_of reads these, so accessors need nothing special
doc.buffers[i].is_fallback;   // the extension's placeholder buffer: never resolved, never fetched

doc.buffers;      // cc::vector<buffer>      — { uri, byte_length, pinned_data<byte const> data, resolved }
doc.buffer_views; // cc::vector<buffer_view> — { buffer, byte_offset, byte_length, byte_stride (0 = packed), target }
doc.accessors;    // cc::vector<accessor>    — { buffer_view, byte_offset, component, type, count, normalized, ... }
doc.attributes;   // cc::vector<attribute>   — every primitive attribute, flattened { semantic, accessor }
doc.primitives;   // cc::vector<primitive>   — flattened { first_attribute, attribute_count, indices, material, mode }
doc.meshes; doc.nodes; doc.scenes; doc.materials; doc.textures; doc.images; doc.samplers;
doc.materials[i]; // core metallic-roughness, plus the factors of KHR_materials_emissive_strength (emissive_strength),
                  //   _transmission (transmission_factor), _ior (ior), _volume (thickness_factor, optional attenuation_distance,
                  //   attenuation_color), _specular (specular_factor, specular_color_factor), _clearcoat (clearcoat_factor, clearcoat_roughness_factor)
                  //   each at its extension's default when absent; their textures are not read, and are recorded as issues
doc.cameras;      // cc::vector<camera> — { type: unknown|perspective|orthographic, yfov, optional aspect_ratio, xmag, ymag, znear, optional zfar, name }
                  //   node.camera names one (camera_index); it looks down that node's -Z with +Y up
doc.lights;       // cc::vector<light> — KHR_lights_punctual:
                  //   { type: unknown|directional|point|spot, color, intensity (cd, or lux when directional), optional range, inner/outer_cone_angle, name }
                  //   unknown: a type the extension does not define, kept in its slot so node indices hold, and recorded as malformed
                  //   node.light names one (light_index); it points down that node's -Z, and the node's scale does not touch it
doc.default_scene;     // scene_index; the document's `scene`
```

Index roles are strong enums (`buffer_index`, `buffer_view_index`, `accessor_index`, `mesh_index`, `node_index`,
`scene_index`, `material_index`, `texture_index`, `image_index`, `sampler_index`, `light_index`), each with `invalid = -1`:

```cpp
buffer const* b = doc.find(buffer_index(0));    // one overload per role; nullptr ONLY for `invalid`
cc::span<primitive const> ps = doc.primitives_of(doc.meshes[0]);
cc::span<attribute const> as = doc.attributes_of(ps[0]);
cc::span<node_index const> cs = doc.children_of(doc.nodes[0]);
cc::span<node_index const> rs = doc.nodes_of(doc.scenes[0]);
accessor_index pos = doc.find_attribute(ps[0], "POSITION"); // invalid when absent
cc::span<f32 const> lo = doc.min_of(doc.accessors[1]);      // empty when the file stated no bounds; also max_of
cc::optional<tg::aabb3f> b = doc.bounds_of(doc.accessors[1]); // a vec3 accessor's stated bounds as a box: POSITION's mesh bounds
tg::affine_transform3f xf = doc.nodes[0].local_transform();  // matrix or T * R * S, whichever the file used
```

```cpp
// accessor data: a strided view that CARRIES the buffer's pin, so it may outlive `doc`
cc::result<babel::gltf::accessor_view> v = doc.view_of(pos);  // also view_of(accessor const&)
v.value().bytes;        // pinned_data<byte const>, starting at element 0
v.value().stride;       // NEVER 0 — a packed accessor gets element_size
v.value().count; v.value().element_size; v.value().component; v.value().type; v.value().normalized;
v.value().element(i);   // cc::span<byte const>, non-owning; asserts 0 <= i < count

auto const view = v.value();
view.is_typed_as<tg::vec3f>();     // size + alignment allow reading in place?
view.as_strided<tg::vec3f>();      // cc::strided_span<tg::vec3f const>; precondition: is_typed_as
view.read_elements<tg::vec3f>();   // result<cc::vector<T>>; always safe (memcpy per element, de-interleaves)

cc::result<cc::vector<u32>> idx = doc.read_indices(ps[0]);  // widens a u8 / u16 / u32 SCALAR accessor

// accessor arithmetic, if you do it yourself:
a.component_count(); // 1/2/3/4/4/9/16   a.component_size(); // 1/1/2/2/4/4
a.element_size();    // packed element bytes INCLUDING per-column 4-byte matrix padding (MAT3 of u8 == 12, of u16 == 24)
                     // MAT4 / MAT3 of f32 match sizeof(tg::mat4f) / sizeof(tg::mat3f)
```

```cpp
// a node keeps the transform form the file used — `matrix` and TRS are mutually exclusive in the spec
node const& n = doc.nodes[0];
n.has_matrix ? use(n.matrix) : use(n.translation, n.rotation, n.scale); // tg::mat4f / vec3f + quat_f + vec3f
```

```cpp
// skins and animations, read as stored: no pose is evaluated and no keyframe sampled
skin const& sk = doc.skins[0];   n.skin;                     // the skin deforming node n's mesh, invalid for none
cc::span<node_index const> js = doc.joints_of(sk);          // JOINTS_n indexes THIS run, not doc.nodes
sk.inverse_bind_matrices;  sk.skeleton;                      // a mat4 accessor, a joint each (invalid: identities); the root, if named
animation const& an = doc.animations[0];
doc.channels_of(an)[0];   // animation_channel { sampler (index into samplers_of(an)), node, path (translation | rotation | scale | weights | unknown) }
doc.samplers_of(an)[0];   // animation_sampler { input (f32 seconds), output, interpolation (linear | step | cubic_spline: 3 outputs a key) }
```

### FBX (`babel::fbx`)

Both encodings, every version from 6100 on; the parse is the vendored ufbx's, copied out into FBX's own object model.

```cpp
#include <babel-serializer/geometry/fbx.hh>

cc::result<babel::fbx::data> read(cc::read_stream& in, read_options = {});   // + span / string_view overloads
struct read_options { bool triangulate = false; i64 memory_limit = 0; cc::async_scheduler* scheduler = nullptr; };
// triangulate: ear clip | memory_limit: 0 = 32x input + 64 MiB, at most 4 GiB | scheduler: ufbx's parallel decoding + the per-mesh copy spread over it
cc::result<babel::fbx::data> read_structure(cc::read_stream& in, read_options = {});   // + span; no geometry: every mesh named and empty
babel::fbx::loading read_async(cc::pinned_data<byte const> bytes, read_options = {});   // { structure, complete }: cc::shared_async<data> each, both scheduled at once

auto const loading = babel::fbx::read_async(cc::make_pinned_data(cc::move(file_bytes)), {.scheduler = &cc::compute_scheduler()});
fetch_textures((co_await loading.structure).textures);   // milliseconds in: nodes, materials, textures, lights
draw(co_await loading.complete);                          // then everything, the same indices

auto const doc = babel::fbx::read(stream, {.triangulate = true}).value();
doc.info;       // file_info { version (7500 = FBX 2016), encoding (binary | ascii), creator, application, application_version }
doc.settings;   // scene_settings { right, up, front (axis::positive_x ..), unit_meters (0.01 = cm), original_unit_meters, frames_per_second }
doc.settings.is_left_handed();  // REPORTED, applied to nothing — the caller converts
doc.issues;  doc.has_issues();  doc.has_issue_of(kind);  doc.issue_report();   // as gltf's

doc.nodes;      // PARENTS FIRST; nodes[0] is the nameless root
n.parent;  doc.children_of(n);
n.local;  n.geometry;                         // transform { translation, rotation, scale } — the pivot chain composed
n.node_to_world;  n.geometry_to_world;        // tg::affine_transform3f, honoring n.inherit (FBX's scale inheritance)
n.mesh;  n.light;                             // mesh_index / light_index; several nodes naming one mesh is instancing
doc.materials_of(n);                          // span<material_index> — the node's material SLOTS, possibly empty
doc.material_of(n, m, f);                     // material_index face f draws with on node n; invalid where n has no such slot

doc.meshes;     // mesh { name, faces, face_holes, positions, normals, tangents, bitangents, uv_sets, color_sets, face_materials }
m.faces[f];                    // face { first_corner, corner_count } — polygons unless read with triangulate
m.positions.at(corner);        // corner_attribute<T> { values, indices }: one index per face corner, every mapping mode unified
m.normals.exists();            // false: both arrays empty
m.uv_sets[0].uvs.at(corner);   // V points UP the image, as FBX writes it
m.material_slot_of(f);         // index into materials_of(node), NOT into doc.materials — material_of does the lookup
m.is_hole(f);                  // a face FBX marks hidden; triangulation drops these

doc.materials;  // material { name, shading_model ("phong"), properties (own), defaults (template, SHARED pin), textures }
mat.find_property("DiffuseColor");   // property const* { name, type, value (vec4f), value_int, text }; own, then template default
mat.find_texture("NormalMap");       // texture_index — FBX connects a texture to a PROPERTY by name
doc.textures;   // texture { name, relative_filename, absolute_filename (as written, backslashes too), content (embedded, SHARED pin), wrap_u/v, uv_set }
doc.lights;     // light { type, decay, color, intensity (FBX Intensity / 100, no unit), local_direction (-Y), inner/outer_angle_degrees (FULL cone) }
```

Gotchas:

- **Materials belong to the node, not the mesh.** Two instances of one mesh may draw with different materials, so a face's slot means nothing without the node placing it.
  The slots follow the FIRST instance's count, and an instance listing more is an `unsupported` issue.
- **Nothing is converted.** Positions are in the file's axes and unit; `settings` says which, and a Z-up centimeter scene stays one.
  Axes that are not a permutation of X, Y and Z, or a unit outside 1e-9 to 1e9 meters, fall back to FBX's default with a `malformed` issue.
- **A read spread over a scheduler is the same read**, field for field and issue for issue: only where the work runs changes.
  Bistro's 114 MB exterior reads about five times faster over a 15-worker pool, and its structure alone in a few tens of milliseconds.
- **A memory ceiling bounds every read** (`memory_limit`): an array's stated count is allocated before its bytes are, so a crafted file is an error rather than gigabytes.
  A plain stream cannot say how long it is and gets 1 GiB; the span overloads scale it to the input, at most 4 GiB, split evenly between ufbx's working memory and the scene.
  The copy of the meshes is budgeted against the whole limit before it starts, since it writes per corner what ufbx shares.
- **A mesh past `i32` counts is an error**, since every index here is an `i32`.
- **No file is opened.** A texture is its file names and its embedded bytes; resolving a name is the caller's policy, which babel owns none of.
  Both names are untrusted: absolute, drive-lettered, UNC or climbing out with `..`, `relative_filename` included.
- **Cameras, animation, skinning, blend shapes, constraints, markers, LOD groups and curves are not read**, and each is an `unsupported` issue rather than silence.

## Images & Fonts

Pixels and outlines.

### Images (`babel::image` + `babel::png` / `babel::jpg` / `babel::hdr` / `babel::pfm` / `babel::dds` / `babel::ktx2` / `babel::tga`)

Two layers: low-level per-format codecs that expose the format's own metadata, and an aggregator for "just the pixels".
`png` decodes through the vendored **libspng** and `jpg` through the vendored **stb** — always linked, never visible from a babel header, and never reached by the aggregator.
`hdr` / `pfm` / `dds` / `tga` are fully native and reach no backend at all, and `bcn` is the native BCn block decoder under `dds`.

```cpp
#include <babel-serializer/image/image.hh>  // aggregator — the "I just want pixels" layer

cc::result<babel::image::image> read(cc::span<cc::byte const> bytes, {.max_decoded_bytes = 1 << 28}); // auto-detects PNG / JPG / HDR / PFM / DDS / TGA; the budget binds DDS / TGA
cc::result<babel::image::image> read(cc::span<cc::byte const> bytes, babel::image::format fmt); // no detection
cc::result<babel::image::image> read(cc::read_stream& in);            // slurps, then decodes
cc::result<babel::image::format> detect_format(cc::span<cc::byte const> bytes); // magic bytes; TGA (no magic) last

struct image {                        // row-major, top-left origin, tightly packed
    int width; int height; int channels;      // 1 gray / 2 gray+alpha / 3 rgb / 4 rgba
    babel::image::component comp;             // u8 (png/jpg/tga/dds) | u16 (16-bit png, host-endian) | f32 (hdr/pfm/float dds)
    cc::vector<cc::byte> pixels;
    bool is_empty(); int bytes_per_component(); isize row_stride();
    cc::span<float const> samples_f32();      // the pixels as floats; empty unless comp == f32
};

// writing — babel's first writer. encode -> bytes, or write to a stream. jpg_quality ignored by every other format.
// dds and tga are read-only: encode errors.
cc::result<cc::vector<cc::byte>> encode(image const&, babel::image::format fmt, {.jpg_quality = 90});
cc::result<cc::unit> write(cc::write_stream& out, image const&, babel::image::format fmt, {...});
```

```cpp
#include <babel-serializer/image/png.hh>   // low-level PNG: pixels + native metadata
#include <babel-serializer/image/jpg.hh>   // low-level JPG: pixels + native metadata

babel::png::data p = babel::png::read(bytes).value();
p.width; p.height; p.channels; p.pixels;       // channels follow the file: 1 gray / 2 gray+alpha / 3 rgb / 4 rgba, +1 for a tRNS chunk
p.decoded;                                     // u8, or u16 for a 16-bit PNG — HOST-endian, unlike the file
p.bit_depth; p.color; p.interlace;             // native IHDR fields; 1/2/4-bit unpacks to u8, so bit_depth is where it survives
p.gamma; p.srgb_intent; p.icc_profile; p.texts; p.physical;  // gAMA / sRGB / iCCP / tEXt+zTXt+iTXt / pHYs, read AND written

babel::jpg::data j = babel::jpg::read(bytes).value();
j.bit_depth; j.progressive; j.chroma; j.jfif_density; // native SOF/JFIF fields
j.icc_profile; j.exif; j.comments;                    // [todo] designed, not yet populated

babel::png::encode(p, {.compression_level = 9});  // -1 (zlib default) .. 9; depth from `decoded`, always non-interlaced
babel::jpg::encode(j, {.quality = 90});           // + write(stream, ...) for both
```

```cpp
#include <babel-serializer/image/hdr.hh>   // low-level Radiance HDR: f32 radiance + the header's variables
#include <babel-serializer/image/pfm.hh>   // low-level PFM: f32 samples + scale and byte order

babel::hdr::data h = babel::hdr::read(bytes).value();
h.samples_f32();                               // width * height * 3 linear values, top-left origin
h.format;                                      // pixel_format::rgbe | ::xyze, from the FORMAT= line
h.run_length_encoded; h.stored_bottom_up;      // what the file did; `pixels` are normalized either way
h.exposure; h.pixel_aspect; h.software;        // parsed header variables (cc::optional / cc::string)
h.variables;                                   // every KEY=value line, in file order

babel::hdr::encode(h, {.run_length_encode = true});  // false writes flat RGBE; a width outside [8, 0x7fff] is flat regardless

babel::pfm::data f = babel::pfm::read(bytes).value();
f.channels;                                    // 3 for the "PF" magic, 1 for "Pf"
f.scale;                                       // the header's factor — metadata, NOT applied to the samples
f.byte_order;                                  // what the file used; `pixels` are always host order

babel::pfm::encode(f, {.byte_order = babel::pfm::endianness::little});  // + write(stream, ...)
```

```cpp
#include <babel-serializer/image/dds.hh>   // low-level DDS: the header, the format, every subresource as stored
#include <babel-serializer/image/tga.hh>   // low-level TGA: u8 pixels + the header's origin, depth and alpha bits
#include <babel-serializer/image/bcn.hh>   // one BCn block -> 16 texels; no container

babel::dds::data t = babel::dds::read(cc::make_pinned_data(cc::move(bytes))).value(); // zero-copy; span overload copies
t.format;                                      // pixel_format: bc1..bc7 (+ _srgb / _snorm), rgba8 / bgra8 / ..., or masked
t.alpha;                                       // alpha_mode; DXT2 / DXT4 resolve to bc2 / bc3 + premultiplied
t.width; t.height; t.depth; t.mip_count; t.array_size; t.is_cube; t.cube_faces;
t.file_header;                                 // the stored legacy + DX10 fields: FourCC, masks, DXGI number, ...
t.subresources;                                // file order: layer, then face, then mip — each a pinned view of the input
t.find(layer, face, mip);                      // -> subresource const*, nullptr where absent
babel::dds::decode_rgba8(t, sub, {.max_decoded_bytes = 1 << 28}); // -> result<vector<byte>> rgba8; errors for a float format or past the budget
babel::dds::decode_rgba32f(t, sub);            // -> result<vector<float>>; every format, signed ones in -1..1, BC1-BC5 unrounded
babel::dds::decode_rgba32f_into(t, sub, out);  // the same into caller memory, four floats per texel
babel::dds::is_block_compressed(fmt); is_float(fmt); is_srgb(fmt); mip_extent(base, level);

#include <babel-serializer/image/ktx2.hh>  // low-level KTX 2.0: header, levels, every subresource; Basis Universal refused
babel::ktx2::data k = babel::ktx2::read(pinned, {.scheduler = &cc::compute_scheduler()}).value(); // levels decode as tasks
auto task = babel::ktx2::read_async(pinned, {});  // -> shared_async<data> on the compute pool; many textures share it
k.pixel_format;                                // format, whose values ARE vkFormat numbers: bc1..bc7, rgba8, rgba16f, ...
k.width; k.height; k.depth; k.mip_count; k.layer_count; k.face_count; k.is_cube(); k.is_array();
k.is_srgb_transfer; k.is_premultiplied_alpha;  // from the data format descriptor
k.find(layer, face, mip);                      // -> subresource const*; .bytes: a view of the input (plain) or of its decoded level (zstd / zlib)
k.find_key("KTXorientation");                  // key/value data; a text value keeps its NUL
babel::ktx2::image_byte_size(fmt, w, h, d); block_byte_size(fmt); is_block_compressed(fmt); is_float(fmt); is_srgb(fmt);

babel::tga::data g = babel::tga::read(bytes, {.max_decoded_bytes = 1 << 28}).value();  // the budget is checked before allocating
g.channels;                                    // 1 gray / 2 gray+alpha / 3 rgb / 4 rgba, from depth, palette and alpha bits
g.type; g.run_length_encoded; g.pixel_depth; g.alpha_bits; g.stored_bottom_up; g.stored_right_to_left;

babel::bcn::small_block(ptr); babel::bcn::large_block(ptr);   // fixed_span<byte const, 8 / 16>; the length is the constructor's precondition, unchecked
babel::bcn::decode_bc1(block) / decode_bc2 / decode_bc3 / decode_bc7 -> rgba8_block;   // .rgba[texel * 4 + c]
babel::bcn::decode_bc4(block, is_signed) / decode_bc5(block, is_signed) -> rgba8_block; // (r,0,0,1) / (r,g,0,1); signed: 128 for 0
babel::bcn::decode_bc6h(block, is_signed) -> rgba32f_block;  // Khronos's half-float results widened, alpha 1
babel::bcn::decode_bc1_f32(block) ... decode_bc5_f32(block, is_signed);  // exact interpolants, before rounding
babel::bcn::decode_bc4_channel(block, is_signed);            // the channel as integers: 0..255 or -127..127
```

### Fonts (`babel::font`)

```cpp
#include <babel-serializer/font/font.hh>

auto const f = babel::font::read(pinned_bytes, face_index = 0).value(); // face; + span (COPIES) / read_stream overloads
                                                                        // keeps the bytes; decodes a glyph only when asked
f.metrics();          // face_metrics { units_per_em, glyph_count, ascender, descender, line_gap, bounds } in font units
f.outlines();         // outline_format::truetype | cff | none — only glyf is decoded today
f.glyph_for(U'A');    // -> optional<glyph_id> via cmap 4 / 12; nullopt when the face has none (or maps it to .notdef)
f.horizontal(g);      // horizontal_metric { advance, left_side_bearing } from hmtx
f.pair_kerning(a, b); // i32 advance change after a when b follows, font units: one language system's GPOS `kern` lookups, else legacy `kern` summed
f.outline(g);         // -> result<glyf_outline>: AS STORED — points + on_curve flags + contour_ends, or components
o.is_composite();  o.is_empty();   // a space has no record at all and reads as empty, not as an error
c.glyph  c.args_are_offset  c.arg1  c.arg2  c.xx c.xy c.yx c.yy   // a component's placement, F2Dot14 decoded
```

Gotchas:

- **Nothing is transformed.** No implied midpoints, no composite flattening, no curves: sr's `slug_outline_of` builds those.
- **A font file is untrusted input.** Every read is bounds-checked into an error; a truncated file never reads out of range.
- **CFF / CFF2 outlines are not read yet**: `outlines()` says `cff` and `outline` fails.

## Data & Traces

A database engine, and trace files.

### SQLite (`babel::sqlite`)

A live database engine, not a stream parser — a thin RAII wrapper over an open connection.
Full read/write.

```cpp
#include <babel-serializer/data/sqlite.hh>

bool ok = babel::sqlite::is_available();  // false if the backend wasn't compiled in (fetch-on-demand)

// open: file (create if missing) / existing file read-only / :memory: / a serialized byte image
cc::result<babel::sqlite::database, babel::sqlite::error> babel::sqlite::database::open(cc::string_view path);
cc::result<babel::sqlite::database, babel::sqlite::error> babel::sqlite::database::open_readonly(cc::string_view path);
cc::result<babel::sqlite::database, babel::sqlite::error> babel::sqlite::database::open_memory();
cc::result<babel::sqlite::database, babel::sqlite::error> babel::sqlite::database::open_blob(cc::span<cc::byte const> bytes);

auto db = babel::sqlite::database::open_memory().value(); // move-only; closes the handle on destruction
```

```cpp
// every call reports babel::sqlite::error — a code, SQLite's own result code, and the message
struct babel::sqlite::error { error_code code; i32 native_code; cc::string message; };
// unknown / backend_missing / not_a_database / corrupt / busy / cannot_open / read_only / io_error / constraint / full / misuse
e.code == babel::sqlite::error_code::busy;  // branch on the code; never match on message text
// copyable, unlike cc::any_error — a caller can latch the first failure and still read it later
// converts implicitly into cc::result<T, cc::any_error>, so a caller that ignores the code loses nothing
```

```cpp
db.exec("CREATE TABLE t(id INTEGER, name TEXT)");        // result-less SQL (DDL / INSERT / PRAGMA / transactions)
db.exec("INSERT INTO t VALUES (1, 'shaped')");
i64 rows = db.changes();                                  // rows touched by the last statement
i64 rowid = db.last_insert_rowid();
cc::vector<cc::byte> image = db.serialize();              // dump the main db to a byte image (round-trips via open_blob)
```

```cpp
babel::sqlite::statement stmt = db.query("SELECT id, name FROM t WHERE id = ?1").value(); // == prepare, reads as intent
stmt.bind(1, i64(1));            // parameters are 1-based (SQLite convention); overloads: i64 / double / string_view / span<byte const>
stmt.bind_null(2);

for (auto row : stmt)            // single-pass range-for over result rows
{
    i64 id            = row.as_i64(0);      // columns are 0-based; accessors coerce per SQLite rules
    cc::string_view s = row.as_string(1);   // bytes owned by SQLite — valid only until the next step
    cc::span<cc::byte const> b = row.as_blob(2);
    bool null = row.is_null(0);
    babel::sqlite::column_kind k = row.column_type(0); // null / integer / real / text / blob
}
if (!stmt.is_ok())               // a step error ends the loop silently; read it afterwards
    use(stmt.last_error());      // sqlite::error const& — named last_error so it doesn't hide the type

stmt.reset();                    // re-execute (keeps bound parameters); clear_bindings() resets them to NULL
```

```cpp
// connection configuration — each returns a cc::result
db.set_journal_mode(babel::sqlite::journal_mode::wal);   // delete_journal / truncate / persist / memory / wal / off
db.get_journal_mode();                                    // -> result<journal_mode>: what it ACTUALLY is, not what was asked
db.set_busy_timeout(250);                                 // ms a blocked write waits; 0 = do not wait
db.set_foreign_keys(true);                                // SQLite defaults this OFF — ON DELETE CASCADE needs it
db.get_foreign_keys();                                    // -> result<bool>

// the two file-header fields the application owns; both survive a reopen and live outside any table
db.set_application_id(0x56444F43);  // whose file this is, to anything inspecting it; SQLite never reads it
db.get_application_id();            // -> result<i32>; 0 on a database nobody has stamped
db.set_user_version(1);             // the format version
db.get_user_version();              // -> result<i32>; reading it is the FIRST page read, so not_a_database surfaces here
```

```cpp
// one transaction: commit() publishes it, anything else rolls it back
auto tx = db.begin_transaction().value();  // move-only
db.exec("INSERT INTO t VALUES (2, 'atomic')");
tx.commit();                               // the reporting path; the destructor cannot report
tx.is_open();                              // false once committed or moved from
```

```cpp
// incremental blob I/O: read one BLOB cell in pieces, without materializing the row
auto h = db.open_blob_handle({.table = "chunks", .column = "data", .rowid = 1}).value(); // NOT open_blob (that's a whole db)
isize n = h.size();                        // the whole value's size in bytes
h.read_at(offset, out_span);               // the range must lie inside the blob; past the end is an error
h.reopen(other_rowid);                     // same handle, next row — cheaper than opening another
// read-only for now; the row's table must be a rowid table (a WITHOUT ROWID one cannot be reached this way)
```

### Chrome Trace (`trace/chrome_trace.hh`)

Writes a `cc::rec::recording` as Chrome Trace Event JSON — the first thing that lets you LOOK at a recording rather than assert on one.
Write-only: we write traces for other tools to read, and read our own recordings through `cc::rec`.

```cpp
#include <babel-serializer/trace/chrome_trace.hh>
babel::chrome_trace::encode(recording);              // -> cc::result<cc::vector<byte>>
babel::chrome_trace::write(out_stream, recording);   // -> cc::result<cc::unit>; encode + write

babel::chrome_trace::write_options{
    .process_id = 1, .process_name = "shaped-core",
    .include_system_events = false,  // gaps / chunk acquisition / dropped spans: noise until you ask about the recorder
    .include_logs = true, .include_values = true, .include_stats = true, .include_scopes = true,
    .pretty = true,                  // one event per line, so a diff or a grep works
};
```

The mapping:

| cc::rec | Chrome Trace | note |
|---|---|---|
| `scope_begin` / `scope_end` | `"B"` / `"E"` | a scope that never closed still renders instead of being dropped |
| `marker`, `value`, `log` | `"i"` instant | the payload's declared fields land in `args` |
| `stat_snapshot` | `"C"` counter | the reading |
| `stat_accumulate` | `"C"` counter | the **running total** — a counter track shows a level, not a delta |
| a domain | `cat` | so a viewer filters per library |

Timestamps are microseconds **relative to the earliest event**, not since the epoch: absolute time would spend most of a double's precision on a number no viewer shows.

Run `uv run dev.py example babel-serializer/chrome-trace` for a synthetic workload, its query output and a trace file.

## Gotchas

Only what the signatures above cannot tell you.

- **OBJ errors carry the line number**, as a `cc::result` error.
- **OBJ records, never applies.** No triangulation and no dedup, so polygons stay polygons; `usemtl` / `o` / `g` become named face spans and `s` is skipped outright.
- **glTF buffer views outlive the document.** `buffer::data` and `accessor_view::bytes` carry the pin, so they survive both the `data` and the caller's own handle.
  `accessor_view::element(i)` does *not* — it is a plain span into the view.
- **glTF `resolved` implies the exact length.** A resolved buffer has `data.size() == byte_length`, and a GLB BIN chunk is trimmed past its padding.
  `resolved == false` with empty `data` means an external URI nobody fetched, so supply `read_options::resolve_uri`.
  The URI arrives exactly as the file spelled it; percent-decoding and base-path policy are yours.
- **glTF is strict about bytes, lenient about everything else.**
  Hard errors: a sparse accessor, an unknown `componentType` / `type` / `mode`, and any range escaping its bufferView or buffer.
  A non-empty `extensionsRequired` is one too, which is what refuses Draco / meshopt / basisu by name.
  Skipped: unknown members, `extras` and morph targets.
  A wrong JSON type on an *optional* scalar falls back to the default.
- **glTF `.value()` is not the whole answer — check `issues`**, which names every element the reader skipped, could not resolve, or tolerated.
  A usable-but-incomplete import is the normal case for a real asset, and a file the reader fully understood leaves `has_issues()` false.
- **glTF hands back encoded image bytes, never pixels.** `image::data` is the PNG/JPEG payload — feed it to `babel::image::read`.
  `babel::gltf` does not depend on `babel::image`.
- **glTF node transforms are not composed.** The reader never multiplies TRS into a matrix and never flattens the hierarchy; `has_matrix` says which fields are authoritative.
- **Cross into a glTF index enum explicitly**, with `int(x)` — the strong enums allow no implicit conversion.
- **SQLite: branch on `is_available()`, never on a macro.** The fetch-on-demand backend may be absent, and the API is declared and callable either way.
- **SQLite rows are valid only until the next step.** A `row`, and any `as_string()` / `as_blob()` it hands back, dies with it.
  Copy out with `cc::string::create_copy_of` to keep it.
  `database` and `statement` are move-only and own their handle.
- **A SQLite step error is sticky, not per-row.** The range-for just ends, so read `is_ok()` / `error()` after the loop.
- **A SQLite blob handle is invalidated by a write to its row**, including one through another connection.
  `read_at` then errors rather than returning stale bytes; `reopen` is how the handle comes back.
- **A SQLite transaction's rollback cannot report.** The destructor rolls back silently, so a caller who needs to know the write landed calls `commit()` and reads its result.
  Transactions do not nest — a nested `begin_transaction` is an ordinary error.
- **`get_journal_mode` is not a readback of `set_journal_mode`.** A mode can be refused — an in-memory database is always `memory`, whatever WAL was asked for.
  That is exactly why it is read rather than assumed.
- **JPG is lossy, PNG lossless.** Round-trip PNG for exact pixels, and expect small per-channel deltas through JPG.
- **`channels` is the *decoded* count**, since palette PNGs are de-palettized and Adam7 is de-interlaced.
  The native `color` / `interlace` fields still report the original encoding.
- **The sample type follows the format.** JPEG and TGA decode to `u8` and HDR / PFM to `f32`.
  PNG spans two, `u16` for a 16-bit file and `u8` for every other depth; DDS spans two as well, `f32` for BC6H and the float formats.
  `encode` errors on a mismatch rather than reinterpreting the buffer, so check `comp` after a `read` that picked its own format.
- **HDR is lossy and PFM is not.** RGBE quantizes a pixel's three mantissas against one shared exponent (~0.2% of the pixel's largest channel); PFM stores the bits, so its round-trip is exact.
- **HDR and PFM both store rows the other way up**, and both are flipped to a top-left origin on read — `stored_bottom_up` reports what the HDR file did.
- **The aggregator keeps one image of a DDS texture**: mip 0 of the first layer and face, the first slice of a volume, always 4 channels.
  Use `babel::dds` for the rest, or for the blocks themselves.
- **BC5 decodes to (x, y, 0, 1)**, and a normal's z is the consumer's to reconstruct; BC4 is (r, 0, 0, 1).
  The first BC5 block is red, ATI2 included.
- **Signed BC4 / BC5 land biased in 8 bits** (-1 -> 0, 0 -> 128, 1 -> 255), the unused channels as 128; `decode_rgba32f` has the signed values.
- **The decode budget defaults to 256 MiB**: 8192 x 8192 in rgba8, but only 4096 x 4096 in rgba32f; the largest `isize` disables it.
- **A DDS's stored pitch is ignored**: rows are read tightly packed, so a DWORD-padded legacy file reads skewed.
- **A TGA has alpha only where its descriptor declares attribute bits**, at 16 and 32 bits alike; otherwise the image is rgb.
  An alpha that is zero at every pixel reads as opaque, as DirectXTex reads it, and `alpha_was_all_zero` says so.
- **TGA has no magic.** `detect_format` takes a TGA 2.0 footer or, failing that, a header that parses — a guess, so pass the format to `read` when you know it.
- **Image rows carry no padding**: `row_stride() == width * channels * bytes_per_component()`.
- **`babel::png::encode` wants the buffer size exactly.** `width * height * channels * (decoded == u16 ? 2 : 1)`, so a buffer that merely fits is `decoded` disagreeing with it and is an error.
- **A PNG decode caps dimensions and ancillary-chunk memory**, because the input is untrusted and libspng's own defaults are effectively unbounded.
  A file past either ceiling is an error, not a truncated decode.

## Umbrellas

```cpp
#include <babel-serializer/data/sqlite.hh>   // just SQLite
#include <babel-serializer/geometry/obj.hh>  // just OBJ
#include <babel-serializer/geometry/gltf.hh> // just glTF / GLB
#include <babel-serializer/geometry/fbx.hh>  // just FBX
#include <babel-serializer/image/png.hh>     // just PNG (low-level)
#include <babel-serializer/image/jpg.hh>     // just JPG (low-level)
#include <babel-serializer/image/hdr.hh>     // just Radiance HDR (low-level)
#include <babel-serializer/image/pfm.hh>     // just PFM (low-level)
#include <babel-serializer/image/dds.hh>     // just DDS (low-level)
#include <babel-serializer/image/tga.hh>     // just TGA (low-level)
#include <babel-serializer/image/bcn.hh>     // just the BCn block decoders
#include <babel-serializer/image/image.hh>   // the image aggregator
#include <babel-serializer/all.hh>           // everything
```

base64, JSON and markdown live one library down, in [babel-data](../babel-data/cheat-sheet.md) — `all.hh` pulls them in too.
