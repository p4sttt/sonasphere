#include "bitvm/effects.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace bitvm
{

float
finite_sample (double value) noexcept {
    constexpr double kLimit = std::numeric_limits<float>::max();
    return std::isnan (value) ? 0.F : static_cast<float> (std::clamp (value, -kLimit, kLimit));
}

float
delay_sample (
    std::span<float> memory,
    std::uint64_t    frame,
    float            signal,
    float            seconds,
    float            feedback
) noexcept {
    const auto size  = memory.size();
    const auto lag   = static_cast<std::size_t> (std::clamp (
        std::round (static_cast<double> (seconds) * size),
        1.0,
        static_cast<double> (size)
    ));
    const auto write = frame % size;
    const auto wet   = memory[(write + size - lag) % size];
    memory[write]    = finite_sample (
        static_cast<double> (signal) +
        static_cast<double> (wet) * std::clamp (feedback, -0.99F, 0.99F)
    );
    return wet;
}

ReverbLayout::ReverbLayout (std::uint32_t sample_rate) noexcept {
    constexpr std::array kSeconds{ 0.0297, 0.0371, 0.0411, 0.0437, 0.005, 0.0017 };
    for (std::size_t i = 0; i < lengths_.size(); ++i) {
        lengths_[i] = std::max (1L, std::lround (sample_rate * kSeconds[i]));
    }
}

std::uint32_t
ReverbLayout::samples () const noexcept {
    return std::accumulate (lengths_.begin(), lengths_.end(), 0U);
}

float
ReverbLayout::process (
    std::span<float> memory,
    std::uint64_t    frame,
    float            input,
    float            feedback,
    float            mix
) const noexcept {
    double       wet  = 0;
    const double gain = std::clamp (feedback, 0.F, 0.95F);
    for (std::size_t i = 0; i < lengths_.size(); ++i) {
        auto&        cell     = memory[frame % lengths_[i]];
        const double previous = cell;
        if (i < 4) {
            cell = finite_sample (static_cast<double> (input) + gain * previous);
            wet += previous * 0.25;
        } else {
            const double output = previous - 0.5 * wet;
            cell                = finite_sample (wet + 0.5 * output);
            wet                 = output;
        }
        memory = memory.subspan (lengths_[i]);
    }
    return finite_sample (
        std::lerp (
            static_cast<double> (input),
            wet,
            static_cast<double> (std::clamp (mix, 0.F, 1.F))
        )
    );
}
}  // namespace bitvm
