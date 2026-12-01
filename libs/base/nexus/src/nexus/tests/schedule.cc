#include "schedule.hh"

#include <clean-core/common/assert.hh>
#include <clean-core/common/hash.hh>
#include <clean-core/common/time.hh>
#include <clean-core/container/span.hh>
#include <clean-core/platform/console.hh>
#include <clean-core/string/glob.hh>
#include <clean-core/string/print.hh>
#include <clean-core/string/string_view.hh>
#include <clean-core/thread/thread.hh>
#include <nexus/args/args.hh>
#include <nexus/fwd.hh> // also what puts the bare sized aliases in scope inside nx

#include <string_view> // std::string_view: streams a cc::string into std::ostream

using namespace cc::primitive_defines;

namespace
{
// cc::string is not std::ostream-streamable, so view it as a std::string_view.
std::string_view as_sv(cc::string_view s)
{
    return std::string_view(s.data(), size_t(s.size()));
}

// Catch2's own escaping rule: a backslash makes the NEXT character literal, whatever it is.
// So `\[tag\]` is the name `[tag]`, and `\\` is one backslash.
//
// Catch2's TestSpecParser does exactly this rather than special-casing brackets, and a filter that
// round-trips through an IDE has to mean the same thing on both sides.
// A trailing lone backslash has nothing to escape and stays as typed.
cc::string unescape_catch2(cc::string_view text)
{
    auto out = cc::string();
    for (isize i = 0; i < text.size(); ++i)
    {
        if (text[i] == '\\' && i + 1 < text.size())
            ++i;

        out += text[i];
    }

    return out;
}

// Decimal, no sign, no whitespace; -1 for anything else, including an empty view.
int parse_count(cc::string_view s)
{
    if (s.empty())
        return -1;

    int value = 0;
    for (auto const c : s)
    {
        if (c < '0' || c > '9')
            return -1;
        value = value * 10 + (c - '0');
        if (value > 4096) // far past any plausible job count, and it keeps the accumulate from overflowing
            return -1;
    }
    return value;
}

// Does one glob select `path`? Both sides are already normalized, and matching folds case — a path is a path,
// and the recorded file is spelled however the compiler was invoked.
//
// A pattern is also tried as a path *suffix*, which is what lets a bare filename or a repo-relative fragment
// select against the absolute path a test declaration carries.
// A pattern naming no wildcard tail additionally stands for its subtree, so a directory selects everything under it.
bool path_matches_glob(cc::string_view pattern, cc::string_view path)
{
    // Both sides are normalized by their callers — once per filter and once per test, rather than once per pairing.
    constexpr auto k_options = cc::flags(cc::glob_option::ignore_case);

    auto const p = cc::glob_normalize_path(pattern);
    if (p.empty())
        return false;

    auto const anchored = cc::string("**/") + p;
    if (cc::glob_matches(p, path, k_options) || cc::glob_matches(anchored, path, k_options))
        return true;

    if (!cc::string_view(p).ends_with('*'))
        return cc::glob_matches(p + "/**", path, k_options) || cc::glob_matches(anchored + "/**", path, k_options);

    return false;
}

// True if any non-empty filter selects `file`, the source path a declaration recorded.
bool any_file_matches(cc::span<cc::string const> filters, char const* file)
{
    if (file == nullptr)
        return false;

    auto const path = cc::glob_normalize_path(file);
    for (auto const& filter : filters)
        if (!filter.empty() && path_matches_glob(filter, path))
            return true;

    return false;
}

// True if any non-empty filter is a substring of `name`.
bool any_name_matches(cc::span<cc::string const> filters, cc::string_view name)
{
    for (auto const& filter : filters)
        if (!filter.empty() && name.contains(filter))
            return true;

    return false;
}

// Element-wise equality of two section paths (cc::vector has no operator==).
bool same_path(cc::span<cc::string const> a, cc::span<cc::string const> b)
{
    if (a.size() != b.size())
        return false;
    for (isize i = 0; i < a.size(); ++i)
        if (cc::string_view(a[i]) != cc::string_view(b[i]))
            return false;
    return true;
}
} // namespace

namespace
{
// The Catch2 compat flags are about which arguments were SEEN, not what they were set to: the values of
// --reporter, --verbosity and --durations are consumed and deliberately ignored.
struct cli_state
{
    bool has_list_tests = false;
    bool has_xml_reporter = false;
    bool explicit_bucket = false;

    cc::vector<cc::string> positionals;
    cc::vector<cc::string_view> unknown;
    cc::vector<cc::string_view> passthrough;
    cc::string test_args_line;
    cc::string shard;
    bool help = false;
};

// The whole CLI, in one place.
// Shared by the parse and by --help, so the two cannot describe different programs — which is exactly what
// the hand-written help block this replaced had drifted into.
nx::args_builder build_cli(nx::test_schedule_config& config, cli_state& state)
{
    using nx::filter_mode;
    namespace config_ns = nx::config;

    auto args = nx::args({
        .name = "nexus",
        .description = "Unified test, fuzz, benchmark, and app runner for modern C++",

        // C++ TestMate identifies a Catch2-compatible binary by running --help and scanning
        // its output for this version string.
        // Changing or dropping it silently stops an IDE from discovering any test in this binary.
        // libs/base/nexus/docs/catch2-runner-compat.md is the contract.
        .help = "Compatible with Catch2 v3.11.0 in some args",
    });

    // Anything unrecognized is a filter, which is what nexus has always done, and what lets a test whose
    // name begins with a dash be selected at all.
    args.allow_unknown(state.unknown);
    args.no_auto_completion();

    args.positional("FILTER", state.positionals,
                    {.desc = "run only tests whose name contains this, or whose source file matches it"});

    // Declared rather than left to the built-ins, because the harness decides to print and exit — but the
    // PARSER is what recognizes them, so `--` and --test-args can carry a --help through to the test.
    args.action({"h"}, [&state] { state.help = true; }, "show this help and exit");
    args.action({"help"}, [&state] { state.help = true; }, "show this help and exit");

    args.arg({"v"}, config.verbose, "print the schedule before running it");
    args.arg({"c"}, config.section_filters, {.desc = "run only sections matching this name", .metavar = "NAME"});

    args.arg({"seed"}, config.seed,
             {.desc = "the run seed: test order, invocation order and every nx::test_seed derive from it; drawn from "
                      "the clock and printed when not given",
              .metavar = "N"});

    args.arg({"j", "jobs"}, config.jobs,
             {.desc = "how many tests may run at once; 0 means one per hardware thread",
              .metavar = "N",
              .validate = nx::arg::at_least(0)});

    args.group("selection");
    args.action(
        {"tests"}, [] {},
        "run tests: without a selector like this one, a binary runs its default app or command, or lists what "
        "it holds");
    args.action(
        {"apps"},
        [&]
        {
            config.selected_bucket = config_ns::test_bucket::app;
            state.explicit_bucket = true;
        },
        "sweep the app bucket");
    args.action(
        {"commands"},
        [&]
        {
            config.selected_bucket = config_ns::test_bucket::command;
            state.explicit_bucket = true;
        },
        "sweep the command bucket");
    args.action(
        {"manual"},
        [&]
        {
            config.selected_bucket = config_ns::test_bucket::manual;
            state.explicit_bucket = true;
        },
        "sweep the manual bucket instead of the normal one");
    args.action(
        {"pgo-benchmarks"},
        [&]
        {
            config.selected_bucket = config_ns::test_bucket::pgo_benchmark;
            state.explicit_bucket = true;
        },
        "sweep the pgo-benchmark bucket");
    args.action(
        {"benchmarks"},
        [&]
        {
            config.selected_bucket = config_ns::test_bucket::benchmark;
            state.explicit_bucket = true;
        },
        "sweep the benchmark bucket");
    args.action(
        {"examples"},
        [&]
        {
            config.selected_bucket = config_ns::test_bucket::example;
            state.explicit_bucket = true;
        },
        "sweep the example bucket");
    args.action(
        {"match-files"}, [&config] { config.mode = filter_mode::file; }, "read the filters as globs over source files");
    args.arg({"thorough"}, config.thorough, "run every test at full strength, however long that takes (nx::is_thorough)");
    args.arg({"smoke"}, config.smoke,
             "let a heavy test narrow to its smallest case, as check's other presets do (nx::is_smoke)");
    args.arg({"known-issues"}, config.run_known_issues,
             "run the tests a known external bug would skip, to see whether it still reproduces "
             "(nx::runs_known_issues)");
    args.arg({"watchdog"}, config.watchdog_secs,
             {.desc = "after this many seconds with no test starting or finishing, report the hung run and exit 4; 0 "
                      "turns it off",
              .metavar = "SECS",
              .validate = nx::arg::at_least(0.0)});
    args.arg({"deadline"}, config.deadline_secs,
             {.desc = "once the run has taken this many seconds, report it as a hung one, every stack and the "
                      "recording, and exit 4; "
                      "a runner that kills it past a timeout passes one a little short of it; 0 sets none",
              .metavar = "SECS",
              .validate = nx::arg::at_least(0.0)});
    args.arg({"stop-after"}, config.stop_after_secs,
             {.desc = "start no test once the run has taken this many seconds; the rest are skipped, saying why; 0 "
                      "runs every test",
              .metavar = "SECS",
              .validate = nx::arg::at_least(0.0)});
    args.arg({"fail-grace"}, config.fail_grace_secs,
             {.desc = "once a check has failed, start no test after this many seconds more; the rest are skipped, "
                      "saying why; 0 runs every test",
              .metavar = "SECS",
              .validate = nx::arg::at_least(0.0)});
    args.action({"match-names"}, [&config] { config.mode = filter_mode::name; }, "read the filters as test names only");
    args.arg({"shard"}, state.shard,
             {.desc = "run only shard K of N, 0-based, each test placed by a hash of its name; an aliased driver's "
                      "children are placed one by one",
              .metavar = "K/N"});

    args.group("recording");
    args.arg({"record"}, config.record_all, "bucket every test's cc::rec events, whatever its own config says");
    args.arg({"no-recording"}, config.no_recording, "leave cc::rec down for the whole run");
    args.arg(
        {"rec"}, config.rec_file,
        {.desc = "write a .ccrec of the whole run here: every instrumented scope, with no sampling", .metavar = "FILE"});
    args.arg({"log-rec"}, config.log_rec_file,
             {.desc = "write a compacted, compressed .ccrec of the whole run here, about a megabyte, for the run's "
                      "logs",
              .metavar = "FILE"});
    args.arg({"sample"}, config.sample_file,
             {.desc = "sample the run's threads, write its .ccrec here and print where the busy time went",
              .metavar = "FILE"});

    args.group("reports");
    args.arg({"junit-xml"}, config.junit_xml_file, {.desc = "also write a JUnit XML report here", .metavar = "FILE"});
    args.arg({"pgo-json"}, config.pgo_json_file, {.desc = "also write nx::pgo metrics here", .metavar = "FILE"});
    args.arg({"timings-json"}, config.timings_json_file,
             {.desc = "also write each test's wall-clock interval and thread here", .metavar = "FILE"});
    args.arg({"benchmark-json"}, config.benchmark_json_file,
             {.desc = "also write the full benchmark results here", .metavar = "FILE"});
    args.arg({"benchmark-verbose"}, config.benchmark_verbose, "full statistics under every benchmark row");
    args.arg({"benchmark-pin"}, config.benchmark_pin, "pin the run to one core before benchmarking");
    args.arg({"list-tests-json"}, config.list_tests_json_file,
             {.desc = "write a JSON listing of every test here (- for stdout) and exit", .metavar = "FILE"});
    args.arg({"list-hw-counters"}, config.list_hw_counters, "print the hardware counters this machine can read and exit");

    args.group("arguments for the test itself");
    args.arg(
        {"test-args"}, state.test_args_line,
        {.desc = "a command line for the selected test, reachable from it through nx::test_args()", .metavar = "LINE"});
    args.rest(state.passthrough, "ARGS", "the same, for everything after a bare --");

    args.group("Catch2 compatibility");
    args.action(
        {"list-tests"}, [&state] { state.has_list_tests = true; },
        "with --reporter, emit the XML listing an IDE discovers through");
    args.value_action({"reporter"}, [&state](cc::string_view) { state.has_xml_reporter = true; },
                      {.desc = "which reporter to use; the value is accepted and ignored", .metavar = "TYPE"});
    args.value_action({"verbosity"}, [](cc::string_view) {}, {.desc = "accepted and ignored", .metavar = "LEVEL"});
    args.value_action({"durations"}, [](cc::string_view) {}, {.desc = "accepted and ignored", .metavar = "YES/NO"});

    // Errors print themselves, as nx::args does everywhere else.
    // Only --help stays the harness's: nx::run intercepts it, because exiting is its call rather than ours.
    args.no_auto_help();
    return args;
}
} // namespace

namespace
{
/// The argument line this instance's body will see.
///
/// The run's --test-args wins over whatever nx::config::args declared, because replacement is the only
/// merge rule for two command lines that stays predictable.
/// It applies to EVERY selected test, which is worth knowing when a run selects more than one.
cc::vector<cc::string> args_for(nx::test_declaration const& decl, nx::test_schedule_config const& config)
{
    if (!config.test_args.empty())
        return config.test_args;

    if (decl.test_config.test_args == nullptr)
        return {};

    return nx::args_tokenize(decl.test_config.test_args);
}
} // namespace

nx::test_schedule_config nx::test_schedule_config::create_from_args(int argc, char** argv)
{
    auto config = test_schedule_config();

    // A real run uses every core unless --jobs says otherwise, which is the opposite of the struct's own default.
    // A suite that only passes one test at a time is hiding something, and the place to find that out is the ordinary run.
    // A hand-built config keeps schedule order, because a test that builds a schedule is usually asserting about it.
    config.jobs = 0;

    // The same asymmetry for order: a real run shuffles, by a seed from the clock that --seed replaces.
    // Both the steady clock and the cycle counter feed it, so two runs started in the same tick still differ.
    config.shuffle = true;
    config.seed = cc::hash_finalize(cc::combine_hash(u64(cc::current_time_steady_secs() * 1e9), cc::current_cycles()));

    auto state = cli_state();
    auto args = build_cli(config, state);
    config.parse_failed = !args.parse(argc, argv).ok();

    // Unrecognized tokens rejoin the filters, which is where they always went.
    for (auto const& token : state.unknown)
        state.positionals.push_back(cc::string(token));

    // One filter argument may carry several, comma-separated, which is the Catch2 convention.
    // A `\,` is an escaped comma rather than a separator, also as Catch2 has it.
    // Without it a test whose name contains a comma cannot be addressed at all, and an exact name is the only way to
    // select a test the schedule would otherwise skip.
    // Empty pieces are dropped: a filter that matches everything is never what a stray comma meant.
    for (auto const& value : state.positionals)
    {
        auto const arg = cc::string_view(value);
        cc::string filter;
        auto const flush = [&]
        {
            if (!filter.empty())
                config.filters.push_back(filter);
            filter.clear();
        };

        for (isize i = 0; i < arg.size(); ++i)
        {
            if (arg[i] == '\\' && i + 1 < arg.size() && arg[i + 1] == ',')
            {
                filter += ',';
                ++i; // the comma is data, not a separator
            }
            else if (arg[i] == ',')
                flush();
            else
                filter += arg[i];
        }
        flush();
    }

    // A malformed shard fails the run, since running some other subset than the one asked for is the one wrong answer.
    if (!state.shard.empty())
    {
        auto const text = cc::string_view(state.shard);
        auto const slash = text.find('/');
        auto const k = slash < 0 ? -1 : parse_count(text.subview({.offset = 0, .size = slash}));
        auto const n = slash < 0 ? -1 : parse_count(text.subview({.offset = slash + 1, .size = text.size() - slash - 1}));
        if (k < 0 || n < 1 || k >= n)
        {
            cc::eprintln("nexus: --shard wants K/N with 0 <= K < N, not '{}'", text);
            config.parse_failed = true;
        }
        else
        {
            config.shard_index = k;
            config.shard_count = n;
        }
    }

    // Everything after -- arrives already split; --test-args carries one string that still needs tokenizing.
    for (auto const& token : state.passthrough)
        config.test_args.push_back(cc::string(token));

    for (auto& token : nx::args_tokenize(state.test_args_line))
        config.test_args.push_back(cc::move(token));

    config.help_requested = state.help;

    config.is_catch2_xml_discovery = state.has_list_tests && state.has_xml_reporter;
    config.report_catch2_xml_results = state.has_xml_reporter && !state.has_list_tests;

    if (config.is_catch2_xml_discovery || config.report_catch2_xml_results)
    {
        for (auto& filter : config.filters)
            filter = unescape_catch2(filter);
    }

    // Without an explicit bucket flag, a filter may reach a test in another bucket; is_eligible decides that per test, on an exact name.
    config.allow_cross_bucket_naming = !state.explicit_bucket;

    return config;
}

cc::string nx::test_schedule_config::cli_help_text()
{
    // A throwaway config, because help describes the declaration rather than any particular parse.
    auto config = test_schedule_config();
    auto state = cli_state();
    auto args = build_cli(config, state);

    return args.help_text({.color = cc::console::color_enabled(), .width = cc::console::terminal_width().value_or(100)});
}

bool nx::test_schedule_config::filter_matches(test_declaration const& decl) const
{
    if (filters.empty())
        return true;

    if (matching_files)
        return any_file_matches(filters, decl.file);

    // Simple substring match for now
    return any_name_matches(filters, decl.name);
}

bool nx::test_schedule_config::name_matches_exact(test_declaration const& decl) const
{
    for (auto const& filter : filters)
        if (!filter.empty() && cc::string_view(decl.name) == cc::string_view(filter))
            return true;
    return false;
}

bool nx::test_schedule_config::is_eligible(test_declaration const& decl, bool named_exactly) const
{
    auto const& tc = decl.test_config;

    // Bucket and disabled are two independent gates, both keyed on the *exact* name; a substring filter opens neither.
    // `named_exactly` is that key: the test's own name for a direct match, the alias name for an alias fragment.
    // Filters themselves are applied by the caller.
    //  - a sweep selects exactly one bucket, and a test in another bucket runs only when named exactly AND no bucket flag was given.
    //    Under --manual the sweep is the manual bucket, period.
    //  - disabled is orthogonal: a disabled test runs when named exactly, or under bulk run_disabled_tests.
    if (tc.bucket != selected_bucket && !(allow_cross_bucket_naming && named_exactly))
        return false;

    // A manual test of another bucket, a manual benchmark say, runs within its bucket's sweep only when named exactly.
    if (tc.manual && tc.bucket != nx::config::test_bucket::manual && !named_exactly)
        return false;

    if (!tc.enabled && !run_disabled_tests && !named_exactly)
        return false;

    return true;
}

bool nx::test_schedule_config::in_shard(cc::string_view key) const
{
    if (shard_count <= 1)
        return true;

    // FNV-1a rather than cc's hash, so no library change ever moves a test to another shard.
    // Its low bits mix poorly over similar names, and a small modulus reads only those, hence the finalizer.
    auto h = u64(14695981039346656037ull);
    for (auto const c : key)
    {
        h ^= u64(u8(c));
        h *= 1099511628211ull;
    }
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 33;
    return int(h % u64(shard_count)) == shard_index;
}

bool nx::test_schedule_config::would_run(test_declaration const& decl) const
{
    return is_eligible(decl, name_matches_exact(decl)) && filter_matches(decl);
}

bool nx::test_schedule_config::alias_filter_matches(test_alias const& alias) const
{
    // Empty filters = a full sweep, which already runs every driver unscoped; do not expand aliases then.
    if (filters.empty())
        return false;

    if (matching_files)
        return any_file_matches(filters, alias.location.file_name());

    return any_name_matches(filters, alias.name);
}

bool nx::test_schedule_config::alias_matches_exact(test_alias const& alias) const
{
    for (auto const& filter : filters)
        if (!filter.empty() && cc::string_view(alias.name) == cc::string_view(filter))
            return true;
    return false;
}

void nx::test_schedule_config::resolve_filter_mode(test_registry const& registry)
{
    if (mode != filter_mode::name_or_file)
    {
        matching_files = mode == filter_mode::file;
        return;
    }

    // A full sweep has nothing to fall back from.
    if (filters.empty())
        return;

    for (auto const& decl : registry.declarations)
        if (any_name_matches(filters, decl.name))
            return;

    for (auto const& alias : registry.aliases)
        if (any_name_matches(filters, alias.name))
            return;

    matching_files = true;
}

nx::test_schedule nx::test_schedule::create(test_schedule_config const& config, test_registry const& registry)
{
    test_schedule schedule;
    schedule.registry = &registry;

    // Under --shard, a driver some alias names runs in every shard and shards its children, and any other test is placed whole.
    auto const sharded = config.shard_count > 1;
    auto const is_aliased_driver = [&](test_declaration const& decl)
    {
        for (auto const& alias : registry.aliases)
            for (auto const& frag : alias.fragments)
                if (frag.driver == &decl)
                    return true;
        return false;
    };

    for (auto const& decl : registry.declarations)
    {
        // Parametrized tests are inert: a sweep never schedules them; they run only via nx::invoke_tests.
        if (decl.is_invocable())
            continue;

        CC_ASSERT(decl.function.is_valid() || decl.is_async(), "invalid test decl");

        // Checked here rather than left to the order the config objects happen to be spelled in.
        // `owns_recorder` tears the recorder down for every thread at once, so a test holding it while another runs is
        // not a rule about this test — it breaks the other one.
        // Untagged exclusive specifically: a TAGGED one only excludes fellow tag holders, which leaves every other
        // test in the run free to be recording into a recorder this one is about to tear down.
        // main_thread does not count: it pins the thread and runs beside the shared phase, which is why EXAMPLE bakes exclusive() in.
        CC_ASSERT(!decl.test_config.owns_recorder || decl.test_config.exclusive_global,
                  "nx::config::owns_recorder requires an untagged nx::config::exclusive() — the recorder is "
                  "process-wide, so handing it to one test takes it away from every test running alongside it");
        CC_ASSERT(!decl.test_config.owns_recorder || !decl.test_config.recorded,
                  "nx::config::owns_recorder and nx::config::recorded are mutually exclusive — a test that owns the "
                  "recorder has no run recorder to be bucketed into");

        if (!config.would_run(decl))
            continue;

        auto const driver = sharded && is_aliased_driver(decl);
        if (sharded && !driver && !config.in_shard(decl.name))
            continue;

        schedule.instances.push_back(test_instance{
            .declaration = &decl,
            .registry = &registry,
            .shards_children = driver,
            .args = args_for(decl, config),
        });
    }

    // Aliases act purely as filters: a matched alias name selects (driver, section-path) leaves to run.
    // Every matched fragment sharing a driver is grouped into that driver's ONE instance, whose scope set is the union of their paths.
    // The bucket and disabled gates still apply, keyed on the *alias* name, so reaching a manual driver through one of its aliases takes that alias's exact name.
    //
    // A fragment is dropped when its target run is already covered, so nothing executes twice:
    //  - the driver is already scheduled *unscoped* (matched directly by name) — that run drives every
    //    invocable, including this fragment's, so any scoped instance is redundant;
    //  - its exact (driver, section path) is already in the driver's scope set (two aliases sharing a fragment).
    for (auto const& alias : registry.aliases)
    {
        if (!config.alias_filter_matches(alias))
            continue;

        bool const named_exactly = config.alias_matches_exact(alias);

        for (auto const& frag : alias.fragments)
        {
            if (frag.driver == nullptr)
                continue;

            // Each fragment carries its own driver, so the gate is per-driver; only the exact-name key is
            // shared across the alias.
            if (!config.is_eligible(*frag.driver, named_exactly))
                continue;

            // Covered by an unscoped run of this driver? then everything under it runs already.
            bool covered_unscoped = false;
            for (auto const& inst : schedule.instances)
                if (inst.declaration == frag.driver && inst.section_scopes.empty())
                {
                    covered_unscoped = true;
                    break;
                }
            if (covered_unscoped)
                continue;

            // Find (or create) the single scoped instance for this driver, then add this path (deduped).
            test_instance* scoped = nullptr;
            for (auto& inst : schedule.instances)
                if (inst.declaration == frag.driver && !inst.section_scopes.empty())
                {
                    scoped = &inst;
                    break;
                }
            if (scoped == nullptr)
            {
                schedule.instances.push_back(test_instance{.declaration = frag.driver,
                                                           .registry = &registry,
                                                           .shards_children = sharded,
                                                           .args = args_for(*frag.driver, config)});
                scoped = &schedule.instances.back();
            }

            bool already = false;
            for (auto const& path : scoped->section_scopes)
                if (same_path(path, frag.section_path))
                {
                    already = true;
                    break;
                }
            if (!already)
                scoped->section_scopes.push_back(frag.section_path);
        }
    }

    // Views last, once `args` has stopped growing and the instance vector has stopped reallocating.
    // Taken any earlier they would point into a moved-from buffer, and cc::string's small-string
    // optimization makes that the kind of dangling nothing reports.
    for (auto& instance : schedule.instances)
        instance.rebuild_arg_views();

    return schedule;
}

void nx::test_instance::rebuild_arg_views()
{
    arg_views.clear();
    arg_views.reserve(args.size());
    for (auto const& arg : args)
        arg_views.push_back(arg);
}

void nx::test_schedule::print() const
{
    cc::println("test schedule:");
    for (auto const& instance : instances)
        cc::println("  - \"{}\"", as_sv(instance.declaration->name));
}
