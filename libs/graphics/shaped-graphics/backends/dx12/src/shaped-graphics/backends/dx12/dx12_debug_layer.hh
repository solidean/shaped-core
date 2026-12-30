#pragma once

// What the D3D12 debug layer gets wrong, and sg therefore keeps from a context's message listener.
// The message itself is matched in dx12_context.create.cc, beside the callback that receives it.

namespace sg::backend::dx12
{
class compacted_refit_scope;
}

/// Held around the refit of a compacted BLAS, which Windows' own debug layer reports as writing past its buffer.
///
/// It measures an update against the size of a fresh build, where the DXR spec asks for its source's own:
/// docs/bugs-external/d3d12-debug-layer-measures-compacted-refit-as-build.
/// The Agility SDK's layer does not, so the scope stays closed on that runtime.
/// tests/dx12-compacted-refit-layer-test.cc fails once Windows' layer has the fix too, and then this may go.
/// The runtime raises the message on the recording thread, inside the call, so the scope is that thread's.
/// Does not nest.
class sg::backend::dx12::compacted_refit_scope
{
public:
    /// Opens the scope only where `is_compacted`, so the caller needs no branch.
    explicit compacted_refit_scope(bool is_compacted) { s_is_open = is_compacted; }
    ~compacted_refit_scope() { s_is_open = false; }

    compacted_refit_scope(compacted_refit_scope const&) = delete;
    compacted_refit_scope& operator=(compacted_refit_scope const&) = delete;

    /// Whether this thread is inside such a refit.
    [[nodiscard]] static bool is_open() { return s_is_open; }

private:
    static inline thread_local bool s_is_open = false;
};
