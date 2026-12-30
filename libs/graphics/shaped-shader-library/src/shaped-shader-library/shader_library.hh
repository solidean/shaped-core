#pragma once

#include <clean-core/container/set.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/string/string.hh>
#include <clean-core/thread/async.hh> // sg::async_compiled_shader is a cc::shared_async
#include <clean-core/thread/async_backlog.hh>
#include <clean-core/thread/atomic.hh>
#include <clean-core/thread/mutex.hh>
#include <clean-core/thread/threaded_actor.hh>
#include <shaped-graphics/binding/compiled_shader.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-shader-library/compiler/shader_compiler.hh>
#include <shaped-shader-library/filesystem/mount_table.hh>
#include <shaped-shader-library/fwd.hh>
#include <shaped-shader-library/impl/reload_watcher.hh>
#include <shaped-shader-library/shader_package.hh>

#include <memory>

namespace slib
{
struct reload_config;
struct compile_source_options;
} // namespace slib


/// Where a source that is not a file resolves its includes, and what it is called in an error.
/// See shader_library::compile_source.
struct slib::compile_source_options
{
    shader_language language = shader_language::hlsl;

    /// the virtual directory an `#include "..."` is looked for in first, before the mount root
    cc::string_view include_dir = {};

    /// what a preprocessing or compile error names, since there is no path to name
    cc::string_view label = "<generated>";

    /// what a source of the host's compiles with: for a context's, `add_context_options`
    cc::span<shader_option const> options = {};

    /// SGL: compile as a package that takes `SOFTWARE_TRACE` does, as a host's hit group of such a package's pipeline must
    bool software_trace = false;
};

/// How the reload watcher runs.
/// See shader_library::start_hot_reload.
struct slib::reload_config
{
    /// How long between rescans while polling.
    /// Ignored where the filesystem can notify: there is no interval then, the change itself is the trigger.
    double interval_ms = 200;

    /// Run no thread; nothing is scanned until you call poll_hot_reload().
    /// Forced on where the platform has no threads.
    /// It is what makes a reload deterministic — write a file, pump, acquire, done — which is how most of the reload tests run.
    bool unthreaded = false;

    /// Rescan on interval_ms even where the filesystem could notify.
    /// For exercising the fallback path deliberately; a real app has no reason to ask for it.
    bool force_polling = false;
};

/// Owns the shader packages a program uses: their filesystems, the compilers that build them, and the assets the generated symbols point at.
///
/// Not a singleton and not something call sites touch — build one at startup, register what you need, and forget it.
/// Everything after that goes through the generated package symbols:
///
///   slib::shader_library lib;
///   slib::add_available_compilers(lib);
///   lib.add_package(my::shaders::package());
///   ...
///   auto cs = my::shaders::vignette.compute.main->acquire(ctx);
///
/// The generated symbols are process-wide globals, so at most one library may exist at a time and a package may only be added once — both assert.
/// Those globals can also outlive the library, which is why an asset only weakly references it (see shader_asset's members).
///
/// Threading: the asset list is fixed once start_hot_reload has run — add_package asserts that.
/// acquire() is then safe from any thread.
/// The library must still outlive every acquire in flight: the weak reference reports a library that is already gone, not one being torn down under a live call.
class slib::shader_library
{
public:
    shader_library();
    ~shader_library();

    shader_library(shader_library const&) = delete;
    shader_library& operator=(shader_library const&) = delete;

    /// Registers a compilation edge (language -> format).
    /// Adding a second compiler for the same edge replaces the first.
    void add_compiler(std::unique_ptr<shader_compiler> compiler);

    /// Mounts `package` at its own name and writes its generated asset handles back.
    ///
    /// Mounts the embedded files, then a real_filesystem on the package's source_dir over them whenever that path is non-empty.
    /// A directory that is not there finds nothing, which is what lets a shipped build land on the embedded copy.
    /// A frozen build (`SLIB_FROZEN_SHADERS`) mounts the embedded files alone, so no shader is ever read from disk.
    void add_package(shader_package const& package);

    /// Mounts `fs` for the package instead of the default embedded+source pair.
    /// Tests pass a memory_filesystem, which is what makes a reload a write() rather than a sleep.
    void add_package(shader_package const& package, filesystem_handle fs);

    /// Mounts a filesystem at a virtual path — for shader sources that belong to no single package, like a shared include library.
    void mount(cc::string_view virtual_dir, filesystem_handle fs);

    /// Adds a directory of the mounted filesystem to the ones every SGL compile reads its modules from.
    /// An SGL package's own are added with it; this is for one that belongs to no package, as `mount` is for includes.
    /// Module names are the library's: two directories declaring one module make it one module of both their files.
    void add_module_dir(cc::string_view virtual_dir);

    /// Every `.sgl` file directly in a module directory, read now, which is what an SGL source's `use` reaches.
    /// The directories come in the order they were added, and each one's files sorted by name, so a diagnostic about the
    /// library never depends on the filesystem's order.
    [[nodiscard]] module_library read_modules() const;

    /// Starts fetching what each SGL compiler keeps across runs of the modules `read_modules` reads, where one keeps
    /// anything (`sgl_compiler_options::keeps_module_artifacts`); adding a package, a module directory or a compiler
    /// starts it too.
    /// Ready once every fetch answered: what an app awaits, while it loads, so its first compiles load their modules
    /// rather than check them; a compile never waits for it.
    [[nodiscard]] cc::shared_async<cc::unit> prefetch_modules() const;

    /// Starts watching every file the assets are built from, staging a recompile whenever one changes.
    /// Call after every add_package: the watcher walks the asset list, which registration grows.
    /// A frozen build (`SLIB_FROZEN_SHADERS`) has nothing on disk to watch, so there this does nothing.
    ///
    /// The filesystem notifies where it can, and the watcher is otherwise asleep; where it cannot, it rescans on `interval_ms`.
    ///
    /// A reload is staged, never applied in place: the recompile runs on the watcher and the next acquire promotes it, so a reload costs a consumer only the pointer swap.
    /// The first acquire of a format and option set is the exception: it reads, preprocesses and dispatches the compile on its caller's thread, off the asset's lock.
    /// A reload staged while that compile runs skips it, so the install flags the asset and the watcher's next scan stages that reload again.
    void start_hot_reload(reload_config config = {});

    /// Drives the watcher on the calling thread.
    /// A no-op unless hot reload was started unthreaded, so it is safe to call unconditionally every frame.
    ///
    /// Unthreaded, this *is* the recompile: it blocks for as long as the changed shaders take to build.
    /// That is the trade for having no thread.
    /// Where the filesystem notifies, a poll with nothing pending does no work at all.
    void poll_hot_reload();

    /// Whether the watcher is running.
    [[nodiscard]] bool is_hot_reloading() const { return _watcher != nullptr; }

    /// Whether a registered compiler connects `language` to `format`.
    [[nodiscard]] bool can_compile(shader_language language, sg::shader_format format) const;

    /// Every format some registered compiler can produce from `language`.
    [[nodiscard]] cc::vector<sg::shader_format> supported_formats(shader_language language) const;

    /// The assets registered so far, in package-declaration order.
    /// Fixed once hot reload has started — add_package asserts after that, so the watcher may hold on to this.
    [[nodiscard]] cc::span<shader_asset_handle const> assets() const { return _assets; }

    /// Everything mounted: the packages' sources plus any shared mounts.
    /// What shader paths resolve against.
    [[nodiscard]] mount_table const& filesystem() const { return _mounts; }

    /// The process-global reload counter (see slib::current_reload_generation) — a reader for consumers that hold a library.
    /// Bumped whenever any asset's shader is replaced by a reload; the coarse "something changed" check.
    /// Prefer an asset's own generation() when you can: this moves for shaders you never use.
    [[nodiscard]] u64 generation() const;

    // internal — the compile path an asset drives
public:
    /// What a compile produced: the async shader, plus every file it was built from, at the revision it read.
    struct compile_outcome
    {
        sg::async_compiled_shader shader;
        cc::vector<file_dependency> dependencies; ///< the source itself, each resolved include, each module file reached
    };

    /// Reads, preprocesses and compiles one shader for `format`, with `options` given to an SGL source's options.
    /// `file_namespace` is the source's `shader_definition::file_namespace`.
    /// A missing file, a missing compiler, or a compile error all come back as an async error on `shader` — never a throw.
    [[nodiscard]] compile_outcome compile_shader(cc::string_view virtual_path,
                                                 sg::shader_stage stage,
                                                 cc::string_view entry_point,
                                                 cc::string_view file_namespace,
                                                 sg::shader_format format,
                                                 cc::span<shader_option const> options = {}) const;

    /// Compiles HLSL (or whatever `opts.language` says) held in memory rather than mounted as a file.
    ///
    /// This is the door for shader text that was never authored: generated, downloaded, or typed into a UI.
    /// `compile_shader` cannot serve it — that one resolves the package owning a path, and a generated source is under none.
    /// Includes still resolve against the mount table, so generated code may pull in the hand-authored `.hlsli` files a package
    /// mounted.
    /// **An edit to one of those does NOT move a caller's cache key.** The generated source carries a literal `#include` line
    /// whose bytes never change when the file does, and `outcome.dependencies` — the only thing that knows what was pulled in —
    /// is not returned from here.
    /// So a generated permutation does not hot-reload on an include edit — issue: bug-sv-hit-group-module-reload.
    ///
    /// **slib adds no cache of its own at this seam** — which is not to say the path is uncached.
    /// A compiler that keeps its own cache still applies it here: DXC's and Metal's `shader_cache`, in-memory tier and
    /// lazily-opened persistent tier both, so a generated permutation built by either survives across runs.
    /// An SGL source's front end is cached as well, by the SGL edge's preprocess, which every SGL compile goes through.
    /// What slib does not add is a cache of the compiled shader keyed on the source text.
    /// A caller generating a source already has a better key for it — a material permutation, say — so the dedup belongs there.
    ///
    /// A missing compiler, a preprocessing failure, or a compile error all come back as an async error — never a throw.
    [[nodiscard]] sg::async_compiled_shader compile_source(cc::string_view source,
                                                           sg::shader_stage stage,
                                                           cc::string_view entry_point,
                                                           sg::shader_format format,
                                                           compile_source_options const& opts = {}) const;

    /// The language of the package that owns `virtual_path`.
    [[nodiscard]] shader_language language_of(cc::string_view virtual_path) const;

    void note_reload();

    /// Every shader this library handed out, from any compiler, so a caller can wait until none is still compiling.
    /// A node a compiler returned cold counts once something starts it.
    [[nodiscard]] cc::async_backlog const& backlog() const { return _backlog; }

    /// Tells the watcher an asset's dependency set moved, so it can seed the new paths and re-arm its watches.
    /// A first acquire records what a shader is built from on a consumer thread, which the watcher would otherwise never hear about.
    /// Cheap and safe to over-call.
    void note_dependencies_changed();

private:
    /// One registered package: its mount point and the language its sources are in.
    struct package_entry
    {
        cc::string name;
        shader_language language = shader_language::hlsl;
        bool software_trace = false;
        bool native_spirv = false;
        bool native_dxil = false;
    };

    [[nodiscard]] shader_compiler const* find_compiler(shader_language language, sg::shader_format format) const;
    [[nodiscard]] std::shared_ptr<shader_compiler const> find_shared_compiler(shader_language language,
                                                                              sg::shader_format format) const;

    /// The package that owns `virtual_path`.
    /// Every asset path lies under exactly one.
    [[nodiscard]] package_entry const& package_of(cc::string_view virtual_path) const;

    /// The shared body of `compile_shader` and `compile_source`: resolve includes, preprocess, rewrite bindings, compile.
    /// The two differ only in where the text came from and what its includes are searched against, so everything after that is here.
    /// `package_root` is empty for a source belonging to no package, which simply drops one search root.
    /// `file_namespace` is where the file's generated types stand, as the generator wrote it into the file's definitions;
    /// empty for such a source, and for any that is not SGL.
    void _compile_text(compile_outcome& outcome,
                       cc::string source,
                       cc::string_view label,
                       cc::string_view source_dir,
                       cc::string_view package_root,
                       cc::string_view file_namespace,
                       shader_language language,
                       sg::shader_stage stage,
                       cc::string_view entry_point,
                       sg::shader_format format,
                       cc::span<shader_option const> options = {},
                       bool software_trace = false,
                       bool native_spirv = false,
                       bool native_dxil = false) const;

    /// Alive-token handed to every asset as a weak reference, cleared first thing on destruction.
    /// Aliasing with a no-op deleter — it owns nothing, it only tracks whether we are still here.
    std::shared_ptr<shader_library> _alive;

    mount_table _mounts;
    /// Shared, so a compile still settling keeps the compiler it reads its layouts through, even once replaced.
    cc::vector<std::shared_ptr<shader_compiler const>> _compilers;
    cc::vector<shader_asset_handle> _assets;

    cc::vector<package_entry> _packages;

    /// The module directories, as virtual paths, and parallel to them the directory on disk each is, which a package
    /// listing an added one again is told apart by; empty where it is no directory on disk.
    cc::vector<cc::string> _module_dirs;
    cc::vector<cc::string> _module_sources;

    /// Mutable because compiling is const, and tracking what it handed out changes nothing a caller can observe.
    mutable cc::async_backlog _backlog = cc::async_backlog("slib.shader_library");

    /// The modules as read_modules last read them, kept while nothing reloads: a compile reads them all,
    /// and reading every file again for each compile was most of what compiling from a warm cache cost.
    /// Dropped by mounting, adding a package or a module directory; never kept, nor read, once hot reload runs, so an edit still lands.
    mutable cc::mutex<cc::optional<module_library>> _modules_kept
        = cc::mutex<cc::optional<module_library>>(cc::optional<module_library>());
    /// Whether hot reload runs, set before its watcher starts: read by compiles on any thread.
    cc::atomic<bool> _reloading = false;
    /// Every module file read from its mount as it is now, which read_modules keeps while nothing reloads.
    [[nodiscard]] module_library read_modules_now() const;

    /// The (label, warning) pairs this library has logged, each joined by a newline, which a label never holds.
    /// Per library rather than per process: tests run in parallel, and whether one sees a warning must not depend on what ran before it.
    mutable cc::mutex<cc::set<cc::string>> _logged_warnings = cc::mutex<cc::set<cc::string>>(cc::set<cc::string>());

    /// The reload watcher's actor, the flag that tells a sleeping poll loop to give up, and the wake a filesystem notification comes in through.
    /// Both are shared because the actor owns the impl and only hands it back once it has stopped.
    cc::unique_ptr<cc::threaded_actor<impl::check_now>> _watcher;
    std::shared_ptr<cc::atomic<bool>> _watcher_stopping;
    std::shared_ptr<cc::atomic<bool>> _watcher_poll_now;
    std::shared_ptr<impl::reload_wake> _wake;
};

namespace slib
{

/// The process-global shader-reload counter: it moves whenever any shader is reloaded, anywhere.
/// There is only ever one live shader_library, so a single global counter is enough.
/// It is `sg::reload_generation()`, so a consumer that already depends on shaped-graphics — a render routine, say — reads it without depending on slib.
/// Monotonic; only the fact that it changed is meaningful.
[[nodiscard]] u64 current_reload_generation();
} // namespace slib
