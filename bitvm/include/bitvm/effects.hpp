#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace bitvm
{

// delay lengths and storage are prepared before a voice reaches the renderer.
class ReverbLayout {
public:
    explicit ReverbLayout (std::uint32_t sample_rate) noexcept;
    std::uint32_t samples () const noexcept;
    float         process (
        std::span<float> memory,
        std::uint64_t    frame,
        float            input,
        float            feedback,
        float            mix
    ) const noexcept;

private:
    std::array<std::uint32_t, 6> lengths_;
};

float delay_sample (
    std::span<float> memory,
    std::uint64_t    frame,
    float            signal,
    float            seconds,
    float            feedback
) noexcept;
float finite_sample (double value) noexcept;

}  // namespace bitvm
