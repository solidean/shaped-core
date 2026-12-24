#include "viewer_test_env.hh"

#include <babel-serializer/image/image.hh>
#include <clean-core/common/time.hh>
#include <clean-core/platform/environment.hh>
#include <clean-core/platform/file_path.hh>
#include <clean-core/record/event_view.hh>
#include <clean-core/record/recording.hh>
#include <clean-core/record/scope.hh> // CC_RECORD_SCOPE, cc::rec::impl::t_writer
#include <clean-core/streams/file_stream.hh>
#include <clean-core/string/format.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <clean-core/thread/atomic.hh>
#include <clean-core/thread/native_thread.hh>
#include <clean-core/thread/thread.hh> // cc::this_thread_sleep_secs, the host's frame pacing
#include <clean-core/thread/thread_bound_scheduler.hh>
#include <imgui/imgui.h>
#include <nexus/async-test.hh>
#include <nexus/rec.hh>
#include <nexus/test.hh>
#include <shaped-graphics/all.hh>
#include <shaped-rendering/input.hh>
#include <shaped-viewer/all.hh>
#include <shaped-viewer/impl/capture_session.hh> // sv::impl::partial_capture_path

using namespace cc::primitive_defines;

// The headless viewer: a full frame loop with no window system, no window and no swapchain.
//
// This is what a capture run drives, so what it pins is that the authoring surface cannot tell the difference —
// same frame, same handles, same `viewport_size` — while nothing ever touches a display.
ASYNC_INVOCABLE_TEST("sv - headless viewer runs a frame loop with no window", (sg::context_handle const& ctx_h))
{
    auto& ctx = *ctx_h;

    {
        auto probe = ctx.create_command_list();
        auto const supported = probe->raytracing.is_supported();
        ctx.drop_command_list(cc::move(probe));
        if (!supported)
            SKIP("device reports no ray tracing support");
    }

    if (!sv_test::shared_env().has_compiler)
        SKIP("no SGL compiler for this backend to build the path-tracing shaders");

    auto const size = tg::vec2i(160, 120); // small: WARP traces every pixel in software
    auto v_r = sv::viewer::try_create(ctx, "sv-test/headless", {.width = size[0], .height = size[1], .headless = true});
    REQUIRE(v_r.has_value());
    auto viewer = cc::move(v_r.value());

    auto const box = sv_test::make_cornell_box();
    // Lit by its own lamp, an emissive mesh, which is the box's only light.
    auto const lit = sv_test::as_lit_meshes(box, box.light.emission[0]);

    // Built once, outside the loop, exactly as an example builds its mesh — that is what pins the buffers and hashes
    // them, so placing it every frame uploads nothing after the first.
    auto frames_drawn = 0;
    auto accumulated = u32(0);
    auto pending_at_end = isize(-1);

    // WORKAROUND, and the same one sv_test::tick_until carries: a trace declines until its material permutations have
    // compiled, and those compile on the ambient scheduler rather than on this thread.
    // So a loop guard expressed as a frame count is really a bound on compile latency, and these are expressed as a
    // deadline instead.
    // An ASYNC_TEST that co_awaits readiness is what replaces all of it.
    auto const loop_start = cc::current_time_steady_secs();

    while (viewer.is_running())
    {
        auto& f = viewer.begin_frame();
        if (f.is_open())
        {
            CHECK(f.viewport_size() == size);

            auto view = f.window().view();
            view.initial_orbit({.target = tg::pos3d(0, 0, 0), .distance = 6.0});

            auto scene = view.add_scene();
            scene.add_mesh(lit.enclosure);
            scene.add_mesh(lit.lamp);

            accumulated = view.accumulated_samples();
            pending_at_end = f.pending_resource_work();

            // A headless loop is ended by the body alone: nothing polls, so there is no close button and no quit.
            // Eight frames that TRACED, rather than eight frames: see the note above the deadline.
            ++frames_drawn;
            if (accumulated > 0 && frames_drawn >= 8)
                viewer.request_close();
            REQUIRE(cc::current_time_steady_secs() - loop_start < 60.0);
        }
        co_await viewer.end_frame_async();
    }
    co_await viewer.finish();

    CHECK(frames_drawn >= 8);
    co_await cc::async_settled(sv::background_work(ctx));

    // The accumulator is read while authoring, and a wavefront layer's samples read back from the GPU, so it trails the frames.
    // What matters is that it climbed at all: a trace that never dispatched leaves it at zero forever.
    CHECK(accumulated > 0);
    CHECK(pending_at_end == 0);
}

// A capture, end to end: the environment alone turns the loop above into one that writes an image and stops.
//
// What this really pins is that the FILE IS COMPLETE.
// The write stream is buffered and its destructor does not drain, so a missing flush ends every image on a 4096-byte
// boundary — and a JPEG truncated that way still decodes, flat-filling the tail from the last DC value.
// That looks exactly like a rendering artifact, which is a far more expensive thing to debug than a short file, so
// decoding the result back and checking its extent is the assertion that matters here.
// The capture protocol is process environment, which is why the drivers in dx12-entry.cc carry capture-environment.
ASYNC_INVOCABLE_TEST("sv - a capture writes a complete image and ends the loop", (sg::context_handle const& ctx_h))
{
    auto& ctx = *ctx_h;

    {
        auto probe = ctx.create_command_list();
        auto const supported = probe->raytracing.is_supported();
        ctx.drop_command_list(cc::move(probe));
        if (!supported)
            SKIP("device reports no ray tracing support");
    }

    if (!sv_test::shared_env().has_compiler)
        SKIP("no SGL compiler for this backend to build the path-tracing shaders");

    // The OS scratch directory, not the working directory: a test must not leave a file in whatever tree it ran from.
    auto const path = cc::temp_file_path("sv-capture-test", ".jpg");
    auto const size = tg::vec2i(96, 64);

    // Scoped, so a REQUIRE below cannot leak capture mode into every test that runs after this one.
    auto const on = cc::scoped_environment_variable(sr::capture_request_env_var, "1");
    auto const out = cc::scoped_environment_variable(sr::capture_output_env_var, path);
    auto const which = cc::scoped_environment_variable(sr::capture_name_env_var, "front");
    auto const dim = cc::scoped_environment_variable(sr::capture_size_env_var, "96x64");
    auto const acc = cc::scoped_environment_variable(sr::capture_accumulate_env_var, "4"); // WARP traces in software
    auto const lim = cc::scoped_environment_variable(sr::capture_timeout_env_var, "120");

    auto const box = sv_test::make_cornell_box();
    auto const lit = sv_test::as_lit_meshes(box, box.light.emission[0]);

    auto frames = 0;
    auto front_applied = 0;
    auto front_first_frames = 0;
    auto side_applied = 0;

    // WORKAROUND, and the same one sv_test::tick_until carries: a trace declines until its material permutations have
    // compiled, and those compile on the ambient scheduler rather than on this thread.
    // So a loop guard expressed as a frame count is really a bound on compile latency, and these are expressed as a
    // deadline instead.
    // An ASYNC_TEST that co_awaits readiness is what replaces all of it.
    auto const loop_start = cc::current_time_steady_secs();

    auto loop = sv::interactive_async(ctx, "sv-test/capture");
    while (auto* const next = co_await loop.next())
    {
        auto& f = *next;
        auto view = f.window().view();
        view.initial_orbit({.target = tg::pos3d(0, 0, 0), .distance = 6.0});

        // Both are declared every frame, and only the one named by the environment ever runs.
        f.register_capture("front",
                           [&](sv::capture_context const& c)
                           {
                               ++front_applied;
                               front_first_frames += c.first_frame ? 1 : 0;
                               CHECK(c.name == "front");
                               CHECK(c.size == size);
                           });
        f.register_capture("side", [&](sv::capture_context const&) { ++side_applied; });

        auto scene = view.add_scene();
        scene.add_mesh(lit.enclosure);
        scene.add_mesh(lit.lamp);

        ++frames;
        // The capture ends the loop itself; this only stops a hang from becoming a test timeout.
        // A deadline rather than a frame count — see the note at the top of this loop.
        REQUIRE(cc::current_time_steady_secs() - loop_start < 60.0);
    }

    co_await cc::async_settled(sv::background_work(ctx));

    // Read it back with a real decoder rather than checking that the file is non-empty: a truncated image is
    // non-empty, and that is the whole failure being guarded against.
    // The named capture ran on every frame, and reported its first exactly once — which is what a callback doing
    // one-shot setup relies on.
    CHECK(front_applied == frames);
    CHECK(front_first_frames == 1);

    // A capture nobody asked for is inert.
    // Registering one costs an example nothing on a run taking a different shot, and nothing at all on an interactive run.
    CHECK(side_applied == 0);

    // Scoped, because the adapter holds the file open and Windows will not remove one that is.
    {
        auto reread = cc::file_read_stream_adapter::open(path);
        REQUIRE(reread.has_value());
        cc::read_stream in = reread.value();

        auto const decoded = babel::image::read(in);
        REQUIRE(decoded.has_value());
        CHECK(decoded.value().width == size[0]);
        CHECK(decoded.value().height == size[1]);
    }
    cc::remove_file(path);
}

namespace
{
/// The value the last `name` stat of `r` recorded, or -1 where it recorded none.
[[nodiscard]] f64 last_stat(cc::rec::recording const& r, cc::string_view name)
{
    auto last = -1.0;
    r.for_each_event(
        [&](cc::rec::chunk_view const&, cc::rec::event_view const& e)
        {
            if (e.kind() == cc::rec::event_kind::stat_snapshot && cc::string_view(e.name()) == name)
                last = e.field_as_double("value").value_or(-1.0);
        });
    return last;
}
} // namespace

// A capture counts samples per pixel rather than frames, so what it holds is the same whatever GPU takes it.
//
// The wavefront starts no sample past the capture's target, so the floor the image is written at is the target exactly.
// Each still frame runs enough rounds for several samples a pixel, so a trace ignoring the target would overshoot it.
// A settled run is what says the slowest pixel reached it: settling asks `is_accumulation_converged` of exactly that.
ASYNC_INVOCABLE_TEST("sv - a wavefront capture settles at its samples per pixel and takes none past them",
                     (sg::context_handle const& ctx_h),
                     nx::config::recorded)
{
    auto& ctx = *ctx_h;
    auto rec = nx::test_recording();
    REQUIRE(rec.is_attached());

    {
        auto probe = ctx.create_command_list();
        auto const supported = probe->raytracing.is_supported();
        ctx.drop_command_list(cc::move(probe));
        if (!supported)
            SKIP("device reports no ray tracing support");
    }

    if (!sv_test::shared_env().has_compiler)
        SKIP("no SGL compiler for this backend to build the path-tracing shaders");
    if (!ctx.supports(sg::feature::ray_query))
        SKIP("the wavefront tracer needs inline ray queries");

    auto const path = cc::temp_file_path("sv-capture-samples", ".jpg");
    auto const partial = sv::impl::partial_capture_path(path);
    cc::remove_file(path);
    cc::remove_file(partial); // leftovers from an earlier run would make both checks below vacuous

    // Odd, and below what one still frame adds past the restart's sample, so an overshoot cannot land on it by chance.
    constexpr u32 target = 7;
    auto const request = sr::capture_request{.active = true,
                                             .output_path = path,
                                             .size = tg::vec2i(64, 48),
                                             .accumulate = target,
                                             .timeout_seconds = 120.0};

    auto const box = sv_test::make_cornell_box();
    auto const lit = sv_test::as_lit_meshes(box, box.light.emission[0]);

    auto highest = u32(0);
    auto const loop_start = cc::current_time_steady_secs();
    auto loop = sv::interactive_async(ctx, "sv-test/capture-samples", {}, request);
    while (auto* const next = co_await loop.next())
    {
        auto& f = *next;
        auto view = f.window().view();
        view.initial_orbit({.target = tg::pos3d(0, 0, 0), .distance = 6.0});

        auto scene = view.add_scene();
        scene.add_mesh(lit.enclosure);
        scene.add_mesh(lit.lamp);
        // 48 rounds a still frame, since a headless viewer has no budget: a box path ends within `max_bounces + 1` of them, so a frame adds about eight.
        scene.settings({.mode = sv::render_mode::wavefront, .rounds_per_frame = 48});

        highest = cc::max(highest, view.accumulated_samples());

        // The capture ends the loop itself; this only stops a hang from becoming a test timeout.
        REQUIRE(cc::current_time_steady_secs() - loop_start < 110.0);
    }

    co_await cc::async_settled(sv::background_work(ctx));

    CHECK(cc::file_read_stream_adapter::open(path).has_value());
    CHECK(cc::file_read_stream_adapter::open(partial).has_error());
    CHECK(highest <= target).context(cc::format("a pixel floor of {} samples under a target of {}", highest, target));
    // The floor the image was written at, read where the capture settled rather than a frame before it.
    auto const written = last_stat(rec.sync(), "sv.capture.samples_per_pixel");
    CHECK(written == f64(target))
        .context(cc::format("written at {} samples per pixel under a target of {}", written, target));

    cc::remove_file(path);
    cc::remove_file(partial);
}

// A capture asked for by a name nothing registers must fail, and must fail WITHOUT writing anything.
//
// Nothing discovers capture names any more — a `.capture.json` beside the example declares them — so this is the only
// thing standing between a renamed callback and a plausible, wrong reference image: the default view, written under
// the old name's filename, refreshed into the repository by a sweep that reported success.
// The capture protocol is process environment, which is why the drivers in dx12-entry.cc carry capture-environment.
ASYNC_INVOCABLE_TEST("sv - a capture nothing registered fails without writing", (sg::context_handle const& ctx_h))
{
    auto& ctx = *ctx_h;

    {
        auto probe = ctx.create_command_list();
        auto const supported = probe->raytracing.is_supported();
        ctx.drop_command_list(cc::move(probe));
        if (!supported)
            SKIP("device reports no ray tracing support");
    }

    if (!sv_test::shared_env().has_compiler)
        SKIP("no SGL compiler for this backend to build the path-tracing shaders");

    auto const path = cc::temp_file_path("sv-capture-missing", ".jpg");
    cc::remove_file(path); // a leftover from an earlier run would make the check below vacuous

    auto const on = cc::scoped_environment_variable(sr::capture_request_env_var, "1");
    auto const out = cc::scoped_environment_variable(sr::capture_output_env_var, path);
    auto const dim = cc::scoped_environment_variable(sr::capture_size_env_var, "64x48");
    auto const which = cc::scoped_environment_variable(sr::capture_name_env_var, "no-such-capture");
    auto const lim = cc::scoped_environment_variable(sr::capture_timeout_env_var, "120");

    // The error is the outcome under test, and it names what the frame did register.
    nx::expect_error("nothing registered the capture no-such-capture; this frame registered: front", nx::exactly(1));

    auto frames = 0;
    auto loop = sv::interactive_async(ctx, "sv-test/capture-missing");
    while (auto* const next = co_await loop.next())
    {
        auto& f = *next;
        f.window().view().add_scene();
        f.register_capture("front", [](sv::capture_context const&) {});

        ++frames;
        REQUIRE(frames < 200); // it should stop on the first frame; this only keeps a hang from becoming a timeout
    }

    // The first frame is enough to know: registration happens while a frame is authored.
    CHECK(frames == 1);

    // And nothing was written.
    // A file here would be the default view wearing the requested name.
    CHECK(cc::file_read_stream_adapter::open(path).has_error());
}

namespace
{
// The clock the timeout test below spends its capture against: frozen until the body moves it, so running out takes no time.
// Only that test reads it, and nexus never runs one test twice at once.
double g_timeout_test_now = 0.0;
} // namespace

// A capture that runs out of clock must leave NOTHING at the path it was given.
//
// dev.py reads a file at that path as the run having succeeded — the exit code alone cannot tell it otherwise — so an
// unsettled image left there is refreshed over the committed reference image and reported as captured.
// A half-converged reference picture is exactly the artifact nobody re-checks once it looks plausible, which is what
// makes this worth a test rather than a comment.
// The partial is still written, beside it, because looking at what the run managed is how a timeout gets fixed.
ASYNC_INVOCABLE_TEST("sv - a capture that times out writes beside the requested path, not to it",
                     (sg::context_handle const& ctx_h))
{
    auto& ctx = *ctx_h;

    {
        auto probe = ctx.create_command_list();
        auto const supported = probe->raytracing.is_supported();
        ctx.drop_command_list(cc::move(probe));
        if (!supported)
            SKIP("device reports no ray tracing support");
    }

    if (!sv_test::shared_env().has_compiler)
        SKIP("no SGL compiler for this backend to build the path-tracing shaders");

    auto const path = cc::temp_file_path("sv-capture-timeout", ".jpg");
    auto const partial = sv::impl::partial_capture_path(path);
    cc::remove_file(path);
    cc::remove_file(partial); // leftovers from an earlier run would make both checks below vacuous

    g_timeout_test_now = 0.0;
    auto const timeout_seconds = 60.0;
    nx::expect_warning("capture: giving up after", nx::exactly(1));

    // Below the accumulation cap, which a view at the cap would count as settled, and far beyond what the frames before
    // the clock jumps can trace, so only the clock can end this run.
    auto const request = sr::capture_request{.active = true,
                                             .output_path = path,
                                             .size = tg::vec2i(64, 48),
                                             .accumulate = sv::accumulation_sample_cap - 1,
                                             .timeout_seconds = timeout_seconds,
                                             .clock_seconds = [] { return g_timeout_test_now; }};

    auto const box = sv_test::make_cornell_box();
    auto const mesh = sv_test::as_mesh("cornell box", box.positions, box.materials);

    auto traced_before_timeout = false;

    // WORKAROUND, and the same one sv_test::tick_until carries: the clock is only run out once a frame has traced, so
    // the partial has an image in it.
    // So the loop guard is a deadline on compile latency rather than a frame count.
    auto const loop_start = cc::current_time_steady_secs();

    auto loop = sv::interactive_async(ctx, "sv-test/capture-timeout", {}, request);
    while (auto* const next = co_await loop.next())
    {
        auto& f = *next;
        auto view = f.window().view();
        view.initial_orbit({.target = tg::pos3d(0, 0, 0), .distance = 6.0});
        view.add_scene().add_mesh(mesh);

        // The whole timeout passes within this frame, so the capture gives up as it ends.
        if (view.accumulated_samples() > 0)
        {
            traced_before_timeout = true;
            g_timeout_test_now = timeout_seconds;
        }

        REQUIRE(cc::current_time_steady_secs() - loop_start < 60.0);
    }

    co_await cc::async_settled(sv::background_work(ctx));
    CHECK(traced_before_timeout);

    // Nothing at the requested path, because that absence is what dev.py reads as a failed capture.
    CHECK(cc::file_read_stream_adapter::open(path).has_error());

    // And the partial is a complete file, decodable, so it is worth opening.
    {
        auto reread = cc::file_read_stream_adapter::open(partial);
        REQUIRE(reread.has_value());
        cc::read_stream in = reread.value();

        auto const decoded = babel::image::read(in);
        REQUIRE(decoded.has_value());
        CHECK(decoded.value().width == 64);
        CHECK(decoded.value().height == 48);
    }
    cc::remove_file(partial);
}

// A frame that holds the capture is not the finished image, whatever the viewer itself sees.
//
// A view with nothing traced settles on its first frame, so the hold is the only thing that can keep this run going.
// That is the Sponza example's situation: its scene is not there until its own load lands, and an unheld capture
// converged on the empty sky instead.
ASYNC_INVOCABLE_TEST("sv - a capture waits for every frame that holds it", (sg::context_handle const& ctx_h))
{
    auto& ctx = *ctx_h;

    auto const path = cc::temp_file_path("sv-capture-hold", ".jpg");
    cc::remove_file(path); // a leftover from an earlier run would make the check below vacuous

    auto const request = sr::capture_request{.active = true,
                                             .output_path = path,
                                             .size = tg::vec2i(64, 48),
                                             .accumulate = 1,
                                             .timeout_seconds = 120.0};

    auto frames = 0;
    auto loop = sv::interactive_async(ctx, "sv-test/capture-hold", {}, request);
    while (auto* const next = co_await loop.next())
    {
        auto& f = *next;
        (void)f.window().view();

        ++frames;
        if (frames < 5)
            f.hold_capture("the test is holding it");

        REQUIRE(frames < 200); // the first unheld frame settles it; this only keeps a hang from becoming a timeout
    }

    CHECK(frames == 5);
    CHECK(cc::file_read_stream_adapter::open(path).has_value());
    cc::remove_file(path);
}

// A sequence capture shows the request's clock, not the wall's, and moves it only once a frame is written.
//
// The body animating off `frame::seconds` is the whole of what a video needs, so the clock it sees is the contract:
// the start time, then one step of 1 / fps per frame, never a wall-clock instant in between.
// A stride writes only some frames, and still renders every one, so the history a temporal denoiser sees is the same.
ASYNC_INVOCABLE_TEST("sv - a sequence capture steps the frame clock and writes every stride-th frame",
                     (sg::context_handle const& ctx_h))
{
    auto& ctx = *ctx_h;

    auto const pattern = cc::temp_file_path("sv-capture-sequence", "_%03d.jpg");
    for (auto i = 0; i < 5; ++i)
        cc::remove_file(sr::capture_frame_path(pattern, i)); // leftovers from an earlier run would make the checks vacuous

    auto const request = sr::capture_request{.active = true,
                                             .output_path = pattern,
                                             .size = tg::vec2i(32, 24),
                                             .accumulate = 1,
                                             .timeout_seconds = 120.0,
                                             .frames = 5,
                                             .fps = 4.0,
                                             .start_seconds = 1.0,
                                             .stride = 2};

    auto seen = cc::vector<double>();
    auto loop = sv::interactive_async(ctx, "sv-test/capture-sequence", {}, request);
    while (auto* const next = co_await loop.next())
    {
        auto& f = *next;
        // a view with nothing traced settles on its first frame, so each frame here is one sequence frame, unheld
        (void)f.window().view();
        seen.push_back(f.seconds());

        REQUIRE(seen.size() < 200); // the fifth frame ends the run; this only keeps a hang from becoming a timeout
    }

    REQUIRE(seen.size() == 5);
    for (auto i = 0; i < 5; ++i)
        CHECK(seen[i] == 1.0 + 0.25 * i).context(cc::format("frame {} saw {}s", i, seen[i]));

    for (auto i = 0; i < 5; ++i)
    {
        auto const path = sr::capture_frame_path(pattern, i);
        CHECK(cc::file_read_stream_adapter::open(path).has_value() == (i % 2 == 0)).context(path);
        cc::remove_file(path);
    }
}

// A light's id is hashed under the frame's id stack exactly as a view's is, so the same name under two scopes names
// two lights — and the same name twice in one layer is the aliasing that stable identity exists to prevent.
ASYNC_INVOCABLE_TEST("sv - light ids are scoped like view ids, and a duplicate in one layer asserts",
                     (sg::context_handle const& ctx_h))
{
    auto& ctx = *ctx_h;

    if (!sv_test::shared_env().has_compiler)
        SKIP("no SGL compiler for this backend to build the viewer's shaders");

    auto v_r = sv::viewer::try_create(ctx, "sv-test/light-ids", {.width = 32, .height = 32, .headless = true});
    REQUIRE(v_r.has_value());
    auto viewer = cc::move(v_r.value());

    while (viewer.is_running())
    {
        auto& f = viewer.begin_frame();
        if (f.is_open())
        {
            auto scene = f.window().view().add_scene();
            auto const unscoped = scene.add_point_light("bulb", tg::pos3f(0, 2, 0)).id();

            auto scoped = sv::light_id();
            {
                auto const scope = f.scoped_id(0);
                scoped = scene.add_point_light("bulb", tg::pos3f(1, 2, 0)).id();
            }

            CHECK(unscoped == sv::light_id::from_string("bulb"));
            CHECK(scoped != unscoped);

            // Asserted before anything is appended, so the layer keeps the two lights it already had.
            CHECK_ASSERTS(scene.add_point_light("bulb", tg::pos3f(0, 3, 0)));

            // A second layer is a second namespace: the same id there is not a duplicate.
            CHECK(f.window().view().add_scene().add_point_light("bulb", tg::pos3f(0, 2, 0)).id() == unscoped);

            viewer.request_close();
        }
        co_await viewer.end_frame_async();
    }
    co_await viewer.finish();

    co_await cc::async_settled(sv::background_work(ctx));
}

// A surface the viewer did not open: a headless chain, the one kind every backend with `headless_present` has, stands in for a canvas.
// There is no window behind it, so the loop ends by `request_close`, and the viewer's size is the chain's.
ASYNC_INVOCABLE_TEST("sv - a viewer presents into a caller's surface with no window", (sg::context_handle const& ctx_h))
{
    auto& ctx = *ctx_h;
    if (!ctx.supports(sg::feature::headless_present))
        SKIP("this device has no headless swapchain");

    auto const size = tg::vec2i(48, 32);
    auto v_r = sv::viewer::try_create(
        ctx, "sv-test/surface", {.width = 7, .height = 9, .surface = sg::swapchain_description{.headless_extent = size}});
    REQUIRE(v_r.has_value());
    auto viewer = cc::move(v_r.value());

    // A headless chain never resizes, so this asks for nothing and the size below must hold.
    viewer.set_surface_size(tg::vec2i(16, 16));

    auto frames = 0;
    while (viewer.is_running())
    {
        auto& f = viewer.begin_frame();
        if (f.is_open())
        {
            CHECK(f.viewport_size() == size);
            ++frames;
        }
        if (frames == 3)
            viewer.request_close();
        co_await viewer.end_frame_async();
    }
    co_await viewer.finish();
    CHECK(frames == 3);
}

// A page feeds its canvas's events, since a viewer on its surface has no window to poll.
ASYNC_INVOCABLE_TEST("sv - a windowless viewer answers the events fed to it in the next frame, and only there",
                     (sg::context_handle const& ctx_h))
{
    auto v_r = sv::viewer::try_create(*ctx_h, "sv-test/fed-input", {.width = 32, .height = 32, .headless = true});
    REQUIRE(v_r.has_value());
    auto viewer = cc::move(v_r.value());

    viewer.feed_input({.payload = sr::key_event{.scancode = sr::scancode::w, .is_down = true}});
    viewer.feed_input({.payload = sr::mouse_wheel_event{.delta = tg::vec2f(0, 1), .cursor_pos = tg::pos2f(4, 5)}});

    auto frames = 0;
    while (viewer.is_running())
    {
        auto& f = viewer.begin_frame();
        if (f.is_open())
        {
            ++frames;
            if (frames == 1)
            {
                REQUIRE(f.input_events().size() == 2);
                CHECK(f.input_events()[0].is_key());
                CHECK(f.input_events()[0].as_key().scancode == sr::scancode::w);
                CHECK(f.input_events()[1].is_mouse_wheel());
            }
            else
                CHECK(f.input_events().empty());
        }
        if (frames == 2)
            viewer.request_close();
        co_await viewer.end_frame_async();
    }
    co_await viewer.finish();
    CHECK(frames == 2);
}

INVOCABLE_TEST("sv - a surface needs a positive size", (sg::context_handle const& ctx_h))
{
    auto const no_size = sg::native_window{.platform = sg::window_platform::web_canvas, .handle = (void*)"#canvas"};
    auto const created
        = sv::viewer::try_create(*ctx_h, "sv-test/no-size", {.surface = sg::swapchain_description{.window = no_size}});
    REQUIRE(created.has_error());
    // A native backend refuses a canvas anyway, so the error must be the size check's rather than the swapchain's.
    CHECK(created.error().to_string().contains("positive size"));
}

// The loop a context that never blocks needs, run here on one that may, since the shape is the same on both.
// Each frame is awaited rather than waited for, and finish drains what the destructor would have, so it owes nothing.
ASYNC_INVOCABLE_TEST("sv - a frame loop awaited through end_frame_async and finish draws every frame and drains",
                     (sg::context_handle const& ctx_h))
{
    auto v_r = sv::viewer::try_create(*ctx_h, "sv-test/async-loop", {.width = 32, .height = 32, .headless = true});
    REQUIRE(v_r.has_value());
    auto viewer = cc::move(v_r.value());

    auto frames = 0;
    while (viewer.is_running())
    {
        auto& f = viewer.begin_frame();
        if (f.is_open())
            ++frames;
        if (frames == 3)
            viewer.request_close();
        co_await viewer.end_frame_async();
    }
    co_await viewer.finish();
    CHECK(frames == 3);

    // A finished viewer owes nothing: finishing it again submits nothing and waits for nothing.
    auto const epoch_before = ctx_h->current_epoch();
    co_await viewer.finish();
    CHECK(ctx_h->current_epoch() == epoch_before);
}

// A frames() loop opens no `sv.frame` scope, so tearing its viewer down must close none.
// An unmatched close pops whatever scope the caller has open on its thread, and a coroutine step around the loop then
// fails as a profiling scope crossing a co_await.
INVOCABLE_TEST("sv - a viewer closes no profiling scope it did not open", (sg::context_handle const& ctx_h))
{
    CC_RECORD_SCOPE("sv-test.enclosing");
    auto const depth = cc::rec::impl::t_writer.scope_depth;
    {
        auto v_r = sv::viewer::try_create(*ctx_h, "sv-test/scope-balance", {.width = 32, .height = 32, .headless = true});
        REQUIRE(v_r.has_value());
        auto viewer = cc::move(v_r.value());
        for (auto f : viewer.frames())
        {
            (void)f;
            viewer.request_close();
        }
    }
    CHECK(cc::rec::impl::t_writer.scope_depth == depth);
}

// A frame loop lands its streamed payloads rather than ending on a frame count.
//
// What this pins is that residency is reached at all: five payloads go in flight and the loop ends on
// `streaming_resources() == 0`.
//
// It does NOT pin the `cc::thread_pump_all()` sweep in `viewer::finish_frame` — it passes under
// `singlethreaded-clang` with that line removed.
// The reason is structural: a frame ends on `epochs_in_flight_completion(buffer_count)`, which blocks only once the
// CPU is that many epochs ahead of the GPU, and a test loop running flat out always is.
// A blocking wait sweeps the pump registry itself, so it does the copy actor's turn and the sweep is redundant here.
// The case the sweep exists for is a loop paced slowly enough that the GPU is never behind — a real display's vsync,
// or a frame limiter — and no test reaches it yet.
// issue: debt-sv-pump-sweep-untested
ASYNC_INVOCABLE_TEST("sv - a frame loop lands its streamed payloads", (sg::context_handle const& ctx_h))
{
    auto& ctx = *ctx_h;

    {
        auto probe = ctx.create_command_list();
        auto const supported = probe->raytracing.is_supported();
        ctx.drop_command_list(cc::move(probe));
        if (!supported)
            SKIP("device reports no ray tracing support");
    }

    auto v_r = sv::viewer::try_create(ctx, "sv-test/streaming", {.width = 64, .height = 48, .headless = true});
    REQUIRE(v_r.has_value());
    auto viewer = cc::move(v_r.value());

    auto const box = sv_test::make_cornell_box();
    auto const mesh = sv_test::as_mesh("cornell box", box.positions, box.materials);

    auto resident = false;
    auto frames = 0;
    while (viewer.is_running())
    {
        auto& f = viewer.begin_frame();
        if (f.is_open())
        {
            f.window().view().add_scene().add_mesh(mesh);

            // Residency is the whole question, so the loop ends on it rather than on a frame count.
            resident = f.streaming_resources() == 0 && f.pending_resource_work() == 0;
            if (resident)
                viewer.request_close();

            // Generous, because a trace declines until its material permutations have compiled — and still finite, since
            // the failure this pins is a loop that would otherwise run for the life of the process.
            ++frames;
            REQUIRE(frames < 600);
        }
        co_await viewer.end_frame_async();
    }
    co_await viewer.finish();

    CHECK(resident).context(cc::format("the payloads were still in flight after {} frames", frames));
}

// The same drain, on a loop that stops tracing while its payloads are still in flight.
//
// The mesh is placed on the first frame only, so every later frame has an empty scene and nothing to trace, and the
// transfers must still land.
// That is worth pinning on its own: a viewer whose content goes away mid-stream is a real shape, and the resource
// managers keep settling entries that no scene references any more.
//
// This does NOT pin the sweep either, for the reason on the test above — every frame submits a command list and
// advances an epoch whether or not anything traced, so the wait behaves the same.
// Throttling the stream to 0.001 and streaming 2048 triangles does not change that.
ASYNC_INVOCABLE_TEST("sv - a frame loop with nothing to trace still lands its streamed payloads",
                     (sg::context_handle const& ctx_h))
{
    auto& ctx = *ctx_h;

    auto v_r = sv::viewer::try_create(ctx, "sv-test/streaming-idle", {.width = 64, .height = 48, .headless = true});
    REQUIRE(v_r.has_value());
    auto viewer = cc::move(v_r.value());

    // Throttled hard, so the payload cannot land inside the one frame that traces it.
    // A cornell box at the default ratio settles during that frame's own epoch wait, which is what hid the failure.
    ctx.stream.set_upload_ratio(0.001f);

    // Placed on the FIRST frame only: the acquire is what hands the payloads to `ctx.stream`, and after that frame
    // the scene is empty again, so every later frame has nothing to trace while the transfers are still in flight.
    // Creating the mesh is not enough — nothing streams until a manager acquires it.
    auto const cloud = sv_test::make_triangle_cloud(2048);
    auto const mesh = sv_test::as_mesh("cloud", cloud.positions, cloud.materials);

    auto streamed_at_peak = isize(0);
    auto resident = false;
    auto frames = 0;
    while (viewer.is_running())
    {
        auto& f = viewer.begin_frame();
        if (f.is_open())
        {
            if (frames == 0)
                f.window().view().add_scene().add_mesh(mesh);

            streamed_at_peak = cc::max(streamed_at_peak, f.streaming_resources());

            resident = f.streaming_resources() == 0 && f.pending_resource_work() == 0;
            if (resident)
                viewer.request_close();

            ++frames;
            REQUIRE(frames < 600);
        }
        co_await viewer.end_frame_async();
    }
    co_await viewer.finish();

    // Without this the test would pass on a viewer that never streamed anything at all, which is the way a test of
    // "it drains" quietly stops testing anything.
    CHECK(streamed_at_peak > 0).context("nothing was ever in flight, so this test would pass with the sweep removed");
    CHECK(resident).context(cc::format("the payloads were still in flight after {} frames", frames));
}

// frame::imgui on a headless viewer: the first call brings imgui up, every frame after opens exactly one imgui frame, and the viewer takes the context down with it.
// Headless still draws the UI, sized to the offscreen target, so a capture shows what the window would.
ASYNC_INVOCABLE_TEST("sv - frame imgui opens one imgui frame per frame and ends with the viewer",
                     (sg::context_handle const& ctx_h))
{
    auto& ctx = *ctx_h;
    REQUIRE(ImGui::GetCurrentContext() == nullptr);

    {
        auto v_r = sv::viewer::try_create(ctx, "sv-test/imgui", {.width = 160, .height = 120, .headless = true});
        REQUIRE(v_r.has_value());
        auto viewer = cc::move(v_r.value());

        auto frames = 0;
        auto first_frame_count = 0;
        while (viewer.is_running())
        {
            auto& f = viewer.begin_frame();
            if (f.is_open())
            {
                REQUIRE(f.imgui());
                // a second call joins the imgui frame the first opened rather than starting another
                REQUIRE(f.imgui());
                if (frames == 0)
                    first_frame_count = ImGui::GetFrameCount();
                CHECK(ImGui::GetFrameCount() == first_frame_count + frames);
                CHECK(ImGui::GetIO().DisplaySize.x == 160.0f);

                ImGui::Begin("options");
                ImGui::Text("frame %d", frames);
                ImGui::End();

                // nothing feeds a headless viewer input, so imgui never wants any
                CHECK(!f.imgui_wants_keyboard());
                CHECK(!f.imgui_wants_mouse());

                if (++frames == 4)
                    viewer.request_close();
            }
            co_await viewer.end_frame_async();
        }
        co_await viewer.finish();
        CHECK(frames == 4);
        CHECK(ImGui::GetCurrentContext() != nullptr);
        co_await cc::async_settled(sv::background_work(ctx));
    }
    CHECK(ImGui::GetCurrentContext() == nullptr);
}

// A settled render is the capture a headless `sv::interactive` takes, handed back rather than written.
// So one body rendered both ways is one image: the capture's lossless file against the returned pixels, byte for byte.
// It renders with the wavefront and no denoiser, whose image is its samples' mean: the default hybrid denoises through
// a history of frames, and the first viewer of a process runs more of them while its shaders compile.
// Measured, 2026-11-12: under the hybrid the two differ by up to 13 of 255 in half the pixels, the same on every run.
ASYNC_INVOCABLE_TEST("sv - a settled render hands back the image a capture of the same body writes",
                     (sg::context_handle const& ctx_h))
{
    auto& ctx = *ctx_h;

    {
        auto probe = ctx.create_command_list();
        auto const supported = probe->raytracing.is_supported();
        ctx.drop_command_list(cc::move(probe));
        if (!supported)
            SKIP("device reports no ray tracing support");
    }

    if (!sv_test::shared_env().has_compiler)
        SKIP("no SGL compiler for this backend to build the path-tracing shaders");

    auto const path = cc::temp_file_path("sv-settled-test", ".png");
    auto const size = tg::vec2i(96, 64);
    auto const box = sv_test::make_cornell_box();
    auto const lit = sv_test::as_lit_meshes(box, box.light.emission[0]);
    auto const body = [&](sv::frame& f)
    {
        auto view = f.window().view();
        view.initial_orbit({.target = tg::pos3d(0, 0, 0), .distance = 6.0});
        auto scene = view.add_scene();
        // the wavefront with no denoiser, whose image is its samples' mean whatever frames it took to reach them
        scene.settings({.mode = sv::render_mode::wavefront});
        scene.studio();
        scene.add_mesh(lit.enclosure);
        scene.add_mesh(lit.lamp);
    };

    // WARP traces in software, so few samples, and a timeout no hardware run comes near
    auto const request
        = sr::capture_request{.active = true, .output_path = path, .size = size, .accumulate = 4, .timeout_seconds = 120.0};
    auto loop = sv::interactive_async(ctx, "sv-test/settled", {}, request);
    while (auto* const next = co_await loop.next())
        body(*next);
    co_await cc::async_settled(sv::background_work(ctx));

    auto const rendering
        = sv::render_settled(ctx, "sv-test/settled", {.size = size, .samples = 4, .timeout_seconds = 120.0}, body);
    auto const settled = co_await cc::async_as_result(rendering);
    co_await cc::async_settled(sv::background_work(ctx));
    REQUIRE(settled.has_value()).context(settled.has_error() ? settled.error().underlying().to_string() : cc::string());
    CHECK(settled.value().settled);
    CHECK(settled.value().size == size);
    REQUIRE(settled.value().rgba.size() == isize(size[0]) * size[1] * 4);

    auto written = babel::image::image();
    {
        auto reread = cc::file_read_stream_adapter::open(path);
        REQUIRE(reread.has_value());
        cc::read_stream in = reread.value();
        auto decoded = babel::image::read(in);
        REQUIRE(decoded.has_value());
        written = cc::move(decoded.value());
    }
    cc::remove_file(path);
    REQUIRE(written.width == size[0]);
    REQUIRE(written.height == size[1]);

    // the file holds red, green and blue; the settled image red, green, blue and alpha, opaque
    auto differing = 0;
    auto lit_pixels = 0;
    for (auto i = isize(0); i < isize(size[0]) * size[1]; ++i)
    {
        auto same = true;
        for (auto c = 0; c < 3; ++c)
            same = same && settled.value().rgba[i * 4 + c] == u8(written.pixels[i * written.channels + c]);
        differing += same ? 0 : 1;
        lit_pixels += settled.value().rgba[i * 4 + 0] > 16 ? 1 : 0;
    }
    {
        auto const rendering_again
            = sv::render_settled(ctx, "sv-test/settled", {.size = size, .samples = 4, .timeout_seconds = 120.0}, body);
        auto const again = co_await cc::async_as_result(rendering_again);
        co_await cc::async_settled(sv::background_work(ctx));
        REQUIRE(again.has_value());
        auto self_max = 0;
        auto self_diff = 0;
        for (auto i = isize(0); i < again.value().rgba.size(); ++i)
        {
            auto const d = i32(again.value().rgba[i]) - i32(settled.value().rgba[i]);
            self_max = cc::max(self_max, d < 0 ? -d : d);
            self_diff += d != 0 ? 1 : 0;
        }
        CHECK(self_diff == 0).dump("self_differing", self_diff).dump("self_max", self_max);
    }
    auto max_diff = 0;
    auto sum_diff = 0.0;
    auto sum_a = 0.0;
    auto sum_b = 0.0;
    for (auto i = isize(0); i < isize(size[0]) * size[1]; ++i)
        for (auto c = 0; c < 3; ++c)
        {
            auto const a = i32(settled.value().rgba[i * 4 + c]);
            auto const b = i32(u8(written.pixels[i * written.channels + c]));
            max_diff = cc::max(max_diff, a > b ? a - b : b - a);
            sum_diff += a > b ? a - b : b - a;
            sum_a += a;
            sum_b += b;
        }
    CHECK(differing == 0)
        .dump("differing", differing)
        .dump("max", max_diff)
        .dump("mean", sum_diff / (3.0 * size[0] * size[1]))
        .dump("mean_settled", sum_a / (3.0 * size[0] * size[1]))
        .dump("mean_written", sum_b / (3.0 * size[0] * size[1]));
    // and it is a picture of the box, not a cleared target
    CHECK(lit_pixels > size[0] * size[1] / 4).dump("lit", lit_pixels);
}

// An orthographic camera draws a thing the same size at any distance, and every renderer draws it at the same pixels.
// A white quad a meter wide, 3 m and 12 m in front of a view 4 m high over 64 pixels, covers 16 by 16 pixels each time,
// through the wavefront's parallel rays, raster's orthographic clip position and culling, and the hybrid's rebuilt point.
ASYNC_INVOCABLE_TEST("sv - an orthographic camera draws a quad the same size at any distance, traced and raster alike",
                     (sg::context_handle const& ctx_h))
{
    auto& ctx = *ctx_h;

    {
        auto probe = ctx.create_command_list();
        auto const supported = probe->raytracing.is_supported();
        ctx.drop_command_list(cc::move(probe));
        if (!supported)
            SKIP("device reports no ray tracing support");
    }

    if (!sv_test::shared_env().has_compiler)
        SKIP("no SGL compiler for this backend to build the path-tracing shaders");

    auto& lib = sv_test::shared_material_library();
    auto const white = lib.acquire(
        sv::material::create("orthographic test white", lib.acquire_type(sv::builtin_material::unlit).value(),
                             {sv::material_attribute_binding::of("color", tg::vec3f(1, 1, 1))}));
    // a meter square in the plane z = 0, facing -z, where the cameras stand
    auto const positions
        = cc::vector<tg::pos3f>{tg::pos3f(-0.5f, -0.5f, 0), tg::pos3f(-0.5f, 0.5f, 0), tg::pos3f(0.5f, 0.5f, 0),
                                tg::pos3f(-0.5f, -0.5f, 0), tg::pos3f(0.5f, 0.5f, 0),  tg::pos3f(0.5f, -0.5f, 0)};
    auto const quad = sv::mesh{.name = "orthographic test quad",
                               .geometry = sv::triangle_geometry::create_from_positions(positions),
                               .material = white};

    auto const size = tg::vec2i(64, 64);
    for (auto const [mode, name] : {cc::pair<sv::render_mode, cc::string_view>{sv::render_mode::wavefront, "wavefront"},
                                    {sv::render_mode::raster, "raster"},
                                    {sv::render_mode::hybrid, "hybrid"}})
        for (auto const distance : {3.0, 12.0})
        {
            auto cam = sv::camera::looking_at(tg::pos3d(0, 0, -distance), tg::pos3d(0, 0, 0));
            cam.projection.kind = sv::projection_kind::orthographic;
            cam.projection.view_height = 4.0;
            cam.projection.far_plane = 50.0;
            auto const body = [&](sv::frame& f)
            {
                auto view = f.window().view();
                view.camera(cam);
                auto scene = view.add_scene();
                scene.settings({.mode = mode});
                scene.background(sv::background::uniform(tg::vec3f(0, 0, 0)));
                scene.add_mesh(quad);
            };
            auto const rendering = sv::render_settled(ctx, cc::format("sv-test/orthographic-{}-{}", name, distance),
                                                      {.size = size, .samples = 4, .timeout_seconds = 120.0}, body);
            auto const image = co_await cc::async_as_result(rendering);
            co_await cc::async_settled(sv::background_work(ctx));
            REQUIRE(image.has_value()).context(image.has_error() ? image.error().underlying().to_string() : cc::string());

            auto covered = 0;
            for (auto i = isize(0); i < isize(size[0]) * size[1]; ++i)
                covered += image.value().rgba[i * 4 + 1] > 128 ? 1 : 0;
            CHECK(covered == 16 * 16).dump("renderer", name).dump("distance", distance).dump("covered", covered);
        }
}

// A wavefront layer averages the channels it asks for at its pixels' primary hits, and a settled render hands them back.
// A floor quad 2 m wide seen straight down by an orthographic view 4 m high over 32 pixels: every quantity is known.
// Covered pixels hold their own ray's point, the camera's height as depth, the floor's normal and its material;
// uncovered ones hold nothing, coverage 0.
ASYNC_INVOCABLE_TEST("sv - a settled render hands back the channels a wavefront layer averages at its primary hits",
                     (sg::context_handle const& ctx_h))
{
    auto& ctx = *ctx_h;

    {
        auto probe = ctx.create_command_list();
        auto const supported = probe->raytracing.is_supported();
        ctx.drop_command_list(cc::move(probe));
        if (!supported)
            SKIP("device reports no ray tracing support");
    }

    if (!sv_test::shared_env().has_compiler)
        SKIP("no SGL compiler for this backend to build the path-tracing shaders");

    auto& lib = sv_test::shared_material_library();
    auto const color = tg::vec3f(0.2f, 0.5f, 0.7f);
    auto const material
        = lib.acquire(sv::material::create("channel test floor", lib.acquire_type(sv::builtin_material::openpbr).value(),
                                           {sv::material_attribute_binding::of("base_color", color),
                                            sv::material_attribute_binding::of("specular_roughness", 0.35f),
                                            sv::material_attribute_binding::of("base_metalness", 0.25f)}));
    // two meters square at y = 0, its winding facing up
    auto const positions = cc::vector<tg::pos3f>{tg::pos3f(-1, 0, -1), tg::pos3f(-1, 0, 1), tg::pos3f(1, 0, 1),
                                                 tg::pos3f(-1, 0, -1), tg::pos3f(1, 0, 1),  tg::pos3f(1, 0, -1)};
    auto const floor = sv::mesh{.name = "channel test floor",
                                .geometry = sv::triangle_geometry::create_from_positions(positions),
                                .material = material};

    auto const size = tg::vec2i(32, 32);
    auto cam = sv::camera::looking_at(tg::pos3d(0, 5, 0), tg::pos3d(0, 0, 0), tg::vec3d(0, 0, 1));
    cam.projection.kind = sv::projection_kind::orthographic;
    cam.projection.view_height = 4.0;
    cam.projection.far_plane = 20.0;
    auto const channels = u32(sv::render_channel::position) | u32(sv::render_channel::view_depth)
                        | u32(sv::render_channel::geometric_normal) | u32(sv::render_channel::shading_normal)
                        | u32(sv::render_channel::base_color) | u32(sv::render_channel::material)
                        | u32(sv::render_channel::instance);
    auto const body = [&](sv::frame& f)
    {
        auto view = f.window().view();
        view.camera(cam);
        auto scene = view.add_scene();
        scene.settings({.channels = channels, .mode = sv::render_mode::wavefront});
        scene.background(sv::background::uniform(tg::vec3f(0, 0, 0)));
        scene.add_mesh(floor);
    };
    auto const rendering
        = sv::render_settled(ctx, "sv-test/channels", {.size = size, .samples = 4, .timeout_seconds = 120.0}, body);
    auto const image = co_await cc::async_as_result(rendering);
    co_await cc::async_settled(sv::background_work(ctx));
    REQUIRE(image.has_value()).context(image.has_error() ? image.error().underlying().to_string() : cc::string());
    REQUIRE(image.value().channels.size() == 7);

    auto const& c = image.value().channels;
    CHECK(c[0].channel == sv::render_channel::position);
    CHECK(c[6].channel == sv::render_channel::instance);
    auto const at = [&](i32 channel, i32 x, i32 y) { return c[channel].values[isize(y) * size[0] + x]; };

    // inside the quad, away from its edges: the camera's right is the world's -x, its up the world's +z
    auto const b = cam.basis();
    for (auto const [x, y] : {cc::pair<i32, i32>{16, 16}, {10, 12}, {20, 21}})
    {
        auto const ndc_x = (f64(x) + 0.5) / 32.0 * 2.0 - 1.0;
        auto const ndc_y = (f64(y) + 0.5) / 32.0 * 2.0 - 1.0;
        auto const ray = cam.position + b.right * (2.0 * ndc_x) - b.up * (2.0 * ndc_y);
        auto const p = at(0, x, y);
        // the sample jitter spreads a pixel's points over its 1/8 m width, and their mean lies inside it, half a width either way
        // a tighter bound is a bet on the sequence: 4 samples put the mean's standard deviation at about 0.018 m
        CHECK(tg::abs(p[0] - f32(ray[0])) <= 0.0625f + 1e-4f).dump("x", p[0]).dump("wanted", ray[0]);
        CHECK(tg::abs(p[2] - f32(ray[2])) <= 0.0625f + 1e-4f).dump("z", p[2]).dump("wanted", ray[2]);
        CHECK(tg::abs(p[1]) < 1e-4f);
        CHECK(tg::abs(p[3] - 1.0f) < 1e-6f).dump("coverage", p[3]);
        CHECK(tg::abs(at(1, x, y)[0] - 5.0f) < 1e-3f).dump("depth", at(1, x, y)[0]);
        CHECK(tg::abs(at(2, x, y)[1] - 1.0f) < 1e-4f).dump("geometric up", at(2, x, y)[1]);
        CHECK(tg::abs(at(3, x, y)[1] - 1.0f) < 1e-4f).dump("shading up", at(3, x, y)[1]);
        for (auto k = 0; k < 3; ++k)
            CHECK(tg::abs(at(4, x, y)[k] - color[k]) < 1e-5f).dump("base color", at(4, x, y)[k]);
        CHECK(tg::abs(at(5, x, y)[0] - 0.35f) < 1e-5f).dump("roughness", at(5, x, y)[0]);
        CHECK(tg::abs(at(5, x, y)[1] - 0.25f) < 1e-5f).dump("metalness", at(5, x, y)[1]);
        CHECK(at(6, x, y)[1] == at(6, 16, 16)[1]);
    }
    CHECK(at(6, 16, 16)[1] > 0.0f);

    // outside it, nothing: no sample hit a surface there
    for (auto const [x, y] : {cc::pair<i32, i32>{1, 1}, {30, 2}, {3, 29}})
        for (auto ch = 0; ch < 7; ++ch)
            CHECK(at(ch, x, y) == tg::vec4f(0, 0, 0, 0)).dump("channel", ch).dump("x", x).dump("y", y);
}

// The radiance channel is the image of the surfaces alone: linear, premultiplied by its coverage, whatever the backdrop is.
// A quad of radiance (0.25, 0.5, 2) seen by an orthographic view, its right edge through the middle of a pixel column.
ASYNC_INVOCABLE_TEST("sv - the radiance channel is premultiplied by its coverage and holds no backdrop",
                     (sg::context_handle const& ctx_h))
{
    auto& ctx = *ctx_h;

    {
        auto probe = ctx.create_command_list();
        auto const supported = probe->raytracing.is_supported();
        ctx.drop_command_list(cc::move(probe));
        if (!supported)
            SKIP("device reports no ray tracing support");
    }

    if (!sv_test::shared_env().has_compiler)
        SKIP("no SGL compiler for this backend to build the path-tracing shaders");

    auto& lib = sv_test::shared_material_library();
    auto const color = tg::vec3f(0.25f, 0.5f, 2.0f);
    auto const material
        = lib.acquire(sv::material::create("radiance test", lib.acquire_type(sv::builtin_material::unlit).value(),
                                           {sv::material_attribute_binding::of("color", color)}));
    // 32 pixels span 4 m, so a half-width of 1 m plus half a pixel ends in the middle of a column on either side
    auto const h = 1.0625f;
    auto const positions = cc::vector<tg::pos3f>{tg::pos3f(-h, -h, 0), tg::pos3f(-h, h, 0), tg::pos3f(h, h, 0),
                                                 tg::pos3f(-h, -h, 0), tg::pos3f(h, h, 0),  tg::pos3f(h, -h, 0)};
    auto const quad = sv::mesh{.name = "radiance test quad",
                               .geometry = sv::triangle_geometry::create_from_positions(positions),
                               .material = material};

    auto const size = tg::vec2i(32, 32);
    auto cam = sv::camera::looking_at(tg::pos3d(0, 0, -3), tg::pos3d(0, 0, 0));
    cam.projection.kind = sv::projection_kind::orthographic;
    cam.projection.view_height = 4.0;
    cam.projection.far_plane = 20.0;
    auto const body = [&](sv::frame& f)
    {
        auto view = f.window().view();
        view.camera(cam);
        auto scene = view.add_scene();
        scene.settings({.channels = u32(sv::render_channel::position) | u32(sv::render_channel::radiance),
                        .mode = sv::render_mode::wavefront});
        scene.background(sv::background::uniform(tg::vec3f(1, 1, 1)));
        scene.add_mesh(quad);
    };
    auto const rendering
        = sv::render_settled(ctx, "sv-test/radiance", {.size = size, .samples = 64, .timeout_seconds = 120.0}, body);
    auto const image = co_await cc::async_as_result(rendering);
    co_await cc::async_settled(sv::background_work(ctx));
    REQUIRE(image.has_value()).context(image.has_error() ? image.error().underlying().to_string() : cc::string());
    REQUIRE(image.value().channels.size() == 2);
    REQUIRE(image.value().channels[1].channel == sv::render_channel::radiance);

    auto const at = [&](i32 x, i32 y) { return image.value().channels[1].values[isize(y) * size[0] + x]; };
    CHECK(at(1, 1) == tg::vec4f(0, 0, 0, 0));
    CHECK(tg::abs(at(16, 16)[3] - 1.0f) < 1e-6f).dump("coverage", at(16, 16)[3]);
    // columns 7 and 24 are the ones the edges halve
    for (auto const x : {7, 24})
        CHECK(tg::abs(at(x, 16)[3] - 0.5f) < 0.3f).dump("x", x).dump("coverage", at(x, 16)[3]);
    for (auto const x : {7, 16, 24})
        for (auto c = 0; c < 3; ++c)
            CHECK(tg::abs(at(x, 16)[c] - color[c] * at(x, 16)[3]) < 1e-4f)
                .dump("x", x)
                .dump("radiance", at(x, 16)[c])
                .dump("coverage", at(x, 16)[3]);
}

// An item hidden from the camera is missing from the image and from nothing else: the floor behind it shows, in its shadow.
// A glowing blocker over the middle of a floor, seen and lit from straight above: seen, it is bright; hidden, the middle is darker than the rim.
ASYNC_INVOCABLE_TEST("sv - an item hidden from the camera still casts its shadow", (sg::context_handle const& ctx_h))
{
    auto& ctx = *ctx_h;

    {
        auto probe = ctx.create_command_list();
        auto const supported = probe->raytracing.is_supported();
        ctx.drop_command_list(cc::move(probe));
        if (!supported)
            SKIP("device reports no ray tracing support");
    }

    if (!sv_test::shared_env().has_compiler)
        SKIP("no SGL compiler for this backend to build the path-tracing shaders");

    auto& lib = sv_test::shared_material_library();
    auto const gray
        = lib.acquire(sv::material::create("hidden test gray", lib.acquire_type(sv::builtin_material::openpbr).value(),
                                           {sv::material_attribute_binding::of("base_color", tg::vec3f(0.5f, 0.5f, 0.5f)),
                                            sv::material_attribute_binding::of("specular_weight", 0.0f)}));
    auto const white
        = lib.acquire(sv::material::create("hidden test white", lib.acquire_type(sv::builtin_material::unlit).value(),
                                           {sv::material_attribute_binding::of("color", tg::vec3f(1, 1, 1))}));
    auto const quad = [&](cc::string_view name, float half, float y, sv::material_id material)
    {
        auto const positions
            = cc::vector<tg::pos3f>{tg::pos3f(-half, y, -half), tg::pos3f(-half, y, half), tg::pos3f(half, y, half),
                                    tg::pos3f(-half, y, -half), tg::pos3f(half, y, half),  tg::pos3f(half, y, -half)};
        return sv::mesh{.name = cc::string(name),
                        .geometry = sv::triangle_geometry::create_from_positions(positions),
                        .material = material};
    };
    auto const floor = quad("hidden test floor", 2.0f, 0.0f, gray);
    auto const blocker = quad("hidden test blocker", 0.5f, 1.0f, white);

    auto const size = tg::vec2i(32, 32);
    auto cam = sv::camera::looking_at(tg::pos3d(0, 5, 0), tg::pos3d(0, 0, 0), tg::vec3d(0, 0, 1));
    cam.projection.kind = sv::projection_kind::orthographic;
    cam.projection.view_height = 4.0;
    cam.projection.far_plane = 20.0;

    // Not raster, whose capture of these two materials may never settle (issue: bug-sv-capture-never-accumulates).
    for (auto const [mode, name] : {cc::pair<sv::render_mode, cc::string_view>{sv::render_mode::wavefront, "wavefront"},
                                    {sv::render_mode::megakernel, "megakernel"},
                                    {sv::render_mode::hybrid, "hybrid"}})
        for (auto const visible : {true, false})
        {
            auto const body = [&](sv::frame& f)
            {
                auto view = f.window().view();
                view.camera(cam);
                auto scene = view.add_scene();
                scene.settings({.mode = mode});
                scene.background(sv::background::uniform(tg::vec3f(0, 0, 0)));
                scene.add_directional_light("sun", tg::vec3f(0, -1, 0)).lux(3.0f);
                scene.add_mesh(floor);
                scene.add_mesh(blocker).visible_to_camera(visible);
            };
            auto const rendering = sv::render_settled(ctx, cc::format("sv-test/hidden-{}-{}", name, visible),
                                                      {.size = size, .samples = 16, .timeout_seconds = 120.0}, body);
            auto const image = co_await cc::async_as_result(rendering);
            co_await cc::async_settled(sv::background_work(ctx));
            REQUIRE(image.has_value()).context(image.has_error() ? image.error().underlying().to_string() : cc::string());

            auto const at = [&](i32 x, i32 y) { return i32(image.value().rgba[(isize(y) * size[0] + x) * 4 + 1]); };
            auto const middle = at(16, 16);
            auto const rim = at(3, 3);
            CHECK(rim > 20).dump("renderer", name).dump("rim", rim);
            if (visible)
                CHECK(middle > 250).dump("renderer", name).dump("middle", middle);
            else
                CHECK(middle < rim / 2).dump("renderer", name).dump("middle", middle).dump("rim", rim);
        }
}

// A guest render lives inside its host's frames: it records and submits on the host's home, between them, and the host
// alone advances epochs, so a library rendering this way never disturbs the frame pacing of the app it runs in.
// Here the host is a thread of the test's own: it pumps the home, then advances, as an app's loop does once a frame.
ASYNC_INVOCABLE_TEST("sv - a guest settled render advances no epoch of its own, and settles in its host's frames",
                     (sg::context_handle const& ctx_h))
{
#if !CC_HAS_THREADS
    SKIP("the host is a thread of its own");
#else
    auto& ctx = *ctx_h;

    {
        auto probe = ctx.create_command_list();
        auto const supported = probe->raytracing.is_supported();
        ctx.drop_command_list(cc::move(probe));
        if (!supported)
            SKIP("device reports no ray tracing support");
    }

    if (!sv_test::shared_env().has_compiler)
        SKIP("no SGL compiler for this backend to build the path-tracing shaders");

    auto& lib = sv_test::shared_material_library();
    auto const white
        = lib.acquire(sv::material::create("guest test white", lib.acquire_type(sv::builtin_material::unlit).value(),
                                           {sv::material_attribute_binding::of("color", tg::vec3f(1, 1, 1))}));
    auto const positions
        = cc::vector<tg::pos3f>{tg::pos3f(-0.5f, -0.5f, 0), tg::pos3f(-0.5f, 0.5f, 0), tg::pos3f(0.5f, 0.5f, 0),
                                tg::pos3f(-0.5f, -0.5f, 0), tg::pos3f(0.5f, 0.5f, 0),  tg::pos3f(0.5f, -0.5f, 0)};
    auto const quad = sv::mesh{.name = "guest test quad",
                               .geometry = sv::triangle_geometry::create_from_positions(positions),
                               .material = white};
    auto cam = sv::camera::looking_at(tg::pos3d(0, 0, -3.0), tg::pos3d(0, 0, 0));
    cam.projection.kind = sv::projection_kind::orthographic;
    cam.projection.view_height = 4.0;
    cam.projection.far_plane = 50.0;
    auto const body = [&](sv::frame& f)
    {
        auto view = f.window().view();
        view.camera(cam);
        auto scene = view.add_scene();
        scene.settings({.mode = sv::render_mode::wavefront});
        scene.background(sv::background::uniform(tg::vec3f(0, 0, 0)));
        scene.add_mesh(quad);
    };

    // the host: its home bound to its own thread and living there, pumped and then followed by an advance, round after round
    // Paced like an app's frame loop, an advance every 4 ms.
    // A host spinning its advances runs millions of epochs ahead of the GPU, which is a test of its own and a costly one here.
    // On metal it lost a dropped binding group's residency; sg's metal compute tests pin that directly.
    auto home = cc::atomic<cc::thread_bound_scheduler*>(nullptr);
    auto stop = cc::atomic<bool>(false);
    auto host_advances = cc::atomic<i64>(0);
    auto const epoch_before = u64(ctx.current_epoch());
    auto host = cc::native_thread::start(
        [&]
        {
            auto own = cc::thread_bound_scheduler();
            own.bind_to_current_thread();
            home.store(&own, cc::memory_order_release);
            while (!stop.load(cc::memory_order_acquire))
            {
                auto const frame_end = cc::current_time_steady_secs() + 0.004;
                while (cc::current_time_steady_secs() < frame_end && !stop.load(cc::memory_order_acquire))
                    if (!own.pump_for(1.0))
                        cc::this_thread_sleep_secs(0.0005);
                ctx.advance_epoch();
                host_advances.fetch_add(1, cc::memory_order_relaxed);
            }
            own.drain();
        });
    while (home.load(cc::memory_order_acquire) == nullptr)
        co_await cc::async_yield();

    auto const size = tg::vec2i(64, 64);
    auto covered = -1;
    auto settled = false;
    {
        auto const rendering = sv::render_settled(
            ctx, "sv-test/guest",
            {.size = size, .samples = 4, .timeout_seconds = 120.0, .host = home.load(cc::memory_order_acquire)}, body);
        auto const image = co_await cc::async_as_result(rendering);
        if (image.has_value())
        {
            settled = image.value().settled;
            covered = 0;
            for (auto i = isize(0); i < isize(size[0]) * size[1]; ++i)
                covered += image.value().rgba[i * 4 + 1] > 128 ? 1 : 0;
        }
    }
    stop.store(true, cc::memory_order_release);
    host.join();
    auto const advanced = u64(ctx.current_epoch()) - epoch_before;

    CHECK(settled);
    // a meter square, four meters tall in a 64-pixel view: 16 by 16 pixels
    CHECK(covered == 16 * 16).dump("covered", covered);
    // every epoch since the render began is one its host advanced
    CHECK(advanced == u64(host_advances.load(cc::memory_order_relaxed)))
        .dump("advanced", advanced)
        .dump("host", host_advances.load(cc::memory_order_relaxed));
#endif
}
