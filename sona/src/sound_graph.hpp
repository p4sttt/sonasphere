#pragma once
#include "value.hpp"

namespace sona::lang
{
struct Routing {
    std::optional<size_t> bus;
    size_t                group;
};
struct BuiltSound {
    Trigger trigger;
    Real    audible;
    // the graph's timer is set for each launch, after enclosing clip boundaries are known.
    uint16_t lifetime, bounded;
};
struct SampleInfo {
    Real     seconds;
    unsigned channels;
    unsigned frames;
};
Real       effect_end (V owner, Real input_end);
SampleInfo inspect_sample (V sample);
BuiltSound build_sound (
    Scene&,
    V                     owner,
    Routing               output,
    std::optional<size_t> input,
    Real                  source_end,
    Real                  reference,
    Real                  bar,
    Real                  gate = 0
);
}  // namespace sona::lang
