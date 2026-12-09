#include <clean-core/common/assert.hh>
#include <clean-core/common/log.hh>
#include <clean-core/container/set.hh>
#include <clean-core/record/domain.hh>
#include <clean-core/record/scope.hh>
#include <clean-core/string/format.hh>
#include <clean-core/thread/async.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <clean-core/thread/thread_pump.hh>
#include <shaped-graphics/binding/reserved_bindings.hh>
#include <shaped-graphics/routine/reload_generation.hh>
#include <shaped-shader-library/binding/binding_groups.hh>
#include <shaped-shader-library/filesystem/embedded_filesystem.hh>
#include <shaped-shader-library/filesystem/impl/path.hh>
#include <shaped-shader-library/filesystem/real_filesystem.hh>
#include <shaped-shader-library/impl/shader_bundle.hh>
#include <shaped-shader-library/shader_asset.hh>
#include <shaped-shader-library/shader_library.hh>

using namespace cc::primitive_defines;

namespace slib
{
CC_REC_DEFINE_DOMAIN(g_rec_domain, "slib");
} // namespace slib

namespace
{
// The generated package symbols are process-wide globals, so two libraries would fight over who owns the assets they point at.
bool g_library_alive = false;

/// The name a compiler reflects `b` under: the identifier the text spells it with.
cc::string_view emitted_name_of(sg::binding const& b)
{
    return b.reflected_name.empty() ? cc::string_view(b.name) : cc::string_view(b.reflected_name);
}

/// Where `reflected`, a compiler's reading of a binding, disagrees with the `declared` one the text was written from.
/// Only what every compiler reads off the text is compared: DXC declares every image read-write, so an image's access
/// is compared as whether it writes, and slib's WGSL reader assumes a sampler's and a texture's filtering.
void compare_binding(sg::binding const& reflected, sg::binding const& declared, sg::shader_format format, cc::string& out)
{
    auto const name = cc::string_view(declared.name);
    auto const differs = [&](cc::string_view what, auto const& a, auto const& b)
    { out += cc::format("'{}' reflects {} {}, and SGL states {}\n", name, what, a, b); };

    // Only DXIL keeps raw memory a kind of its own: SPIR-V, WGSL and MSL hold `bytes` as an array of words, and read
    // it back as a buffer
    auto const is_bytes_as_buffer = declared.type == sg::binding_type::bytes
                                 && reflected.type == sg::binding_type::buffer && format != sg::shader_format::dxil;
    if (reflected.type != declared.type && !is_bytes_as_buffer)
        differs("kind", int(reflected.type), int(declared.type));
    if (reflected.index != declared.index)
        differs("index", reflected.index, declared.index);
    if (reflected.count != declared.count)
        differs("count", reflected.count, declared.count);
    if (reflected.group_index.has_value() && reflected.group_index != declared.group_index)
        differs("set", reflected.group_index.value(), declared.group_index.value_or(u32(-1)));
    if (reflected.space.has_value() && reflected.space != declared.space)
        differs("space", reflected.space.value(), declared.space.value_or(u32(-1)));
    if (reflected.is_writable() != declared.is_writable())
        differs("writable", reflected.is_writable(), declared.is_writable());
    auto const rows = [](isize size) { return (size + 15) / 16 * 16; };
    if (reflected.block_size.has_value() && declared.block_size.has_value()
        && rows(reflected.block_size.value()) != rows(declared.block_size.value()))
        differs("block size", reflected.block_size.value(), declared.block_size.value());
    // WGSL and MSL write a 1D texture as 2D of height 1, as sg's webgpu and metal backends create one, so that is what
    // they reflect.
    auto stated_dimension = declared.texture_dimension;
    auto const is_1d_as_2d = format == sg::shader_format::wgsl || format == sg::shader_format::msl
                          || format == sg::shader_format::metal_lib;
    if (is_1d_as_2d && stated_dimension == sg::texture_view_dimension::tex_1d)
        stated_dimension = sg::texture_view_dimension::tex_2d;
    if (is_1d_as_2d && stated_dimension == sg::texture_view_dimension::tex_1d_array)
        stated_dimension = sg::texture_view_dimension::tex_2d_array;
    if (reflected.texture_dimension.has_value() && reflected.texture_dimension != stated_dimension)
        differs("dimension", int(reflected.texture_dimension.value()), int(stated_dimension.value_or({})));
    if (reflected.image_format.has_value() && reflected.image_format != declared.image_format)
        differs("image format", int(reflected.image_format.value()), int(declared.image_format.value_or({})));
    if (format != sg::shader_format::wgsl)
    {
        if (reflected.sample_type.has_value() && reflected.sample_type != declared.sample_type)
            differs("sample type", int(reflected.sample_type.value()), int(declared.sample_type.value_or({})));
        if (reflected.sampler_type.has_value() && reflected.sampler_type != declared.sampler_type)
            differs("sampler type", int(reflected.sampler_type.value()), int(declared.sampler_type.value_or({})));
    }
}

/// What keeps `reflected`, the compiler's own reading of the text, from confirming what SGL `stated` of it; empty where it does.
/// A compiler reports every binding the text declares (WGSL) or only those the code keeps (DXC), so each reflected
/// binding is looked up among `declared`, and SGL's used ones are a subset of those by construction.
cc::string reflection_mismatch(sg::compiled_shader const& reflected,
                               sg::compiled_shader const& stated,
                               cc::span<sg::binding const> declared)
{
    auto out = cc::string();
    for (auto const& r : reflected.bindings)
    {
        // what sg binds itself, outside the groups SGL declares
        if (sg::is_reserved_binding_name(r.name))
            continue;
        sg::binding const* match = nullptr;
        for (auto const& d : declared)
            if (emitted_name_of(d) == r.name)
                match = &d;
        if (match == nullptr)
            out += cc::format("'{}' is reflected, and SGL declares no binding the text spells so\n", r.name);
        else
            compare_binding(r, *match, stated.format, out);
    }

    if (reflected.workgroup_size.has_value() && stated.workgroup_size.has_value())
    {
        auto const& a = reflected.workgroup_size.value();
        auto const& b = stated.workgroup_size.value();
        if (a.x != b.x || a.y != b.y || a.z != b.z)
            out += cc::format("the workgroup reflects as {}x{}x{}, and SGL states {}x{}x{}\n", a.x, a.y, a.z, b.x, b.y,
                              b.z);
    }
    if (reflected.color_output_count.has_value() && stated.color_output_count.has_value()
        && reflected.color_output_count != stated.color_output_count)
        out += cc::format("{} render targets reflect, and SGL states {}\n", reflected.color_output_count.value(),
                          stated.color_output_count.value());

    // A written slot cannot be dropped by a compiler, so it has to reflect as writable wherever it reflects at all.
    for (auto const& slot : stated.footprint.slots)
    {
        if (!slot.access.has(sg::access_flag::shader_write))
            continue;
        for (auto const& d : declared)
            if (d.name == slot.name)
                for (auto const& r : reflected.bindings)
                    if (r.name == emitted_name_of(d) && !r.is_writable())
                        out += cc::format("'{}' is written, and reflects as read-only\n", slot.name);
    }
    return out;
}

/// What keeps the compiler's layout of each block and buffer element from being the one SGL `stated`; empty where it is.
/// A block the compiler dropped is not compared, and neither is one whose fields it names in another way than SGL.
cc::string layout_mismatch(cc::span<slib::block_layout const> reflected, cc::span<slib::block_layout const> stated)
{
    auto out = cc::string();
    for (auto const& s : stated)
    {
        slib::block_layout const* r = nullptr;
        for (auto const& candidate : reflected)
            if (candidate.global == s.global)
                r = &candidate;
        if (r == nullptr)
            continue;
        if (s.stride > 0 && r->stride > 0 && s.stride != r->stride)
            out += cc::format("'{}' strides by {} bytes, and SGL states {}\n", s.global, r->stride, s.stride);
        for (auto const& f : s.fields)
            for (auto const& g : r->fields)
                if (g.name == f.name && g.offset != f.offset)
                    out += cc::format("'{}.{}' sits at byte {}, and SGL states {}\n", s.global, f.name, g.offset,
                                      f.offset);
    }
    return out;
}

/// SGL's `interface`, with the bytecode and the compiler of `compiled`, which is all a compile contributes to it.
/// `compiled`'s own reflection is compared against the interface on the way, and a difference is an SGL bug that is
/// logged, never used: SGL wrote the text, so it is what the text means.
sg::compiled_shader assembled(sg::compiled_shader compiled,
                              sg::compiled_shader stated,
                              cc::span<sg::binding const> declared,
                              cc::span<slib::block_layout const> layouts,
                              slib::shader_compiler const& compiler,
                              cc::string_view label)
{
    {
        CC_RECORD_SCOPE("slib.reflection_check");
        auto mismatch = reflection_mismatch(compiled, stated, declared);
        if (auto const reflected = compiler.reflect_layouts(compiled); reflected.has_value())
            mismatch += layout_mismatch(reflected.value(), layouts);
        if (!mismatch.empty())
            CC_LOG_ERROR("the compiler's reflection of '{}' ({}) disagrees with SGL, whose interface is used:\n{}",
                         label, stated.entry_point, mismatch);
    }
    stated.bytecode = cc::move(compiled.bytecode);
    stated.compiler = cc::move(compiled.compiler);
    stated.compiler.signature = cc::format("{} sgl", stated.compiler.signature);
    return stated;
}

struct sgl_interface
{
    sg::compiled_shader shader;
    cc::vector<sg::binding> declared;
    cc::vector<slib::block_layout> layouts;
    /// The edge that compiled it, whose reflection is compared once the compile settles, however long that takes.
    std::shared_ptr<slib::shader_compiler const> compiler;
    cc::string label;
};

sg::async_compiled_shader assembled_once_settled(sg::async_compiled_shader built, sgl_interface pending)
{
    auto shader = co_await built;
    co_return assembled(cc::move(shader), cc::move(pending.shader), pending.declared, pending.layouts,
                        *pending.compiler, pending.label);
}

/// `built` as the shader SGL's interface describes, once it settles.
/// Assembled after the compile rather than inside it, so a compiler's cache holds only what the compiler reflected.
/// A compile that settled already stays settled, as a WGSL one does.
sg::async_compiled_shader with_interface(sg::async_compiled_shader built, sgl_interface pending)
{
    if (!built->has_value())
        return assembled_once_settled(cc::move(built), cc::move(pending));
    return cc::make_async_from_value(assembled(*built->try_value(), cc::move(pending.shader), pending.declared,
                                               pending.layouts, *pending.compiler, pending.label));
}

sg::async_compiled_shader make_failed_shader(cc::string message)
{
    return cc::make_async_from_error<sg::compiled_shader>(cc::async_error::make_error(cc::any_error(cc::move(message))));
}
} // namespace

slib::shader_library::shader_library() : _alive(this, [](shader_library*) {}) // tracks liveness, owns nothing
{
    CC_ASSERT(!g_library_alive, "only one slib::shader_library may exist at a time — the generated package "
                                "symbols they write into are process-wide globals");
    g_library_alive = true;
}

slib::shader_library::~shader_library()
{
    // Stop the watcher before anything it reads goes away — it holds a back-reference to us.
    if (_watcher != nullptr)
    {
        _watcher_stopping->store(true); // cuts a sleeping poll loop short instead of waiting it out
        _watcher->shutdown();           // drops the watches, so no filesystem can wake it after this

        _wake->disarm(); // nothing may reach the actor we are about to destroy
        _watcher = nullptr;
        _wake = nullptr;
    }

    // Drop the token: any asset still reachable through a generated global now reports that its library
    // is gone, rather than dereferencing one that is half torn down.
    _alive.reset();
    g_library_alive = false;
}

void slib::shader_library::start_hot_reload(reload_config config)
{
    CC_ASSERT(_watcher == nullptr, "hot reload is already running");

    // A frozen build mounts no source directory, so there is nothing a watcher could see change.
    if (SLIB_FROZEN_SHADERS)
        return;

    // from here on every compile reads the modules as they are now, so an edit lands
    _reloading.store(true);
    _modules_kept.lock([](cc::optional<module_library>& kept) { kept = cc::nullopt; });

    // start() forces unthreaded where the platform has no threads, so decide it here rather than let the
    // watcher believe it has a thread and sleep on whoever pumps it.
    bool const threaded = CC_HAS_THREADS && !config.unthreaded;

    _watcher_stopping = std::make_shared<cc::atomic<bool>>(false);
    _watcher_poll_now = std::make_shared<cc::atomic<bool>>(false);
    _wake = std::make_shared<impl::reload_wake>();
    _watcher = cc::make_threaded_actor<impl::reload_watcher>(*this, config.interval_ms, threaded, config.force_polling,
                                                             _watcher_stopping, _watcher_poll_now, _wake);

    // Arm before start: the constructor's scan had no actor to wake, and nothing runs until start(), so there is no gap to race.
    _wake->arm(_watcher.get());
    _watcher->start(threaded ? cc::threaded_actor_mode::threaded_if_possible : cc::threaded_actor_mode::unthreaded);
}

void slib::shader_library::poll_hot_reload()
{
    // Deliberately NOT cc::thread_pump_all(): the watcher IS registered there, but a sweep runs on every blocking wait
    // in the process and may only rescan on the watcher's own interval.
    // This is the caller asking outright, on its own cadence, so it says so and then drives the watcher.
    if (_watcher == nullptr)
        return;

    _watcher_poll_now->store(true);
    (void)_watcher->process_messages_if_unthreaded(); // a no-op while the watcher has its own thread
}

void slib::shader_library::add_compiler(std::unique_ptr<shader_compiler> compiler)
{
    CC_ASSERT(compiler != nullptr, "cannot add a null compiler");

    // A later compiler for the same edge replaces the earlier one.
    auto const language = compiler->source_language();
    auto const format = compiler->target_format();
    for (auto& existing : _compilers)
    {
        if (existing->source_language() == language && existing->target_format() == format)
        {
            existing = std::shared_ptr<shader_compiler const>(cc::move(compiler));
            return;
        }
    }
    _compilers.push_back(std::shared_ptr<shader_compiler const>(cc::move(compiler)));
    if (language == shader_language::sgl && !_module_dirs.empty())
        (void)prefetch_modules();
}

slib::shader_compiler const* slib::shader_library::find_compiler(shader_language language, sg::shader_format format) const
{
    return find_shared_compiler(language, format).get();
}

std::shared_ptr<slib::shader_compiler const> slib::shader_library::find_shared_compiler(shader_language language,
                                                                                        sg::shader_format format) const
{
    for (auto const& compiler : _compilers)
        if (compiler->source_language() == language && compiler->target_format() == format)
            return compiler;
    return nullptr;
}

bool slib::shader_library::can_compile(shader_language language, sg::shader_format format) const
{
    return find_compiler(language, format) != nullptr;
}

cc::vector<sg::shader_format> slib::shader_library::supported_formats(shader_language language) const
{
    cc::vector<sg::shader_format> formats;
    for (auto const& compiler : _compilers)
        if (compiler->source_language() == language)
            formats.push_back(compiler->target_format());
    return formats;
}

void slib::shader_library::mount(cc::string_view virtual_dir, filesystem_handle fs)
{
    _mounts.mount(virtual_dir, cc::move(fs));
    // what it mounts may hold modules of a directory already read
    _modules_kept.lock([](cc::optional<module_library>& kept) { kept = cc::nullopt; });
}

void slib::shader_library::add_module_dir(cc::string_view virtual_dir)
{
    CC_ASSERT(_watcher == nullptr, "add every module directory before start_hot_reload");
    _modules_kept.lock([](cc::optional<module_library>& kept) { kept = cc::nullopt; });
    auto normalized = impl::normalize_path(virtual_dir);
    CC_ASSERT(normalized.has_value(), "a module directory must not escape the root");
    for (auto const& known : _module_dirs)
        if (known == normalized.value())
            return;
    _module_dirs.push_back(cc::move(normalized.value()));
    _module_sources.push_back({});
    (void)prefetch_modules();
}

namespace
{
cc::shared_async<cc::unit> all_of(cc::vector<cc::shared_async<cc::unit>> nodes)
{
    co_await cc::async_all(cc::span<cc::shared_async<cc::unit> const>(nodes));
    co_return;
}
} // namespace

cc::shared_async<cc::unit> slib::shader_library::prefetch_modules() const
{
    // read once, and only where a compiler keeps anything
    auto read = cc::optional<module_library>();
    auto const read_once = [&]() -> module_library
    {
        if (!read.has_value())
            read = read_modules();
        return read.value();
    };
    auto fetches = cc::vector<cc::shared_async<cc::unit>>();
    for (auto const& compiler : _compilers)
        if (compiler->source_language() == shader_language::sgl)
            fetches.push_back(compiler->prefetch_modules(read_once));
    return all_of(cc::move(fetches));
}

slib::module_library slib::shader_library::read_modules() const
{
    // While nothing reloads, the first read is kept, made once under the lock so compiles starting together wait for it rather than each reading every file.
    if (!_reloading.load())
        return _modules_kept.lock(
            [&](cc::optional<module_library>& kept)
            {
                if (!kept.has_value())
                    kept = read_modules_now();
                return kept.value();
            });
    return read_modules_now();
}

slib::module_library slib::shader_library::read_modules_now() const
{
    auto result = module_library();
    for (auto const& dir : _module_dirs)
        for (auto const& name : _mounts.list(dir))
        {
            if (!name.ends_with(".sgl"))
                continue;
            auto path = impl::join_path(dir, name);
            if (!path.has_value())
                continue;
            auto const revision = _mounts.revision(path.value());
            auto text = _mounts.read_text(path.value());
            if (!text.has_value())
                continue;
            result.paths.push_back(cc::move(path.value()));
            result.texts.push_back(cc::move(text.value()));
            result.revisions.push_back(revision);
        }
    return result;
}

void slib::shader_library::add_package(shader_package const& package)
{
    // Embedded first, then the real source dir over it; a missing directory simply finds nothing.
    add_package(package, nullptr);
}

void slib::shader_library::add_package(shader_package const& package, filesystem_handle fs)
{
    CC_ASSERT(!package.name.empty(), "a shader package must be named");
    CC_ASSERT(_watcher == nullptr, "add every package before start_hot_reload — the watcher walks the asset "
                                   "list from its own thread, so it must not grow underneath it");
    _modules_kept.lock([](cc::optional<module_library>& kept) { kept = cc::nullopt; });

    for (auto const& existing : _packages)
        CC_ASSERT(existing.name != package.name, "this shader package was already added");

    _packages.push_back(package_entry{.name = cc::string::create_copy_of(package.name),
                                      .language = package.language,
                                      .software_trace = package.software_trace,
                                      .native_spirv = package.native_spirv,
                                      .native_dxil = package.native_dxil});

    if (fs != nullptr)
    {
        _mounts.mount(package.name, cc::move(fs));
    }
    else
    {
        _mounts.mount(package.name, std::make_shared<embedded_filesystem>(package.embedded_files));
        if (!SLIB_FROZEN_SHADERS && !package.source_dir.empty())
            _mounts.mount(package.name,
                          std::make_shared<real_filesystem>(cc::string::create_copy_of(package.source_dir)));
    }

    // An SGL package's module directories join the library's, each directory on disk once whichever packages list it:
    // added twice, its modules would declare everything twice.
    if (package.language == shader_language::sgl)
        for (auto const& dir : package.module_dirs)
        {
            auto is_known = false;
            for (auto const& known : _module_sources)
                is_known = is_known || (!dir.source_dir.empty() && known == dir.source_dir);
            if (is_known)
                continue;
            auto virtual_dir = impl::join_path(package.name, dir.path);
            CC_ASSERT(virtual_dir.has_value(), "a module directory must not escape its package");
            if (!SLIB_FROZEN_SHADERS && fs == nullptr && !dir.path.empty() && !dir.source_dir.empty())
                _mounts.mount(virtual_dir.value(),
                              std::make_shared<real_filesystem>(cc::string::create_copy_of(dir.source_dir)));
            _module_dirs.push_back(cc::move(virtual_dir.value()));
            _module_sources.push_back(cc::string::create_copy_of(dir.source_dir));
        }
    if (package.language == shader_language::sgl && !package.module_dirs.empty())
        (void)prefetch_modules();

    for (auto const& definition : package.definitions)
    {
        CC_ASSERT(definition.asset != nullptr, "a shader definition must name the global to fill in");

        auto virtual_path = impl::join_path(package.name, definition.path);
        CC_ASSERT(virtual_path.has_value(), "a shader path must not escape its package");

        auto options = cc::vector<cc::string>();
        for (auto const name : definition.options)
            options.push_back(cc::string(name));
        auto asset = std::make_shared<shader_asset>(
            _alive, cc::move(virtual_path.value()), definition.stage, cc::string::create_copy_of(definition.entry_point),
            cc::move(options), cc::string::create_copy_of(definition.file_namespace));
        *definition.asset = asset;
        _assets.push_back(cc::move(asset));
    }
}

slib::shader_language slib::shader_library::language_of(cc::string_view virtual_path) const
{
    return package_of(virtual_path).language;
}

slib::shader_library::package_entry const& slib::shader_library::package_of(cc::string_view virtual_path) const
{
    for (auto const& package : _packages)
        if (impl::is_path_under(virtual_path, package.name))
            return package;

    CC_UNREACHABLE("every asset's path lies under the package that registered it");
}

u64 slib::shader_library::generation() const
{
    return sg::reload_generation();
}

u64 slib::current_reload_generation()
{
    return sg::reload_generation();
}

void slib::shader_library::note_reload()
{
    sg::signal_reload();
}

void slib::shader_library::note_dependencies_changed()
{
    if (_wake != nullptr)
        _wake->fire();
}

slib::shader_library::compile_outcome slib::shader_library::compile_shader(cc::string_view virtual_path,
                                                                           sg::shader_stage stage,
                                                                           cc::string_view entry_point,
                                                                           cc::string_view file_namespace,
                                                                           sg::shader_format format,
                                                                           cc::span<shader_option const> options) const
{
    auto outcome = compile_outcome();
    outcome.dependencies.push_back(
        {.path = cc::string::create_copy_of(virtual_path), .revision = _mounts.revision(virtual_path)});

    auto const& package = package_of(virtual_path);

    auto source = _mounts.read_text(virtual_path);
    if (!source.has_value())
    {
        outcome.shader = make_failed_shader(cc::format("shader source not found: '{}'", virtual_path));
        return outcome;
    }

    // Where an `#include "..."` is looked for, most specific first: the shader's own directory, then the package's own root, then the mount root.
    _compile_text(outcome, cc::move(source.value()), virtual_path, impl::parent_path(virtual_path), package.name,
                  file_namespace, package.language, stage, entry_point, format, options, package.software_trace,
                  package.native_spirv, package.native_dxil);
    return outcome;
}

sg::async_compiled_shader slib::shader_library::compile_source(cc::string_view source,
                                                               sg::shader_stage stage,
                                                               cc::string_view entry_point,
                                                               sg::shader_format format,
                                                               compile_source_options const& opts) const
{
    compile_outcome outcome;
    _compile_text(outcome, cc::string::create_copy_of(source), opts.label, opts.include_dir, cc::string_view(),
                  cc::string_view(), opts.language, stage, entry_point, format, opts.options, opts.software_trace);
    return cc::move(outcome.shader);
}

void slib::shader_library::_compile_text(compile_outcome& outcome,
                                         cc::string source,
                                         cc::string_view label,
                                         cc::string_view source_dir,
                                         cc::string_view package_root,
                                         cc::string_view file_namespace,
                                         shader_language language,
                                         sg::shader_stage stage,
                                         cc::string_view entry_point,
                                         sg::shader_format format,
                                         cc::span<shader_option const> options,
                                         bool software_trace,
                                         bool native_spirv,
                                         bool native_dxil) const
{
    // What an SGL source's `use` reaches, read as it is now: the modules are files like an include is.
    auto const modules = language == shader_language::sgl ? read_modules() : module_library();
    auto const module_files = modules.files();

    // An SGL source's key covers everything its compile reads, so a bundled one skips the front end too.
    // Other text is keyed once flattened, below, since what its includes say is only known then.
    auto key = cc::optional<cc::hash128>();
    if (language == shader_language::sgl)
    {
        key = impl::bundle_key(language, format, stage, entry_point, options, file_namespace, source, module_files);
        if (auto bundled = impl::find_bundled_shader(key.value()); bundled.has_value())
        {
            // The front end that says which modules a source uses never ran, so the hit depends on all of them, as its key does.
            for (auto i = isize(0); i < modules.paths.size(); ++i)
                outcome.dependencies.push_back({.path = modules.paths[i], .revision = modules.revisions[i]});
            outcome.shader = cc::make_async_from_value(cc::move(bundled.value()));
            return;
        }
    }

    auto const compiler = find_shared_compiler(language, format);
    if (compiler == nullptr)
    {
        outcome.shader = make_failed_shader(cc::format("no compiler registered to build '{}' into this format", label));
        return;
    }

    // Every path the resolver hands back becomes a dependency, so an edit to any include reloads the shaders that pulled it in.
    // Resolving the same file twice yields empty text (pragma-once semantics) rather than a duplicate expansion.
    cc::set<cc::string> seen;
    seen.insert(cc::string::create_copy_of(label));

    // Fixed from the shader being compiled, so an include pulled in by another include resolves from here too, not from its includer.
    auto const search_roots = {source_dir, package_root, cc::string_view()};

    // Non-const: cc::function_ref binds a mutable lvalue.
    auto resolve = [&](cc::string_view include_path) -> cc::optional<cc::string>
    {
        auto resolved = cc::optional<cc::string>();
        auto revision = file_revision::none;
        for (auto const& root : search_roots)
        {
            auto candidate = impl::join_path(root, include_path);
            if (!candidate.has_value())
                continue;
            revision = _mounts.revision(candidate.value());
            if (revision != file_revision::none)
            {
                resolved = cc::move(candidate);
                break;
            }
        }
        if (!resolved.has_value())
            return cc::nullopt;

        auto text = _mounts.read_text(resolved.value());
        if (!text.has_value())
            return cc::nullopt;

        if (!seen.insert(resolved.value()))
            return cc::string(); // already included

        outcome.dependencies.push_back({.path = cc::move(resolved.value()), .revision = revision});
        return text;
    };

    shader_source_description desc = {.source = cc::move(source),
                                      .entry_point = cc::string::create_copy_of(entry_point),
                                      .stage = stage,
                                      .label = cc::string::create_copy_of(label),
                                      .modules = module_files,
                                      .software_trace = software_trace,
                                      .native_spirv = native_spirv,
                                      .native_dxil = native_dxil};
    desc.options.push_back_range(options);

    auto preprocessed = compiler->preprocess(desc, resolve);
    if (preprocessed.has_error())
    {
        // Which modules a broken source reaches is unknown, so it depends on all of them: an edit that fixes the
        // module it broke on has to reach it.
        for (auto i = isize(0); i < modules.paths.size(); ++i)
            if (seen.insert(modules.paths[i]))
                outcome.dependencies.push_back({.path = modules.paths[i], .revision = modules.revisions[i]});
        outcome.shader
            = make_failed_shader(cc::format("preprocessing '{}' failed: {}", label, preprocessed.error().to_string()));
        return;
    }
    // Once per library, a cached result's included: one source's warnings come back for every entry point and format built from it.
    auto const name = label.empty() ? cc::string_view("<sgl>") : label;
    for (auto const& w : preprocessed.value().warnings)
        if (_logged_warnings.lock([&](cc::set<cc::string>& logged)
                                  { return logged.insert(cc::format("{}\n{}", name, w)); }))
            CC_LOG_WARNING("SGL warns of '{}' {}: {}", name, entry_point, w);
    // A preferred native route that fell back is no fault, but nobody should run on DXC without being able to tell.
    if (auto const& gap = preprocessed.value().native_gap; !gap.empty())
        if (_logged_warnings.lock([&](cc::set<cc::string>& logged)
                                  { return logged.insert(cc::format("{}\n{}\nnative: {}", name, entry_point, gap)); }))
            CC_LOG_INFO("SGL compiles '{}' {} through DXC: it holds {}", name, entry_point, gap);

    for (auto& path : preprocessed.value().used_modules)
    {
        if (!seen.insert(path))
            continue;
        auto revision = file_revision::none;
        for (auto i = isize(0); i < modules.paths.size(); ++i)
            if (modules.paths[i] == path)
                revision = modules.revisions[i];
        outcome.dependencies.push_back({.path = cc::move(path), .revision = revision});
    }

    desc.source = cc::move(preprocessed.value().source);
    desc.bytecode = cc::move(preprocessed.value().bytecode);
    auto pending = cc::optional<sgl_interface>();
    if (preprocessed.value().stated.has_value())
    {
        desc.required_features = preprocessed.value().stated.value().required_features.value_or(sg::feature_set());
        // what SGL wrote is a stage of its own where it wrote a polyfilled mesh stage's half (CHK-524)
        desc.stage = preprocessed.value().stated.value().stage;
        pending = sgl_interface{.shader = cc::move(preprocessed.value().stated.value()),
                                .declared = cc::move(preprocessed.value().declared_bindings),
                                .layouts = cc::move(preprocessed.value().layouts),
                                .compiler = compiler,
                                .label = cc::string::create_copy_of(label)};
        // A module's target set is named after its module, which needs no package to say where its type is: the
        // generated `sgl_modules::m::s` names it wherever it was generated.
        auto& target_set = pending.value().shader.target_set;
        if (target_set.contains('.'))
        {
            target_set.replace_all(".", "::");
            target_set = cc::format("sgl_modules::{}", target_set);
        }
        else if (!target_set.empty())
            target_set = file_namespace.empty() ? cc::string() : cc::format("{}::{}", file_namespace, target_set);
    }
    // A preprocessor that renamed the entry point says so, and the compile has to ask for the name the text declares.
    if (!preprocessed.value().entry_point.empty())
        desc.entry_point = cc::move(preprocessed.value().entry_point);
    for (auto& arg : preprocessed.value().dxc_args)
        desc.dxc_args.push_back(cc::move(arg));

    // Between the flatten and the compile, because a group's numbering is defined over one flattened translation
    // unit, and because a decorating compiler could be displaced by any later add_compiler for the same edge.
    // It also keeps the compiler's cache key honest: everything the rewrite depends on is folded into the source
    // it hashes.
    // The pass reads HLSL's binding attributes, so a WGSL module, which states its own addresses, never goes through it.
    // Neither does SGL's text, which carries its final addresses on every target.
    // Skipped, DXC numbers the registers itself and puts every group in space 0 and set 0, which a one-group shader
    // cannot tell apart from the right answer.
    auto const is_hlsl_text = compiler->source_language() == shader_language::hlsl;
    if (is_hlsl_text)
    {
        auto rewritten = rewrite_binding_groups(desc.source, format);
        if (rewritten.has_error())
        {
            outcome.shader = make_failed_shader(
                cc::format("rewriting the bindings of '{}' failed: {}", label, rewritten.error().to_string()));
            return;
        }
        desc.source = cc::move(rewritten.value());
    }

    if (!key.has_value())
    {
        key = impl::bundle_key(language, format, stage, desc.entry_point, options, file_namespace, desc.source, {});
        if (auto bundled = impl::find_bundled_shader(key.value()); bundled.has_value())
        {
            outcome.shader = cc::make_async_from_value(cc::move(bundled.value()));
            return;
        }
    }
#if SLIB_FROZEN_SHADERS
    CC_LOG_INFO("'{}' ({}) is not in this binary's shader bundle, so it compiles now", label, entry_point);
#endif

    outcome.shader = compiler->compile(desc);
    if (pending.has_value())
        outcome.shader = with_interface(cc::move(outcome.shader), cc::move(pending.value()));
    if (impl::is_recording_shaders())
        outcome.shader = impl::recorded_shader(key.value(), cc::move(outcome.shader));
    _backlog.track(outcome.shader);
}
