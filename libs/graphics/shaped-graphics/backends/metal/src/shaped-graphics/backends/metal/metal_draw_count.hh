#pragma once

#include <clean-core/container/vector.hh>
#include <clean-core/error/result.hh>
#include <clean-core/thread/mutex.hh>
#include <shaped-graphics/backends/metal/fwd.hh>
#include <shaped-graphics/backends/metal/metal_common.hh>
#include <shaped-graphics/fwd.hh>

/// Which of the backend's own draws a pipeline of `metal_draw_count_system` is.
enum class sg::backend::metal::metal_draw_count_stage
{
    encode, ///< writes a command a record
    copy,   ///< copies the records the count runs and blanks the rest
    plan,   ///< writes each chunk's range and encoding draw
};

/// What one `draw_indexed_indirect_count` runs from: an indirect command buffer and the range it executes.
struct sg::backend::metal::metal_draw_count_lease
{
    MTL::IndirectCommandBuffer* commands = nullptr;
    /// Eight bytes, an `MTLIndirectCommandBufferExecutionRange` the encoding draw writes and the execution reads.
    MTL::Buffer* range = nullptr;
    /// The commands `commands` holds, a power of two; a draw of more records runs them in chunks of as many.
    isize capacity = 0;
};

/// What metal needs to draw a GPU-written count of indexed draws: the encoding pipelines and a pool of indirect command buffers.
///
/// **Metal has no draw taking a count buffer**, so a draw encodes its records into an indirect command buffer and runs
/// the range it wrote, `{0, min(count, max_count)}`, with `executeCommandsInBuffer`.
/// The encoding is a draw of the backend's own inside the same pass: its vertex stage, rasterization off, writes one
/// command a record, so the scope is not split around a dispatch.
///
/// **The commands inherit everything but the draw's own parameters**: the pipeline, the depth-stencil and raster state,
/// and the argument table, which carries the groups, the inline constants, the vertex buffers and the debug window.
/// Each command names the bound index buffer and its format, since Metal's indexed draw takes them per draw.
/// A pipeline no indirect command buffer may run under, one whose layout binds a sampler, draws every record instead,
/// the encoding having copied those the count runs and blanked the rest.
///
/// **A buffer holds 16384 commands at most**, since Metal keeps about 700 bytes for each, drawn or not.
/// A draw whose `max_count` is larger encodes a chunk, runs it and encodes the next over it, a barrier between each,
/// after one more draw planned every chunk from the count, so a chunk past it costs an empty draw and an empty range.
///
/// **The buffers are pooled context-wide, by capacity**: a render encoder leases one for all its draws, and the epoch it recorded in hands it back once retired.
/// Each draw encodes over the one before it, a barrier between, so what a frame holds grows with its passes and not its draws.
/// A pooled buffer stays resident until shutdown, so a lease costs no residency change.
///
/// Safe from any thread.
class sg::backend::metal::metal_draw_count_system
{
public:
    /// The render pipeline whose vertex stage does `stage`, for a pass of `sample_count` samples and `view_count` views.
    /// `copy` is for a bound pipeline no indirect command buffer may run under.
    /// Built on first use; an error is the compiler's.
    [[nodiscard]] cc::result<MTL::RenderPipelineState*> encoder(MTL::Device* device,
                                                                MTL4::Compiler* compiler,
                                                                int sample_count,
                                                                int view_count,
                                                                metal_draw_count_stage stage);

    /// The commands a lease for `max_count` records holds: a power of two, at most what one buffer may.
    [[nodiscard]] static isize capacity_for(isize max_count);

    /// Command and range buffers for `max_count` records, or a chunk of them where they are more than a buffer holds, from the pool or newly made and declared resident.
    [[nodiscard]] cc::result<metal_draw_count_lease> lease(MTL::Device* device,
                                                           metal_residency_set& residency,
                                                           isize max_count);

    /// Returns a lease to the pool; called once the epoch that used it retired.
    void give_back(metal_draw_count_lease lease);

    /// Releases every pipeline and buffer, after the epochs drained and before the residency set goes.
    void shutdown(metal_residency_set& residency);

private:
    struct encoder_entry
    {
        int sample_count = 1;
        int view_count = 1;
        metal_draw_count_stage stage = metal_draw_count_stage::encode;
        MTL::RenderPipelineState* state = nullptr;
    };

    struct state
    {
        cc::vector<encoder_entry> encoders;
        cc::vector<metal_draw_count_lease> free;
        /// Every lease made, so shutdown finds those a dropped context never gave back.
        cc::vector<metal_draw_count_lease> made;
    };

    cc::mutex<state> _state;
};
