#include "../backends/sg_backends.hh"

#include <clean-core/error/optional.hh>
#include <clean-core/streams/file_stream.hh>
#include <clean-core/string/format.hh>
#include <nexus/source_root.hh>
#include <nexus/test.hh>
#include <shaped-graphics/context/adapter_info.hh>
#include <shaped-graphics/context/known_issues.hh>

TEST("sg - every known issue names a reproduction under docs/bugs-external, once")
{
    auto const issues = sg::known_issues();
    REQUIRE(!issues.empty());
    for (auto i = 0; i < issues.size(); ++i)
    {
        auto const& issue = issues[i];
        CHECK(issue.affects != nullptr).dump("id", issue.id);
        CHECK(!issue.symptom.empty()).dump("id", issue.id);
        for (auto j = 0; j < i; ++j)
            CHECK(issues[j].id != issue.id).dump("id", issue.id);
        auto const readme = cc::format("{}/docs/bugs-external/{}/readme.md", nx::source_root(), issue.id);
        CHECK(cc::file_read_stream_adapter::open(readme).has_value()).dump("missing", readme);
    }
}

TEST("sg - an NVIDIA GPU's release reads the same on every backend, and a release is read for NVIDIA's alone",
     no_scheduler)
{
    auto releases = 0;
    auto first = cc::optional<sg::driver_release>();
    for (auto& factory : sg_test::context_factories())
    {
        auto created = factory.create_for_test();
        if (created.has_error())
            continue;
        auto const& adapter = created.value()->metrics.adapter();
        auto const is_nvidia = adapter.vendor_id == 0x10de && !adapter.is_software;
        // metal and webgpu read no release, NVIDIA's GPU or not
        if (factory.backend != "dx12" && factory.backend != "vulkan")
        {
            CHECK(!adapter.release.has_value()).dump("backend", factory.backend);
            continue;
        }
        CHECK(adapter.release.has_value() == is_nvidia).dump("backend", factory.backend).dump("adapter", adapter.name);
        if (!adapter.release.has_value())
            continue;
        ++releases;
        CHECK(adapter.release.value().major >= 300)
            .dump("backend", factory.backend)
            .dump("major", adapter.release.value().major);
        CHECK(adapter.release.value().minor < 100)
            .dump("backend", factory.backend)
            .dump("minor", adapter.release.value().minor);
        if (!first.has_value())
            first = adapter.release;
        CHECK(adapter.release.value() == first.value())
            .dump("backend", factory.backend)
            .dump("major", adapter.release.value().major)
            .dump("minor", adapter.release.value().minor);
    }
    if (releases == 0)
        SKIP("no NVIDIA GPU on a dx12 or vulkan context here");
}
