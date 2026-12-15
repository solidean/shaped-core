#pragma once

#include <clean-core/error/result.hh>
#include <clean-core/thread/mutex.hh>
#include <shaped-graphics/backends/metal/fwd.hh>
#include <shaped-graphics/backends/metal/metal_common.hh>

/// The compute pipeline that gathers one 32-bit word from each of a run of strided records into a packed array.
///
/// A TLAS built from GPU-written instances takes each record's hit-group offset this way, in one dispatch rather than
/// one copy a record.
/// Built on first use and kept until shutdown.
///
/// Safe from any thread.
class sg::backend::metal::metal_offset_gather
{
public:
    /// The pipeline, built on first use; an error is the compiler's.
    [[nodiscard]] cc::result<MTL::ComputePipelineState*> pipeline(MTL::Device* device, MTL4::Compiler* compiler);

    /// Releases the pipeline, after the epochs drained.
    void shutdown();

private:
    struct state
    {
        MTL::ComputePipelineState* pipeline = nullptr;
    };
    cc::mutex<state> _state;
};

/// What the gather reads at the debug window's slot; the MSL twin is `sg_offset_gather_params`, field for field.
struct sg::backend::metal::metal_offset_gather_params
{
    u64 source;      // the first record's word
    u64 destination; // the first packed word
    u32 count;
    u32 stride; // in bytes, a multiple of 4
};
