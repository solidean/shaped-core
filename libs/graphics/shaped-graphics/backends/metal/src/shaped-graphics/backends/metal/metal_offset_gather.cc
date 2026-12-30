#include "metal_offset_gather.hh"


namespace sg::backend::metal
{
namespace
{
static_assert(sizeof(metal_offset_gather_params) == 24);
static_assert(k_debug_window_buffer_index == 30, "the gather's source names the debug window's slot");

constexpr char const* k_gather_source = R"msl(
#include <metal_stdlib>
using namespace metal;

struct sg_offset_gather_params
{
    device const uint* source;
    device uint* destination;
    uint count;
    uint stride;
};

kernel void sg_gather_offsets(constant sg_offset_gather_params& p [[buffer(30)]], uint i [[thread_position_in_grid]])
{
    if (i >= p.count)
        return;
    p.destination[i] = p.source[i * (p.stride / 4)];
}
)msl";
} // namespace

cc::result<MTL::ComputePipelineState*> metal_offset_gather::pipeline(MTL::Device* device, MTL4::Compiler* compiler)
{
    return _state.lock(
        [&](state& s) -> cc::result<MTL::ComputePipelineState*>
        {
            if (s.pipeline != nullptr)
                return s.pipeline;

            auto const scope = autorelease_scope();
            auto* const options = MTL::CompileOptions::alloc()->init();
            NS::Error* error = nullptr;
            auto* const library = device->newLibrary(ns_string(k_gather_source), options, &error);
            options->release();
            if (library == nullptr)
                return metal_error(error, "the offset gather did not compile");

            auto* const function = MTL4::LibraryFunctionDescriptor::alloc()->init();
            function->setLibrary(library);
            function->setName(ns_string("sg_gather_offsets"));
            auto* const descriptor = MTL4::ComputePipelineDescriptor::alloc()->init();
            descriptor->setComputeFunctionDescriptor(function);

            NS::Error* pipeline_error = nullptr;
            {
                auto const compile_guard = std::lock_guard(pipeline_compilation_lock());
                s.pipeline = compiler->newComputePipelineState(descriptor, nullptr, &pipeline_error);
            }
            descriptor->release();
            function->release();
            library->release();
            if (s.pipeline == nullptr)
                return metal_error(pipeline_error, "the offset gather's pipeline could not be built");
            return s.pipeline;
        });
}

void metal_offset_gather::shutdown()
{
    _state.lock(
        [](state& s)
        {
            if (s.pipeline != nullptr)
                s.pipeline->release();
            s.pipeline = nullptr;
        });
}
} // namespace sg::backend::metal
