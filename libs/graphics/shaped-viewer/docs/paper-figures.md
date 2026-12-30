# Figures for a paper

How a project renders 3D figures for print with sv: white paper, soft shadows, thin mesh edges, a few accent colors, and vector labels.

Every figure is path-traced into two PNGs with alpha: the objects, and the ground's shadow alone.
A Python script composites the panels and sets the labels as text, so changing a label or the shadow's strength needs no rendering.

The code is complete.
Get it running unchanged, then replace `example()`.

## What it needs

- **A project on shaped-core**: [starting-a-project](../../../../docs/guides/starting-a-project.md) for a fresh one.
- `visible_to_camera` and `render_channel::radiance` in the [cheat sheet](../cheat-sheet.md); a checkout without them is too old.
  `uv run dev.py submodules sync --tip` updates it.
- Windows and a GPU with ray tracing, as written; dev.py fetches DXC.

In the root `CMakeLists.txt`:

```cmake
# add to SC_LIBRARIES, whose entries bring their own dependencies:
#   typed-geometry babel-serializer nexus shaped-graphics shaped-shader-library shaped-shader-compiler-dxc shaped-viewer
set(SC_BUILD_SGL ON) # before add_subdirectory(extern/shaped-core EXCLUDE_FROM_ALL)
add_subdirectory(apps/figures)
```

## apps/figures/CMakeLists.txt

```cmake
if(NOT WIN32 OR NOT SC_HAS_DXC_COMPILER)
    return()
endif()
add_executable(figures main.cc)
sc_nexus_binary(figures KINDS tool)
target_link_libraries(figures PRIVATE babel-serializer nexus shaped-viewer)
```

## apps/figures/main.cc

```cpp
#include <babel-serializer/image/image.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/streams/file_stream.hh>
#include <clean-core/string/format.hh>
#include <clean-core/string/print.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/args/args.hh>
#include <nexus/async-test.hh>
#include <nexus/run.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-viewer/all.hh>
#include <typed-geometry/linalg/cross.hh>
#include <typed-geometry/linalg/quat.hh>
#include <typed-geometry/linalg/vec_ops.hh>

using namespace cc::primitive_defines;

namespace
{
// ---- style: lengths are for a scene about 3 units across ----
constexpr u32 teal = 0x0E938A, orange = 0xE07A1F, purple = 0x7B4FB5, ink = 0x1B2233, surface = 0xEEF0F4;
constexpr f32 wire_radius = 0.0028f, curve_radius = 0.011f;

/// The linear color of an sRGB hex code, as materials take it.
tg::vec3f color(u32 hex)
{
    auto out = tg::vec3f();
    for (auto k = 0; k < 3; ++k)
    {
        auto const c = f32((hex >> (16 - 8 * k)) & 0xFF) / 255.0f;
        out[k] = c <= 0.04045f ? c / 12.92f : tg::pow((c + 0.055f) / 1.055f, 2.4f);
    }
    return out;
}

sv::material_id openpbr()
{
    auto& lib = *sv::acquire_material_library().value();
    return lib.acquire(sv::material::create("figure", lib.acquire_type(sv::builtin_material::openpbr).value(), {}));
}

sv::quadric_set lines(cc::string name, u32 hex)
{
    auto out = sv::quadric_set();
    out.name = cc::move(name);
    out.material = openpbr();
    out.attributes = {sv::mesh_attribute::create_value("base_color", color(hex)),
                      sv::mesh_attribute::create_value("specular_weight", 0.3f)};
    return out;
}

/// Everything stands on the ground, y = 0.
struct figure
{
    cc::string name;
    cc::vector<sv::mesh> meshes;
    cc::vector<sv::quadric_set> quadrics;
    sv::camera camera;
    f64 aspect = 1.0;
};

/// What the camera sees in a pass; what it does not see still lights and shadows the rest.
enum class pass
{
    all,
    objects,
    shadow,
    ground
};

void author(sv::view_ref view, figure const& f, sv::mesh const& ground, pass p, int samples)
{
    auto scene = view.add_scene();
    scene.settings({.expected_samples_per_pixel = u32(samples),
                    .channels = u32(sv::render_channel::radiance),
                    .max_bounces = 4,
                    .mode = sv::render_mode::wavefront});
    scene.background(sv::background::uniform(tg::vec3f(0.62f, 0.62f, 0.62f)));
    auto const b = f.camera.basis(); // soft key from the camera's upper left
    auto const d = -tg::normalize(-b.right * 0.55 + tg::vec3d(0, 1, 0) - b.forward * 0.35);
    scene.add_sun_light("key", tg::vec3f(f32(d[0]), f32(d[1]), f32(d[2])), tg::angle_f::make_from_degree(16.0f)).lux(1.5f);

    scene.add_mesh(ground).visible_to_camera(p != pass::objects);
    if (p == pass::ground)
        return;
    for (auto const& m : f.meshes)
        scene.add_mesh(m).visible_to_camera(p != pass::shadow);
    for (auto const& q : f.quadrics)
        scene.add_quadrics(q).visible_to_camera(p != pass::shadow);
}

f32 encode_srgb(f32 c)
{
    c = cc::clamp(c, 0.0f, 1.0f);
    return c <= 0.0031308f ? 12.92f * c : 1.055f * tg::pow(c, 1.0f / 2.4f) - 0.055f;
}
byte to_byte(f32 c)
{
    return byte(u8(cc::clamp(c, 0.0f, 1.0f) * 255.0f + 0.5f));
}

cc::result<cc::unit> write_png(cc::string const& path, tg::vec2i size, cc::vector<byte> rgba)
{
    auto const png = babel::image::encode(
        {.width = size[0], .height = size[1], .channels = 4, .pixels = cc::move(rgba)}, babel::image::format::png);
    if (png.has_error())
        return cc::error(cc::format("cannot encode {}", path));
    auto file = cc::file_write_stream_adapter::create(path);
    if (file.has_error())
        return cc::error(cc::format("cannot write {}", path));
    cc::write_stream out = file.value();
    CC_RETURN_IF_ERROR(out.write(png.value()));
    CC_RETURN_IF_ERROR(out.flush());
    return cc::unit{};
}

sv::mesh make_ground()
{
    auto const e = 200.0f;
    auto const quad = cc::vector<tg::pos3f>{tg::pos3f(-e, 0, -e), tg::pos3f(-e, 0, e), tg::pos3f(e, 0, e),
                                            tg::pos3f(-e, 0, -e), tg::pos3f(e, 0, e),  tg::pos3f(e, 0, -e)};
    return {.name = "ground",
            .geometry = sv::triangle_geometry::create_from_positions(quad),
            .attributes = {sv::mesh_attribute::create_value("base_color", tg::vec3f(0.8f, 0.8f, 0.8f)),
                           sv::mesh_attribute::create_value("specular_weight", 0.0f)}};
}

cc::shared_async<int> render(figure f, cc::string out, int height, int samples)
{
    auto const ground = make_ground();
    auto const ctx = sv::acquire_viewer_context();
    if (ctx.has_error())
    {
        cc::eprintln("no graphics device: {}", ctx.error().to_string());
        co_return 1;
    }
    auto const size = tg::vec2i(int(height * f.aspect + 0.5), height);
    ctx.value()->download.set_budget(cc::max(isize(16) << 20, isize(size[0]) * size[1] * 48)); // the float readback

    cc::vector<tg::vec4f> layers[3]; // linear, premultiplied, coverage in w
    pass const passes[] = {pass::objects, pass::shadow, pass::ground};
    for (auto i = 0; i < 3; ++i)
    {
        auto const n = passes[i] == pass::objects ? samples : 4 * samples; // the shadow is a ratio, where noise shows most
        auto const rendering = sv::render_settled(cc::format("{}-{}", f.name, i),
                                                  {.size = size, .samples = u32(n), .timeout_seconds = 600.0},
                                                  [&](sv::frame& frame)
                                                  {
                                                      auto view = frame.window().view();
                                                      view.camera(f.camera);
                                                      author(view, f, ground, passes[i], n);
                                                  });
        auto image = co_await cc::async_as_result(rendering);
        if (image.has_error() || !image.value().settled || image.value().channels.empty())
        {
            cc::eprintln("{}: pass {} did not settle", f.name, i);
            co_return 1;
        }
        layers[i] = cc::move(image.value().channels[0].values);
    }

    auto const pixels = isize(size[0]) * size[1];
    auto foreground = cc::vector<byte>::create_defaulted(pixels * 4);
    auto shadow = cc::vector<byte>::create_defaulted(pixels * 4); // black, the shadow as alpha
    auto const luminance = [](tg::vec4f const& v) { return 0.2126f * v[0] + 0.7152f * v[1] + 0.0722f * v[2]; };
    for (auto i = isize(0); i < pixels; ++i)
    {
        auto const lit = luminance(layers[2][i]);
        auto const taken = lit > 0 ? 1.0f - luminance(layers[1][i]) / lit : 0.0f;
        shadow[i * 4 + 3] = to_byte((taken - 0.015f) / 0.985f); // less the faint sky shadow that reaches any edge
        auto const alpha = cc::clamp(layers[0][i][3], 0.0f, 1.0f);
        foreground[i * 4 + 3] = to_byte(alpha);
        for (auto k = 0; k < 3; ++k)
            foreground[i * 4 + k] = to_byte(alpha > 0 ? encode_srgb(layers[0][i][k] / alpha) : 0.0f);
    }
    if (write_png(cc::format("{}/{}-foreground.png", out, f.name), size, cc::move(foreground)).has_error()
        || write_png(cc::format("{}/{}-shadow.png", out, f.name), size, cc::move(shadow)).has_error())
    {
        cc::eprintln("cannot write to {}", out);
        co_return 1;
    }
    co_return 0;
}

/// The example to replace: a torus on the ground, smooth white, with its mesh edges and a teal curve around it.
figure example()
{
    auto f = figure{.name = "example", .aspect = 1.4};
    f.camera = sv::camera::orbiting(tg::pos3d(0, 0.4, 0), 12, tg::angle_d::make_from_degree(-35),
                                    tg::angle_d::make_from_degree(30));
    f.camera.projection.vertical_fov = tg::angle_d::make_from_degree(12 * 1.5); // 1.5x margin, so no shadow is cut off

    constexpr auto radius = 0.42;
    auto const outward = [](f64 u, f64 v) // the unit normal at u around the axis and v around the tube, both in turns
    {
        auto const a = tg::angle_d::make_from_degree(360 * u);
        auto const b = tg::angle_d::make_from_degree(360 * v);
        return tg::vec3d(tg::cos(a) * tg::cos(b), tg::sin(b), tg::sin(a) * tg::cos(b));
    };
    auto const at = [&](f64 u, f64 v)
    {
        auto const a = tg::angle_d::make_from_degree(360 * u);
        auto const p = tg::vec3d(tg::cos(a), radius, tg::sin(a)) + outward(u, v) * radius;
        return tg::pos3f(f32(p[0]), f32(p[1]), f32(p[2]));
    };

    auto corners = cc::vector<tg::pos3f>();
    auto frames = cc::vector<tg::vec4f>(); // smooth normals: a tangent frame per corner, as a quaternion
    auto const add = [&](f64 u, f64 v)
    {
        auto const a = tg::angle_d::make_from_degree(360 * u);
        auto const n = outward(u, v);
        auto const t = tg::vec3d(-tg::sin(a), 0, tg::cos(a));
        auto const q = tg::quat_d::make_from_basis(t, tg::dual(tg::cross(n, t)), n);
        corners.push_back(at(u, v));
        frames.push_back(tg::vec4f(f32(q[0]), f32(q[1]), f32(q[2]), f32(q[3])));
    };
    auto wires = lines("edges", ink);
    constexpr auto nu = 64, nv = 28;
    for (auto i = 0; i < nu; ++i)
        for (auto k = 0; k < nv; ++k)
        {
            auto const u0 = f64(i) / nu, u1 = f64(i + 1) / nu;
            auto const v0 = f64(k) / nv, v1 = f64(k + 1) / nv;
            add(u0, v0), add(u1, v1), add(u1, v0);
            add(u0, v0), add(u0, v1), add(u1, v1);
            for (auto const& end : {at(u1, v0), at(u0, v1), at(u1, v1)})
                wires.add_line(tg::segment3f(at(u0, v0), end), wire_radius);
        }

    auto curve = lines("curve", teal);
    constexpr auto pieces = 400;
    for (auto i = 0; i < pieces; ++i)
    {
        auto const s = f64(i) / pieces, t = f64(i + 1) / pieces;
        curve.add_line(tg::segment3f(at(2 * s, 5 * s), at(2 * t, 5 * t)),
                       {.radius = curve_radius, .ends = sv::line_ends::round});
    }

    f.meshes.push_back({.name = "torus",
                        .geometry = sv::triangle_geometry::create_from_positions(corners),
                        .attributes = {sv::mesh_attribute::create_value("base_color", color(surface)),
                                       sv::mesh_attribute::create_value("specular_weight", 0.25f),
                                       sv::mesh_attribute::create_value("specular_roughness", 0.5f),
                                       sv::mesh_attribute::create("tangent_frame", sv::attribute_frequency::per_corner,
                                                                  cc::move(frames))},
                        .material = openpbr()});
    f.quadrics.push_back(cc::move(wires));
    f.quadrics.push_back(cc::move(curve));
    return f;
}
} // namespace

/// `figures show`: a window to orbit in, to find the view.
ASYNC_APP("show")
{
    auto const f = example();
    auto const ground = make_ground();
    auto frames = sv::interactive_async(f.name);
    while (auto* frame = co_await frames.next())
    {
        auto view = frame->window().view();
        view.initial_camera(f.camera); // only where it starts: `camera` every frame would pin it
        author(view, f, ground, pass::all, 256);
    }
}

ASYNC_COMMAND("render", default_entry)
{
    auto out = cc::string(".");
    auto height = 600;
    auto samples = 128;
    auto args = nx::args({.name = "figures", .description = "Renders 3D figures in layers."});
    args.arg({"out"}, out, {.desc = "an existing folder", .metavar = "DIR"});
    args.arg({"height"}, height, {.desc = "image height in pixels", .metavar = "N"});
    args.arg({"samples"}, samples, {.desc = "samples per pixel", .metavar = "N"});
    if (auto const r = args.parse(nx::test_args()); r.should_exit())
        co_return r.exit_code();
    co_return co_await cc::async_take(render(example(), out, height, samples));
}

int main(int argc, char** argv)
{
    return nx::run(argc, argv);
}
```

## apps/figures/composite.py

```python
# /// script
# requires-python = ">=3.11"
# dependencies = ["matplotlib>=3.10", "numpy>=2"]
# ///
import sys
from pathlib import Path
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

DIR = Path(sys.argv[1])
SHADOW = 0.5     # shadow strength, 1 = as rendered
MARGIN = 1.5     # how much wider an image is than its panel
PANELS = [("example", 0.0), ("example", 2.3)]  # image name, x in inches
W, H, ASPECT = 4.6, 1.9, 1.4

fig = plt.figure(figsize=(W, H))
ax = fig.add_axes([0, 0, 1, 1])
ax.axis("off")
for z, layer in enumerate(["shadow", "foreground"]):  # every shadow below every foreground
    for name, x in PANELS:
        image = plt.imread(DIR / f"{name}-{layer}.png").copy()
        if layer == "shadow":
            image[..., 3] *= SHADOW
            for axis in (0, 1):  # let it run out before the image's edge
                n = image.shape[axis]
                t = np.clip(np.minimum(np.arange(n), np.arange(n)[::-1]) / (0.16 * n), 0, 1)
                fade = t * t * (3 - 2 * t)
                image[..., 3] *= fade[:, None] if axis == 0 else fade[None, :]
        w = 2.3
        h = w / ASPECT
        cx, cy = x + w / 2, 0.1 + h / 2
        ax.imshow(image, extent=(cx - w * MARGIN / 2, cx + w * MARGIN / 2, cy - h * MARGIN / 2, cy + h * MARGIN / 2),
                  zorder=z, interpolation="none", aspect="auto")
ax.set(xlim=(0, W), ylim=(0, H))
ax.text(W / 4, H - 0.1, "(a) First", ha="center", va="center", fontsize=8, zorder=5)
fig.savefig(DIR / "figure.pdf")
fig.savefig(DIR / "figure.png", dpi=250)
```

## Running it

```bash
mkdir -p renders
uv run dev.py run figures --out renders         # example-foreground.png and example-shadow.png, in seconds
uv run dev.py run figures show                  # a window to orbit in
uv run apps/figures/composite.py renders        # renders/figure.pdf, and figure.png to look at
```

Raise `--height` and `--samples` for the final images.

## How the layers come about

- **Three passes of one scene, lit alike.**
  `visible_to_camera(false)` hides an item from the camera alone, so what is hidden still shadows and lights the rest.
- **The foreground** is the objects without the ground, whose bounce light they keep; the radiance channel is linear and premultiplied by its coverage.
- **The shadow** is 1 minus the ground's light with the objects hidden, over the ground's light without them.
  It continues behind the objects, so layers can be moved apart.
- **Every shadow goes below every foreground**, or one panel's shadow darkens the object beside it.
- **An image is 1.5 times wider than its panel**, in the field of view and in `composite.py`, so no shadow is cut off and panels may overlap.

## Pitfalls

- **The default `pbr` material reads no opacity**; `openpbr` does.
- **Colors to be read as values**, a heat map's, want `builtin_material::unlit` and its `color` attribute, per triangle or one for all.
- **Materials take linear colors**, so every hex code goes through `color()`.
- **Without a per-corner `tangent_frame`** a mesh is shaded flat.
- **Lines are quadrics**: real tubes with real shadows, as [quadrics](quadrics.md) describes.
  Half of a tube on an opaque surface lies inside it, so edges facing away hide by themselves.
- **Lengths are for a scene about 3 units across, standing on y = 0**: scale the scene, not the radii.
- **Render with `render_mode::wavefront`**; a raster capture may never finish ([issue](issues/bug-sv-capture-never-accumulates.md)).
- **`view.camera` every frame pins the view**, which a render wants and a window does not: `show` uses `initial_camera`.

## Labels at a 3D point

Labels belong in Python or LaTeX, never in the render.
To place one, project its point `p` with the figure's camera, `b` being `camera.basis()`:

```text
d    = p - camera.position
half = dot(d, b.forward) * tan(vertical_fov / 2)
x    = 0.5 + 0.5 * dot(d, b.right) / (half * aspect)     from the image's left, in [0, 1]
y    = 0.5 - 0.5 * dot(d, b.up) / half                   from its top
```

## Design advice

- One hue per concept, the same in every figure of the paper; the rest is ink, gray and white.
- A field in shades of its concept's hue; a signed one in blue, white and red.
- Objects opaque and white by default: transparency and filled helper surfaces soon become unreadable.
- One camera for all panels that show the same object.
- Few arrows and labels, clear of the lines, and on the same side of every panel.
- A shadow at half strength often prints better than at full.
- Look at the composited PNG after every change.
