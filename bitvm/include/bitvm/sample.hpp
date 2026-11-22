#pragma once

#include <vector>
#include "bitvm/engine.hpp"

namespace bitvm
{
struct LoadedSample {
    std::vector<float> samples;
    std::uint32_t      frames;
    std::uint16_t      channels;
    std::uint32_t      sample_rate;
};

std::expected<LoadedSample, EngineError>
read_sample (const proto::BufLoad& request, std::uint64_t byte_limit);
}  // namespace bitvm
