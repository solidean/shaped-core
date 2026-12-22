# shaped-rendering cheat sheet

Concrete render routines and helpers on top of shaped-graphics.
Namespace `sr`.
Depends on shaped-graphics + shaped-shader-library.
Headers are included by full path from `src/`: `#include <shaped-rendering/<name>.hh>`.

> **Scope note:** the render-routine *framework* lives in **shaped-graphics** — `sg::render_routine`, `ctx.routines`, `sg::reload_generation`.
> See [shaped-graphics/cheat-sheet.md](../shaped-graphics/cheat-sheet.md) and [shaped-graphics/docs/render-routines.md](../shaped-graphics/docs/render-routines.md).
> `sr` hosts the concrete routines: Dear ImGui, blit, mipmap generation, denoising and upscaling today; tonemapping later.
> Format conventions live in [docs/guides/cheat-sheets.md](../../../docs/guides/cheat-sheets.md).

```cpp
#include <shaped-rendering/all.hh>   // umbrella (window API + concrete routines as they land)
```

**Recording domain:** `sr`.
Every `CC_LOG_*` and `CC_RECORD_*` site in this library is attributed to it; see [logging](../../base/clean-core/docs/logging.md).

## Windows & Input

A window, what the user does in it, and Dear ImGui over it.

### Windows

Always available.
Without a backend (SDL3 not fetched) `try_create` fails instead of the API disappearing.
`SR_HAS_WINDOW` (1/0) answers "is a backend compiled in" for the rare case you need it at compile time.

```cpp
#include <shaped-rendering/window.hh>

auto const wsys = sr::window_system::create({.headless = false});  // -> cc::unique_ptr<window_system>; try_create -> cc::result
//   .background — show windows WITHOUT activating them, and keep them at the bottom of the z-order until focused.
//   Defaults from the SC_REQUEST_BACKGROUND env var (sr::background_request_env_var), which `dev.py example
//   --background` sets; pass it explicitly to override the environment either way.
auto const win  = wsys->create_window({.title = "viewer", .width = 1280, .height = 720,
                                       .is_resizable = true, .is_visible = true,
                                       .has_decoration = true, .is_always_on_top = false,
                                       .has_taskbar_icon = true, .is_focusable = true});  // -> cc::unique_ptr<window>; size in LOGICAL units

wsys->poll_events();              // drains the OS queue; refreshes every live window. Once per frame.
wsys->windows();                  // -> cc::span<window* const>, creation order, non-owning
wsys->is_quit_requested();        // latched OS-level quit; clear_quit_request()
wsys->is_headless();

win->native_window();             // -> sg::native_window, platform-tagged; feeds sg::swapchain_description::window
win->width();  win->height();     // -> int, PIXELS (the swapchain's size), as of the last poll_events
win->logical_size();              // -> tg::vec2i, logical units (points on macOS) — what create_window and set_size take
win->pixel_density();             // -> float, pixels per logical unit: 2 on Retina, 1 on Windows/X11/headless
win->display_scale();             // -> float, pixel_density × the display's content_scale: what a UI scales its sizes by
win->position();                  // -> tg::pos2i, desktop coords (logical units), may be negative on a multi-monitor desktop
win->set_position(tg::pos2i(x, y));  win->set_size(tg::vec2i(w, h));  // logical units; write-through: the getter reads it back at once
win->set_mode(sr::window_mode::borderless_fullscreen);  // or windowed, exclusive_fullscreen; write-through, mode() reads it back
win->is_focused();                // -> bool, as of the last poll_events;  win->focus() asks for it
win->send_to_back();              // the opposite of focus(): behind everything, focus untouched. Windows-only, best-effort
wsys->is_background();            // -> bool; is this system keeping its windows out of the way
win->is_minimized();              // 0x0 while true
win->is_close_requested();        // latched; request_close() / clear_close_request()
win->title();  win->set_title(sv);
win->show();  win->hide();
win->system();                    // -> window_system& — the system it came from

wsys->set_cursor(sr::cursor_shape::text);   // arrow/text/wait/progress/crosshair/pointer/move/not_allowed/
wsys->cursor();                             //   resize_ns/resize_ew/resize_nesw/resize_nwse
wsys->set_cursor_visible(false);  wsys->is_cursor_visible();

wsys->clipboard_text();           // -> cc::string, empty if the clipboard holds no text
wsys->set_clipboard_text(sv);
wsys->has_clipboard_text();

wsys->displays();                 // -> vector<display_info>: position/size/work_position/work_size (desktop coords), pixel_density, content_scale
```

- **Two units.** Pixels: `width()`/`height()` and every mouse position and delta.
  Logical units: window sizes you ask for, `logical_size()`, and all desktop coordinates.
  `pixel_density()` converts; on a Retina Mac a 1280x720 window has a 2560x1440 back buffer.

- **Cursor and clipboard are process-global**, hence on the system rather than a window: one cursor shows at a
  time, whichever window the pointer is over.
- **`set_cursor` is cheap to call every frame** — the platform is only touched when the shape changes.
- **Hiding the cursor does not reset its shape**, so showing it again restores what was set.
- **Treat clipboard text as untrusted input** of unbounded size: it comes from any other application.

- **Poll once per frame, or the window hangs.**
  Nothing else advances a window's state, and an unpumped window is one the OS considers unresponsive.
- **Skip the frame while `is_minimized()`.**
  Size is 0x0 there, and `acquire_backbuffer`'s auto-resize would resize the chain to zero.
- **`window_system` is main-thread bound and at most one may be alive per process.** Both assert.
- **A window must not outlive its system**, and `~window_system` asserts if one does.
- **`native_window()` is invalid under a headless system**, and for a windowing system sr has no mapping for — nothing can present against those.

### Input

```cpp
#include <shaped-rendering/input.hh>   // pulled in by window.hh

for (auto const& e : wsys->events())   // -> cc::span<input_event const>, oldest first, all windows
{
    e.window;                          // -> sr::window*, null if none was focused
    e.pixel_density;                   // -> float, what the event's positions were converted at; divide by THIS for logical units
                                       //    (window->pixel_density() may have changed mid-poll on a display move); 1 if no window
    e.time_secs;                       // -> double, when the OS reported it, on cc::current_time_steady_secs; 0 if untimed
    e.payload;                         // -> cc::variant<key_event, text_event, mouse_move/button/wheel_event, file_drop_event>

    e.payload.visit(                   // THE way to consume an event; every handler must return the same type
        [&](sr::key_event const& k)
        {
            k.scancode;    // sr::scancode — PHYSICAL position; WASD stays WASD on AZERTY
            k.character;   // char32_t — layout-mapped codepoint, 0 if unprintable; for ctrl+Z-style shortcuts
            k.modifiers;   // sr::key_modifiers bit set; has_all(k.modifiers, ctrl | shift)
            k.is_down;  k.is_repeat;
        },
        [&](sr::mouse_move_event const& m)
        {
            m.delta;  m.cursor_pos;               // tg::vec2f / pos2f, PIXELS; cursor_pos is window-relative
            m.logical_delta();                    // delta / m.pixel_density — what drives a camera, the same on every display
            m.is_held(sr::mouse_button::right);   // buttons held during the motion: END A DRAG ON IT TOO,
                                                  // a release outside an uncaptured window never arrives
        },
        [&](sr::file_drop_event const& d)
        {
            d.path;                               // cc::string — one event per dropped file
        },
        [&](sr::gamepad_button_event const& g)
        {
            g.gamepad;  g.button;  g.is_down;     // u32, sr::gamepad_button by POSITION (south = A / cross), bool
        },
        // gamepad_axis_event {gamepad, axis, value}: sticks -1..1 with up positive, triggers 0..1, NO dead zone
        // gamepad_connection_event {gamepad, name, kind, face, is_connected}: pads already plugged in report on the first poll
        [](auto const&) {});           // catch-all; SPELL ALL NINE instead and a new event kind fails to compile here

    e.is_key();       // -> bool (is_text/_mouse_move/_mouse_button/_mouse_wheel/_file_drop too) — for predicates, and loops that `continue`
    e.as_key();       // -> key_event const&, CC_ASSERTs on a different kind (as_text/_mouse_*/_file_drop too)
}

for (auto const& pad : wsys->gamepads())  // polled state, for what a held stick never sends an event for
{
    pad.left_stick;  pad.right_stick;     // tg::vec2f, up and right positive, NO dead zone
    pad.left_trigger;  pad.right_trigger; // float 0..1
    pad.is_held(sr::gamepad_button::south);
    pad.kind;                             // sr::gamepad_kind: xbox_one, playstation_5, switch_pro, ... standard, unknown
    pad.face;                             // sr::gamepad_face: abxy, axby, bayx, shapes — the legends, per pad, not per kind
    sr::label_of(pad.face, sr::gamepad_button::south);  // -> sr::gamepad_button_label: a, cross, ...; none off the face
}
// gamepads report only while a window of this app has focus; no rumble, and imgui does not navigate with them yet

win->set_relative_mouse_mode(true);   // capture: cursor hidden, x/y meaningless, dx/dy unbounded (FPS camera)
win->warp_mouse({x, y});              // move the cursor, in cursor_pos's pixels; a release leaves it where the platform kept it
win->start_text_input();              // begin text_events + IME for this window; stop_text_input() to end
```

- **`events()` is invalidated by the next `poll_events()`**, text included — copy anything you keep.
- **Physical vs character**: `scancode` is position, `character` is layout.
  Movement uses `scancode`, ctrl+Z uses `character`.
  `sr::scancode` is our own position vocabulary — its numeric values mean nothing outside sr.
- **Never rebuild text from `key_event`s** — an IME commits a whole phrase, a dead key commits nothing until the
  next keystroke, and a paste arrives as one `text_event`.
- **Text input is off until `start_text_input()`**, because while it is on the OS may swallow keystrokes to compose.
- **Wheel deltas are fractional** on trackpads; the platform's inverted-scroll flag is already applied.
- **A double-click is `mouse_button_event::clicks == 2`** on the second press, timed and spaced by the OS's own setting — never by a timer of your own.
- **Positions are `tg::pos2f`, motions `tg::vec2f`** — `pos - pos` gives the `vec` between them.
  tg has no `.x`/`.y`: index with `p[0]` / `p[1]`.
- **`input_event::payload` is a `cc::variant`**, and the `try_as_*` accessors above are one-liners over its `try_as<T>()`.
  Reach for them, or for `payload.visit(...)` with one handler per alternative for an exhaustive dispatch.
- **A missed `try_as_*` builds an error, which allocates** — branch once per kind you handle, and `visit` the payload when you dispatch over all five.

### Input map — semantic actions over real inputs

```cpp
#include <shaped-rendering/input_map.hh>

auto map = sr::input_map();                                      // input_map_config: dead zones, press threshold
auto const jump = map.add_action("jump", sr::input_action_kind::button);  // also axis, vector
map.bind(jump, {.source = sr::key_binding{sr::scancode::space}});
map.bind(full, {.source = sr::key_binding{sr::scancode::enter, sr::key_modifiers::alt}});  // Alt+Enter; held only with alt, "key:alt+enter"
map.bind(jump, {.source = sr::gamepad_button_binding{sr::gamepad_button::south}});
map.bind(move, {.source = sr::key_binding{sr::scancode::w}, .direction = tg::vec2f(0, 1)});  // a key adds its direction
map.bind(move, {.source = sr::gamepad_stick_binding{sr::gamepad_stick::left}});
map.bind(look, {.source = sr::mouse_motion_binding{}});           // read through motion(), never vector()
// also mouse_button_binding, mouse_wheel_binding{wheel_direction}, gamepad_axis_binding{axis, positive}

wsys->poll_events();
map.update(*wsys);                     // once per frame, after the poll; update(events, pads, has_focus) for a test
map.is_held(jump);  map.was_pressed(jump);  map.was_released(jump);
map.value(rise);                       // -> float, summed, clamped to [-1, 1]
map.vector(move);                      // -> tg::vec2f, summed, shortened to length 1
map.motion(look);                      // -> tg::vec2f, the pointer's logical pixels this update, x right, y down
map.active_device();                   // -> sr::input_device {kind, gamepad, pad_kind, face}: the one used last
map.binding_for(jump, sr::input_device_kind::gamepad);  // -> optional<input_binding>, the first there: what a prompt shows

// rebinding: wait for the next press, and put it where the old binding was
for (auto const& e : wsys->events())
    if (auto const b = sr::binding_pressed_in(e); b.has_value())   // key/button down, a scroll, a stick or trigger past 0.5
        map.set_binding(jump, index, {.source = b.value().source, .direction = old.direction});
map.remove_binding(jump, index);
sr::source_name_of(binding);          // "key:space", "pad:south", "axis:left_y-", "stick:left", "wheel:up", "mouse:left", "motion"
sr::parse_binding_source("key:space"); // -> optional<input_binding>, back again
map.write_bindings(json_writer);      // into an open JSON object: an array per action, by name
map.load_bindings(json_ref);          // replaces the actions it names; unknown actions and inputs are skipped and logged
```

- **Every device counts at once**; `active_device` only says which one was used last, which is what prompts follow.
  A pad plugged in is not used: it becomes active on a button or a stick pushed past the press threshold, and the mouse only on a real move.
- **A tap within one update is a press and a release**, and never held; each scroll of the wheel is one too.
- **Without the focus nothing is held**, since the releases of keys let go elsewhere never arrive.
- **The text names are a file format**: they are the enumerators' names, so renaming a scancode or a button breaks saved bindings.

### Dear ImGui

Full doc: [docs/imgui.md](docs/imgui.md). Vendored docking-branch bundle (Dear ImGui + ImPlot + ImGuizmo); headers include as `<imgui/imgui.h>`, `<imgui/implot.h>`, `<imgui/imguizmo.h>`.

```cpp
slib::add_available_compilers(lib);          // every edge this build has, SGL's among them
sr::add_shader_packages(lib);                // once at startup, or routines acquire nothing

auto imgui = sr::imgui_context::create();    // owns ImGuiContext; docking on, viewports off, Solidean theme on; move-only
auto imgui = sr::imgui_context::create({.enable_viewports = true});  // opt in — changes coordinates, see below
auto imgui = sr::imgui_context::create({.apply_default_style = false});  // keep stock imgui dark instead
auto imgui = sr::imgui_context::create({.ini_file = "app.ini"});  // let imgui persist the layout itself; empty (default) = no file at all

wsys->poll_events();
imgui.process_events(*wsys);                 // feed input; MUST precede begin_frame (NewFrame commits it)
imgui.begin_frame(*win, dt);                 // logical size + pixel_density as framebuffer scale, + imgui's text-input intent
// or, without a window:
imgui.begin_frame({.display_size = tg::vec2i(w, h), .delta_time = dt, .framebuffer_scale = {1, 1}});
ImGui::ShowDemoWindow();                     // any imgui calls
imgui.end_frame();                           // = ImGui::Render()

imgui.wants_keyboard();  imgui.wants_mouse();  // -> bool — check before acting on the same input yourself
imgui.process_event(e);                      // one event, when the caller filters the stream itself

// layout persistence, with no ini_file: sr writes nothing, the caller stores the text wherever it likes
imgui.load_settings(ini);                    // BEFORE the first frame
imgui.take_dirty_settings();                 // -> cc::optional<cc::string> — set only when imgui flagged a change (~every 5 s)
imgui.settings();                            // -> cc::string — the current layout, for the save at shutdown

sr::apply_solidean_default_style();          // re-apply the Solidean theme to the current context (create() already did, unless opted out)
sr::apply_solidean_default_style(style);     // or into any ImGuiStyle you own

// batteries-included: imgui owns the window — renders main + every viewport and presents, in one call
sr::render_imgui(imgui, *ctx, *sc, tg::vec4f(0.09f, 0.09f, 0.11f, 1.0f));  // clear_color default = opaque black

// or the compositing path — draw imgui into your own pass (over a 3D scene), then drive viewports yourself:
auto const frame = sr::imgui_routine::prepare(*cmd, ImGui::GetDrawData());  // BEFORE the scope: textures + geometry are copies
{
    auto pass = cmd->raster.render_to({.color_targets = {backbuffer.preserved()}});
    sr::imgui_routine::execute(pass, frame);  // only draws; format + size read from the scope's target
}
// multi-viewport only, AFTER the main draw is recorded, BEFORE its present — both required once enabled:
imgui.update_viewports();                             // open / move / close the OS windows
sr::imgui_routine::render_viewports(*ctx);            // draw + present each; own swapchain, NOT in a scope
ctx->submit_command_list_and_present(*sc, cc::move(cmd));
```

Gotchas:

- **The scope's color format must not be sRGB** — imgui's colors are already sRGB-encoded, so it asserts rather than double-encoding.
  Bind a non-srgb view of the same resource.
- **One call, inside the scope.** Textures, geometry upload and draws all happen in `execute()`.
  `render_viewports` is the opposite — it opens its own scopes and submits, so never call it inside one.
- **Viewports change what a coordinate means.** Mouse positions and `ImGui::SetNextWindowPos` become
  desktop-space, not main-window-relative; offset by `ImGui::GetMainViewport()->Pos`.
  An `input_event` must
  name its `window` for `process_event` to translate it.
- **Viewports make `update_viewports()` mandatory every frame.**
  Skip it and imgui stops hit-testing the mouse entirely — nothing hovers.
  `begin_frame` asserts rather than letting that go quiet.
- **Present the viewports before the main window, not after.** A window that has moved keeps showing the
  content drawn for its old position until its next frame composites; a vsync-blocking main present in
  between makes that a full frame, and a dragged window's contents visibly lag it.
- **One thread.** The state is mutex-guarded, so two threads cannot corrupt it — but the routine is a
  per-context singleton holding *this frame's* geometry, so record imgui from one thread.
- **Cursors and clipboard are wired**: imgui sets the pointer shape through `window_system::set_cursor`, but only while `wants_mouse()`.
  An app drawing its own cursor over the 3D view is left alone.
  Copy and paste reach the system clipboard.

### Capture

How a tool asks a program that renders to produce an image instead of a window.
Environment rather than API, because the program being driven is one `dev.py` did not write — the same reason `sr::background_request_env_var` exists.
It lives here rather than in sv because two unrelated programs answer it.
`sv::interactive` does it for a caller who wrote no capture code at all.
An app owning its own window, swapchain and loop does it itself — `examples/vdoc/cube-editor/cube_app.cc` is the worked example.
The authoring workflow is [docs/guides/examples.md](../../../docs/guides/examples.md).

```cpp
#include <shaped-rendering/capture.hh>

sr::capture_request_env_var        // "SC_CAPTURE" — on means HEADLESS: render, do not present, do not open a window
sr::capture_name_env_var           // "SC_CAPTURE_NAME"       — which named capture; unset is the program's default view
sr::capture_output_env_var         // "SC_CAPTURE_OUT"        — where the image goes; the extension picks jpg or png
sr::capture_size_env_var           // "SC_CAPTURE_SIZE"       — "<width>x<height>"
sr::capture_accumulate_env_var     // "SC_CAPTURE_ACCUMULATE" — what to accumulate, in the program's unit (sv: samples per pixel; a raster app: frames)
sr::capture_timeout_env_var        // "SC_CAPTURE_TIMEOUT"    — seconds before it gives up; per frame for a sequence
sr::capture_budget_env_var         // "SC_CAPTURE_BUDGET"     — seconds the whole run may take, replacing accumulate; each frame gets what is left over the frames to come
sr::capture_frames_env_var         // "SC_CAPTURE_FRAMES"     — a sequence of this many frames; unset or 0 is a still
sr::capture_fps_env_var            // "SC_CAPTURE_FPS"        — the sequence clock's rate, default 30
sr::capture_time_env_var           // "SC_CAPTURE_TIME"       — the program clock at the first frame or the still, default 0
sr::capture_stride_env_var         // "SC_CAPTURE_STRIDE"     — write every n-th frame only; all are still rendered

auto const req = sr::capture_request::from_environment();  // -> capture_request; every var, defaults for the unset
req.active                         // -> bool; everything below is meaningless when false
req.name / req.output_path         // -> cc::string; a sequence's output_path is a pattern
req.size                           // -> tg::vec2i, default 1920x1080
req.accumulate                     // -> u32, default 60, in the program's own unit; per frame for a sequence
req.iterations                     // -> u32, default 0; above 0, frames rendered into each image in place of accumulate
req.timeout_seconds                // -> double, default 60, spent against req.clock_seconds
req.clock_seconds                  // -> double (*)(), default cc::current_time_steady_secs; a test swaps in a clock it advances
req.frames / req.fps / req.start_seconds / req.stride   // the sequence; frames 0 is a still
req.is_sequence()                  // -> bool, frames > 0
req.seconds_at(i)                  // -> double, start_seconds + i / fps: what the program's clock shows on frame i

sr::capture_frame_path("f_%05d.png", 7)        // -> "f_00007.png"; %d or %0Nd as ffmpeg reads it, else _%05d before the extension
sr::write_capture_image_async(ctx, tex, path)  // -> cc::shared_async<cc::result<cc::unit>>; awaited readback, bgra8 -> RGB, format from the extension
auto const rb = sr::submit_capture_readback(ctx, tex);         // -> sg::bytes_future; recorded and submitted now, before tex is rendered again
sr::encode_capture_image_async(rb, size, path, {.png_compression_level = 1})  // -> the same async; waits and encodes on the compute pool
```

- **A capture's clock is the request's, never the wall's**: a still shows `start_seconds`, frame `i` of a sequence `seconds_at(i)`.
  The program holds that instant while the frame finishes by its own `accumulate` rule, and moves on only once it is written.
  `sv::frame::seconds` is that clock in sv, so a body animating off it captures a video with no capture code.
- **A sequence writes every frame, settled or not**, since one with a hole cannot be encoded; a frame that ran out of time is warned about instead.
- **A loop rendering on while its images encode splits the write**: `submit_capture_readback` between frames, `encode_capture_image_async` in flight.
  `write_capture_image_async` records its readback only once awaited, so a frame rendered before that would land in the image.

- **`active` with an empty `output_path` is a caller error**, not a silent no-op — a tool that forgot the path would otherwise get a run that looked like it worked.
- **A name the program does not offer must be an ERROR**, never a quiet fall back to the default view.
  Nothing discovers these names, so a renamed capture would go on producing an image under the old name's filename and nobody would look.
- **`write_capture_image_async` takes its extent from the texture**, which is why it takes no size.
  A caller that disagreed by less than the texture's height walked the readback at the wrong stride and got a sheared image.
  The texture must be `bgra8_unorm` with `copy_src` usage, and it asserts the format.
- **It flushes the write stream itself**, because `cc::file_write_stream_adapter`'s destructor does not drain.
  A JPEG truncated on a 4096-byte boundary still DECODES, flat-filling the tail from the last DC value.
  So a missing flush reads as a rendering artifact rather than as a broken file.

## Routines

How a concrete routine is shaped and written.

### One routine per pipeline

A raster pipeline bakes its target format in, so a routine that draws into "whatever it is handed" is a schema, not one unit of work.
Parametrize it; the registry holds one instance per value.

```cpp
class sr::blit_routine : public sg::render_routine<blit_routine, sg::pixel_format>   // the format IS the parameter
{
    cc::shared_async<cc::unit> init(sg::routine_init_scope scope) override
    {
        // one pipeline, for params() — built here, where the waiting is allowed to be
        _pipeline = scope.context().cached.acquire_raster_pipeline(
            {.layout = ..., .color_targets = {{.format = params()}}});
        co_await cc::async_settled(_pipeline);   // so `ready` means ready
    }
    sg::async_raster_pipeline _pipeline;
};

// at the draw, which is inside the caller's open scope and may not wait:
auto const self = try_acquire(cmd, scope.color_formats()[0]);
if (!self.is_ready())
    return sg::routine_outcome::declined;
```

- **Nothing unused is built.** A caller that only mips 2D textures never reaches the 1D / 3D / array shaders, because it never acquires those instances.
  That is the laziness the old per-key cache provided, now a property of which instances exist.
- **Do not over-approximate.** Declaring every possible value up front loads pipelines nobody needs; `prewarm(ctx, value)` is for a caller that genuinely knows what is coming.
- **A key that cannot be a parameter keeps a map.** `sv::pathtrace_routine`'s permutations are scene data: unbounded, and discovered on the frame path.
  So it holds its own map and declines until the one a trace needs is built.
- This replaced `sr::keyed_pipeline_cache`, whose acquire blocked because the build happened on the draw path.

### Writing a concrete routine

```cpp
#include <shaped-graphics/routine/render_routine.hh>
class my_routine : public sg::render_routine<my_routine>   // CRTP base; override the phases you need
{
public:
    static void execute(sg::command_list& cmd, /* args */)  // try_acquire_exclusive(cmd), branch once, record
    {
        auto self = try_acquire_exclusive(cmd);
        if (!self.is_ready())
            return;                                 // pending or failed — the tick brings it up, not this
        /* self->... is mutable, under the routine's lock */
    }
protected:
    cc::shared_async<cc::unit> init(sg::routine_init_scope scope) override
    { /* await shaders (slib) + pipelines; NOT under the lock — readiness publishes what this writes */ }
private:
    sg::binding_group_layout_handle _group_layout;   // plain members — the guard covers them during execute
};
// call site: my_routine::execute(cmd, args);   // reached by type — no handle, no registration
// try_acquire(cmd) is the other entry point: -> a read-only scope, no lock, for a routine that only reads.
// ctx.routines.tick() is what initializes; neither entry point does.
```

See the [shaped-graphics cheat sheet](../shaped-graphics/cheat-sheet.md) for the full framework surface
(`acquire` / `acquire_exclusive` / `prewarm` / `evict`, the three init phases, `ctx.routines.clear()`).

## Drawing

Putting images, shapes and text on a target.

### Blit routine

Sample a source texture across an open raster scope's target with a fullscreen triangle — the "draw this
texture onto that target" primitive, built on the pipeline cache (one pipeline per target format) + a
linear-clamp sampler.

```cpp
#include <shaped-rendering/blit_routine.hh>

// Inside an already-open raster scope (the caller opens the pass on the target):
auto const r = sr::blit_routine::execute(scope, src);  // -> sg::routine_outcome (nodiscard); src = sg::texture_2d const&
                            //   the target format comes from the scope and PICKS THE INSTANCE — one routine per format
                            //   FALLIBLE: declines while its pipeline is still building, so a caller that cannot show a
                            //   half-drawn frame has to look at the outcome rather than assume the draw happened
sr::blit_routine::prewarm(ctx);          // warm the compile/pipeline ahead of the first frame
```

- **No-op if the shaders did not compile** — the same graceful path a broken shader edit takes.
- **`execute` is fallible, never throwing**: it runs inside the caller's scope, so an exception would leave
  their command list unsubmitted.
- Its shaders are `blit.sgl`, in sr's packages — nothing separate to register.

### Slug — shapes and text from their outlines ([docs/slug.md](docs/slug.md))

```cpp
#include <shaped-rendering/slug_shape.hh>     // + slug_atlas.hh, slug_routine.hh, slug_font.hh

auto o = sr::slug_outline();                   // closed contours of quadratics, in the shape's own units
o.move_to(p); o.line_to(p); o.quad_to(c, p); o.cubic_to(c0, c1, p, tolerance); o.close();
o.fill_rule = sr::slug_fill_rule::even_odd;    // nonzero by default
sr::slug_outline::rectangle(box);  sr::slug_outline_of(face, glyph);   // -> result: a TrueType glyph, composites resolved
auto p = sr::slug_path();                       // contours that may stay OPEN; chainable move_to/line_to/quad_to/cubic_to
p.move_to(a).line_to(b).arc_to(center, tg::angle_f::make_from_degree(90), tolerance).close();
sr::slug_path::circle(c, r);  rounded_rectangle(box, r);  ellipse(c, radii);  polygon(pts);  polyline(pts);   // 1/4096 of size
p.to_outline(sr::slug_fill_rule::nonzero);      // -> slug_outline: a FILL closes every contour with a line
sr::stroke_outline(p, {.width = 2, .join = sr::stroke_join::round, .cap = sr::stroke_cap::round, .dashes = {6, 4}}, tolerance);
// -> slug_outline of overlapping pieces wound one way: fill it NONZERO; width in path units, so it scales with the shape
o.is_closed();                                 // every contour back at its start; compile_slug_shape ASSERTS it
auto const shape = sr::compile_slug_shape(o);  // device-free curve + band tables, rounded to half floats before banding

auto atlas = sr::slug_atlas();                 // CALLER-OWNED, move-only, append-only; no device until prepare
auto const ref = atlas.add(shape).value();     // slug_shape_ref; ref.is_drawable is false for an empty shape
ref.glyph();                                   // tg::vec4i: the `glyph` argument module `slug`'s coverage takes
// stored space = (outline - ref.stored_origin) * ref.em_scale, centred on the shape; em_bounds and module `slug`'s em are in it
atlas.prepare(cmd);                            // creates / grows / uploads — BEFORE the rendering scope

auto const inst = sr::make_slug_instance(ref, origin, x_axis, y_axis, srgb_rgba);   // 68 bytes; axes per OUTLINE unit; ref must be drawable
auto const prepared = sr::slug_routine::prepare(cmd, atlas, instances);           // atlas.prepare + instance upload
(void)sr::slug_routine::execute(scope, atlas, prepared, {.object_to_clip = m, .depth_bias = 0, .weight_boost = false});
(void)sr::slug_routine::execute(scope, atlas, retained_buffer, first, count, view);  // instances the caller keeps
auto const first = atlas.add_records(records).value();                             // instances kept IN the atlas, for jobs
auto const job = sr::slug_routine::prepare_job(cmd, atlas, frames, quads);         // slug_frame {at, x_axis, y_axis, tint}; slug_quad {record, frame}
// a frame may probe: {.visibility = sr::slug_visibility::if_visible / if_hidden, .probe = uv, .probe_depth = 1 - near / d}
(void)sr::slug_routine::execute(scope, atlas, job, {.object_to_clip = m, .probe_depth = r32_float_depth});   // none: all visible
(void)sr::slug_routine::execute(scope, atlas, job, view);                          // every quad, one draw: record placed by its frame
// execute ASSERTS the atlas has no pending upload: a glyph added after prepare would otherwise draw nothing
sr::slug_routine::prewarm(ctx, {.color = f, .depth = sg::pixel_format::undefined});  // one pipeline per format pair

auto font = sr::slug_font::load_system_ui_font().value();   // or slug_font::load(path); owns its own atlas
font.append_text(out, "text", origin, size, color, right = {1, 0}, up = {0, 1});      // kerned; "\n" starts a line along -up
#include <shaped-rendering/text_layout.hh>
auto const l = sr::layout_text(face, "two\nlines", {.size = 14, .line_height = 1.2f, .max_width = 0, .align = sr::text_align::left});
l.glyphs; l.box; l.scale;                     // laid_out_glyph {glyph, origin}: baseline origins, y DOWN from the box top; glyph outlines are y UP
font.text_width("text", size);  font.atlas();  font.glyph(g);

#include <shaped-rendering/slug_traced.hh>     // shapes as ray-traced geometry
auto const records = sr::upload_slug_records(cmd, atlas, instances);   // buffer<sgl_modules::slug::shape_instance>; prepares atlas
auto const blas = sr::build_slug_blas(cmd, instances.subspan({.offset = first, .size = count}));   // two NON-OPAQUE triangles per instance
sg::tlas_instance{.blas = blas, .instance_id = scene_id, .cull_mode = sg::instance_cull_mode::none};   // the SCENE maps scene_id -> first
```

- **Output is linear and premultiplied**, blended premultiplied; an instance's color is 8-bit sRGB, straight alpha.
- **A scope with depth tests and never writes it**; `depth_bias` keeps a shape on a surface in front of it.
- **The routine's pipelines name slug_quads.sgl's target set**: open the scope with a plain `rendering_info`, not another shader's generated target.
- **Any pixel shader can cover a shape**: `use slug`, list `{slug.tables}` and call `slug.coverage(em, banding, glyph, weight_boost)`.
  It takes its footprint from `ddx` / `ddy`, so call it in uniform control flow; the other overload takes `em_per_pixel`.
  The host binds `sgl_modules::slug::tables` (`<sgl_modules/slug.hh>`) from the atlas; another package lists `SR_SGL_MODULE_DIR` in its `MODULE_DIRS`.
- **A trace meets shapes through one any-hit**, `slug.decide(c, first)`: list `{slug.tables, slug.shapes}`, and `first` is the run's first record.
  Inline, the scene's decision branches to it: `world.trace(r, c => scene_any_hit(c))`, a lambda since a module function cannot be handed over by name yet.
  In a pipeline, an `@any_hit` per payload type wraps it and the run's hit group routes slug quads there; the ray set is the pipeline's, so slug ships no wrapper.
  It is a point test with a hard edge, so the rays a pixel casts antialias it.
  `slug.shape_of(first, primitive_index)` is a hit's or a candidate's record.
- **A traced decal** passes `slug.coverage` its footprint: the em span to where neighbouring rays meet the surface's plane (`graphics/slug-traced`).
- `impl::slug_reference_coverage(atlas, instance, em, em_per_pixel, weight_boost)` is the pixel shader on the CPU, for tests.
  `impl::slug_reference_contains(atlas, instance, em)` is `slug.contains`, the point test.

## Image Processing

Mipmaps, compression, display and reconstruction.

### Box-filter mipmap routine

Fills a texture's mip chain by averaging each level into the next — one compute dispatch per generated level.

```cpp
#include <shaped-rendering/box_filter_mipmap_routine.hh>
sr::box_filter_mipmap_routine::execute(cmd, texture, first_level = 1);  // generates first_level..end from the level below each
sr::box_filter_mipmap_routine::level_count(texture, first_level = 1);   // -> int — dispatches it WOULD record; ask before committing, for a work budget
sr::box_filter_mipmap_routine::prewarm(ctx, {.shape = sr::mipmap_variant::tex_2d, .format = f});   // warm one shape and format's compile
// keyed by sr::mipmap_key { shape, format }: box_filter_mipmap.sgl writes `as texel[target_format]`, so EACH FORMAT is a compile
//   a float, unorm or snorm format SGL names as an image format; one of fewer channels keeps the average's leading ones
// EVERY mippable shape: texture_1d/_2d/_3d, arrays, cube, cube array. Templated on the texture, so a multisampled one fails to COMPILE
//   one entry point per view dimension; a cube rides the 2D-array one, since its image is already a 2D array
//   arrays average WITHIN a slice, never across — so cube faces never bleed. 3D is the one shape halving in z, so it is an 8-tap average
// texture needs texture | image usage, and the levels ALLOCATED already — this fills a chain, never reshapes one
// source is bound as a single-mip view of level N, target as the UAV of N+1, so no level is read and written by one dispatch
// declines when that key's shader did not compile (a broken 3D shader leaves 2D working); a no-op when there is no level to generate
// NOT for a format `sg::supports_typed_uav` refuses — an sRGB one above all; that is the raster routine below
```

### Raster box-filter mipmap routine

The same box filter through the raster pipeline — one rendering scope per generated level instead of one dispatch.

```cpp
#include <shaped-rendering/raster_box_filter_mipmap_routine.hh>
sr::raster_box_filter_mipmap_routine::execute(cmd, texture_2d, first_level = 1);  // generates first_level..end from the level below each
sr::raster_box_filter_mipmap_routine::execute(cmd, texture_2d_array, first_level = 1);  // the same per slice: a pass per slice and level
sr::raster_box_filter_mipmap_routine::level_count(texture_2d, first_level = 1);   // -> int — passes it WOULD record, for a work budget
// FOR the formats the compute routine cannot touch: a typed UAV over an sRGB format is refused, and D3D12 refuses it by REMOVING THE DEVICE
//   `sg::supports_typed_uav(format)` is the predicate that picks between the two, and the caller commits at creation time:
//   this one needs texture | render_target usage, the compute one texture | image
// an sRGB render target converts on the sample and on the write, so this averages LINEAR values — a different number, and the right one
// 2D non-array only (a render-target view is 2D-shaped); every other shape stays on the compute routine
// source is bound as a single-mip view of level N, target as the render-target view of N+1, one scope per level
```

Named for its filter deliberately.
A box filter is the cheap separable default for "we uploaded the base level and want the rest".
It is wrong in places: it ignores gamma, so averaging sRGB content darkens it, and it aliases where a Kaiser or Mitchell filter would not.
Those belong in routines of their own rather than behind a flag here.

### Block compression

BC1, BC3, BC4, BC5 and BC7 encoded on the GPU, a mip level per call; the target's format picks the encoder.

```cpp
#include <shaped-rendering/compression/bc_compress_routine.hh>
sr::bc_compress_routine::execute(cmd, source, target, level);    // encodes `level` of source into the same level of target
sr::bc_compress_routine::execute(cmd, source, target, level, {.bc1_alpha = sr::bc1_alpha::cut_out}); // BC1 is opaque unless asked
sr::bc_compress_routine::execute(cmd, normals, bc5, level, {.bc5_range = sr::bc_source_range::minus_one_to_one});
// a -1..1 source: into bc5_rg_unorm as n * 0.5 + 0.5 (the sampler's caller undoes it), into bc5_rg_snorm as is; bc4_range likewise
sr::bc_compress_routine::target_for(source_format, family);      // the family (bc1/bc3/bc7) in sRGB where the source is sRGB
sr::bc_compress_routine::can_compress(ctx, source_format, target); // bool — BC on the device, a supported target, sRGB-ness agreed
sr::bc_compress_routine::prewarm(ctx, family);                   // keyed by the family's _unorm format: one pipeline each
// bc1 RGB, opaque by default or 1-bit alpha with cut_out | bc3 RGBA, smooth alpha | bc4 red | bc5 red, green | bc7 RGBA, the best
// bc4 and bc5 come unsigned or signed (_snorm); no integer or depth source compresses, and can_compress says so
// measured by the hardware decoder: bc7 ~40 dB, bc1 ~36, bc4 and bc5 ~49 on a smooth gradient
// a level goes through a TRANSIENT buffer of blocks and cmd.copy.buffer_to_texture: 16 MiB for a 4096^2 BC7 top level
// an sRGB source is encoded as the bytes it stores; BC4 and BC5 have no sRGB form, so their source must be linear
```

### Display transform

Linear radiance to display values: an exposure, then a curve, then the sRGB encode — SGL module `display` (`shaders/modules/display.sgl`), `use display` from any pixel shader.

```cpp
sr::display_transform{.exposure = 0.0f, .curve = sr::display_curve::neutral} // exposure in stops; exposure_scale() -> 2^exposure, what the module takes
sr::display_curve // none (radiance as is, unclamped, unencoded) | srgb (clamp + exact encode) | neutral (identity to 0.6, then the peak rolls off, hue kept; then encode)
// 18% gray reads 118 of 255 under srgb and neutral alike; the module's `transform_premultiplied` keeps alpha
// .automatic = true: the exposure is metered from the image and `exposure` is its compensation; whoever draws the image meters it
sr::exposure_for_average(average_luminance)   // -> f32 stops that show that mean as middle gray, 0.18
sr::exposure_meter_routine::execute(cmd, image) // -> optional<buffer<vec2f>>: 256 partial sums of log2 luminance over a 64x64 grid of cells, each a linear mean, so noise meters as its mean; none while compiling
sr::exposure_meter_routine::average_luminance(partials) // -> optional<f32>, 2^(mean log2); read the partials back with cmd.download.data_from_buffer

// FLIP, the perceptual difference of two displayed images, as NVIDIA's reference computes it (flip_routine.hh):
sr::flip_routine::execute(cmd, {.reference, .test, .encoded = true, .pixels_per_degree = 67.02f})  // -> optional<flip_result>{error r32f, row_sums}
sr::flip_routine::mean(row_sums_read_back, width * height)  // -> f64, the mean error; 0 alike, 1 most different
//   LDR alone: images as displayed, sRGB-encoded texels unless .encoded = false; flip_reference.py makes the test's expected values

// opacity micromaps baked from a texture — needs sg::feature::opacity_micromap (micromap_bake_routine.hh):
sr::micromap_bake_routine::execute(cmd, {.uvs, .indices, .opacity, .channel = 3, .cutoff = 0.5f})  // -> optional<micromap_bake>; none while compiling
cmd.raytracing.build_micromap(bake.triangles)    // then blas_triangles{.micromap = it, .micromap_indices = bake.indices}
sr::micromap_bake_routine::execute_to_host(cmd, input)  // -> optional<micromap_host_bake>{descriptors, states}: for an offline baker,
                                                    //    no micromap feature needed; ctx.download.bytes_from_buffer(states) reads it
//   4-state, one map a triangle, ~1 micro-triangle a texel (max_level caps it); opaque/transparent only where every
//   texel a bilinear lookup blends agrees with the cutoff, so a 4-state trace decides exactly as its any-hit would
//   .address_u/.address_v and .filter as the trace's sampler has them (default repeat, linear); .scale/.bias map the channel first
sr::micromap_bake_routine::level_for(a, b, c, width, height, max_level)  // -> int, the level a triangle of those UVs gets
```

### Reconstruction

One front that denoises, then upscales; the design is [docs/reconstruction.md](docs/reconstruction.md).

```cpp
#include <shaped-rendering/reconstruct.hh>                 // the front, the vocabulary, the history
#include <shaped-rendering/atrous_denoise_routine.hh>      // the native spatial member
#include <shaped-rendering/fsr_upscale_routine.hh>         // FSR 3.1's upscaler, callable directly
#include <shaped-rendering/metalfx_upscale_routine.hh>     // MetalFX's temporal upscaler, callable directly; metal only
#include <shaped-rendering/metalfx_rr_routine.hh>          // MetalFX's denoised scaler, callable directly; metal only

auto const settings = sr::reconstruct_settings{
    .denoiser = sr::denoise_method::automatic,             // flat knobs, each says who reads it; `none` = upscale only
    .upscaler = sr::upscale_method::automatic,             // metalfx, else fsr, where supported; none while the scale is native
    .scale = sr::render_scale_preset::performance,         // named ratios only: 1, 1.5, 1.7, 2
    .fresh_samples = true,                                 // true only when feeding this frame's own samples + motion
    .pre_exposure = exposure_scale,                        // what the color is ALREADY multiplied by, each frame; default 1; metalfx_rr only
    .upscale_sharpness = 0.3f,                             // [0, 1], 0 = off; fsr's RCAS on the upscaled image
    .frame_time_ms = dt_ms};                               // time since the previous call; fsr decays its history by it
auto const traced = sr::reconstruct_input_extent(ctx, settings, out_extent, guides);  // -> tg::vec2i to trace; ALWAYS ask
auto const jitter = sr::reconstruct_jitter(ctx, settings, out_extent, frame, guides); // -> one offset for EVERY sample; (0,0) when nothing upscales

sr::reconstruct_routine::prepare(ctx, settings_list, out_extent, guides);  // -> shared_async<unit>; what those settings' calls would make on the frame, made ahead (dlss_rr's features)
auto history = sr::reconstruct_history();                  // caller-owned, MOVE-ONLY, one per image stream
auto const out = sr::reconstruct_routine::execute(cmd,     // -> sr::reconstruct_outcome
    {.color = noisy,                                       // linear HDR, TRACED extent; its alpha rides through unless upscaled
     .guides = {.albedo = a, .normal = n, .depth = d, .motion = m, .jitter = jitter, .view_to_clip = proj},
     .output = image,                                      // OUTPUT extent, image usage, never the same texture as color
     .sample_count = samples_per_pixel},                   // the mean's fewest samples a pixel; spatial members back off as it grows; 0 means 1
                                                            //   .sample_counts = a float texture of the count per pixel, which wins where set
                                                            //   .moment_in_alpha = true: color.a holds the mean of each sample's luminance squared; à-trous measures its variance from it
    history, settings);
out.status                                                 // denoised | pending | unsupported | failed — output untouched unless denoised
out.denoiser / out.upscaler / out.restarted                // what ran; whether it started from no history
history.reset()                                            // a camera cut: the denoiser's and the upscaler's history restart
history.restarts() -> u32                                  // calls that started cold: the first, each reset, each new member or extent

sr::query_reconstruct_support(ctx)                         // -> sr::reconstruct_support {atrous, svgf, oidn, dlss_rr, fsr_rr, nrd, metalfx_rr, fsr, metalfx}
sr::resolve_denoise_method(ctx, settings, guides)          // -> the member `automatic` (or a named method) means here; `guides` is what the CALLER can supply
sr::resolve_upscale_method(ctx, settings, guides)          // -> the upscaler behind it; none for dlss_rr and metalfx_rr, which upscale themselves
                                                           //    every planner takes `guides`, so automatic degrades instead of denoising nothing
sr::required_guides(m) / sr::optional_guides(m)            // -> sr::reconstruct_guide_set (cc::flags<sr::reconstruct_guide>)

sr::atrous_denoise_routine::execute(cmd, inputs, history, {.iterations = 5, .luminance_sigma = 2.0f})  // the member, directly
sr::svgf_denoise_routine::execute(cmd, inputs, history, {.max_history = 32.0f})  // temporal: FRESH samples, normal+depth+motion REQUIRED
sr::dlss_rr_routine::execute(cmd, inputs, history, {.quality = sr::denoise_quality::best})  // NVIDIA Ray Reconstruction; temporal, UPSCALES; needs EVERY required guide; a new size, quality or hdr restarts the stream
sr::dlss_rr_routine::prepare(ctx, sizes)               // -> shared_async<unit>; makes the sr::dlss_feature_size features the cache lacks, on a worker; a size never made costs a call 30-90 ms
sr::dlss_rr_routine::is_available(ctx)                 // -> bool; SDK fetched (extern/dlss/fetch-dlss.py) + dx12 + RTX adapter. SR_HAS_DLSS
sr::metalfx_rr_routine::execute(cmd, inputs, history)  // MetalFX's denoised scaler; temporal, UPSCALES; dlss_rr's guides + guides.world_to_view / view_to_clip
sr::metalfx_rr_routine::prepare(ctx, scaler_desc)      // -> shared_async<unit>; makes ONE sr::metalfx_rr_scaler_desc (extents + formats) on a worker for the call that needs it next; another drops it; unprepared, a new size costs a call 30-60 ms
sr::nrd_denoise_routine::execute(cmd, inputs, history)  // NRD/REBLUR; temporal, split-signal, NO upscaling; needs hit_distance + specular + BOTH albedos (de-modulation)
sr::nrd_denoise_routine::is_available(ctx)             // -> bool; sources fetched (extern/nrd/fetch-nrd.py). No device requirement at all. SR_HAS_NRD
sr::oidn_denoise_routine::execute(cmd, inputs, history, {.network = sr::oidn_network_size::small})  // trained, spatial: albedo+normal REQUIRED; ~0.2 s/MP base, small ~1.6x faster; never `automatic`
sr::fsr_upscale_routine::execute(cmd, {.color, .depth, .motion, .jitter, .output}, upscale_history, {.sharpening = true})  // -> sr::upscale_outcome; a CLEAN image only
sr::metalfx_upscale_routine::execute(cmd, {.color, .depth, .motion, .jitter, .output}, upscale_history)  // -> sr::upscale_outcome; metal; a CLEAN image only
sr::mix_routine::execute(cmd, dst, src, w)                 // -> bool; dst = mix(dst, src, w) IN PLACE, w in [0,1]; false while compiling, and after a failed compile, which logs why
sr::mix_routine::prewarm(ctx, dst_format)                  // keyed by the destination's format: one compile each
```

- **A named member that cannot run reports `unsupported`, logs once, and writes nothing** — only `automatic` chooses.
  Composite the raw image whenever the status is not `denoised`.
- **An upscaler does not denoise.** It runs behind a denoise member, or alone on an image that has no noise.
  It needs the depth and motion guides, and one jitter per frame: trace every sample of a frame at `reconstruct_jitter`'s offset.
- **History is the caller's**, because a routine cannot know which stream a call belongs to.
  One per view or layer, dropped with it.
- **The front's readiness gates nothing.** Acquiring it registers it, and its init prewarms every supported member.
  `sr::reconstruct_routine::prewarm(ctx, output_format)` at startup starts their compiles before the first call.
- **The native members are keyed by the output's format**, which their last pass writes: any float or normalized format the device writes as an image.
  A new output format is a compile of its own, so its first call reports `pending`.
- **`fresh_samples` lives in the settings, not beside the call**, so planning a frame and running it read one answer.
  False (the default) is a converging mean and picks among the spatial members; true is this frame's own samples plus motion vectors.
- **A denoised image keeps `color`'s alpha.** Every denoise member writes rgb and copies the alpha; an upscaled image's alpha is the upscaler's.
- **A temporal history is big**: svgf holds eight full-screen images, ~221 MiB per 1080p stream, and FSR about 80 MiB for 720p in, 1080p out.
  Drop the history of a view nobody is looking at.
- **FSR builds where extern/fidelityfx was fetched** (`SR_HAS_FSR`, Windows today) and runs on dx12 and vulkan hardware; WARP crashes executing it — issue: bug-warp-fsr-shading-change-pyramid-crash.
- **MetalFX builds wherever the Metal backend does** (`SR_HAS_METALFX`) and runs on a device with its MTL4 scaler.
  An output without both `image` and `render_target` usage costs a copy: a compute pass for an `image` one in `rgba16_float` / `rgba32_float`, a blit for a `render_target` one.
  The blit serves any renderable format, sRGB included, staging the rest in `rgba16_float`.
- **`uv run dev.py example shaped-rendering/denoise-playground`** puts all of it on screen: a tiny path tracer, every
  knob live, a scale selector, and the raw image beside the reconstructed one.
