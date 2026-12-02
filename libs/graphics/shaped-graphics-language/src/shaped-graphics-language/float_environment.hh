#pragma once

#include <shaped-graphics-language/fwd.hh>

namespace sgl
{
/// While it lives, the calling thread computes floats in IEEE 754's default environment: rounded to nearest, ties to
/// even, denormals kept as operands and as results, and no exception trapped; the environment it found comes back when
/// it ends, so scopes nest.
/// Every entry point that folds or evaluates constants holds one (EVAL-153): what a host thread set, flush to zero,
/// denormals are zero or another rounding, changes no value SGL computes.
/// On a host whose floats have no such state to set, WebAssembly's, it does nothing.
class ieee_float_scope
{
public:
    ieee_float_scope();
    ~ieee_float_scope();
    ieee_float_scope(ieee_float_scope const&) = delete;
    ieee_float_scope& operator=(ieee_float_scope const&) = delete;

private:
    u64 _saved = 0;
};
} // namespace sgl
