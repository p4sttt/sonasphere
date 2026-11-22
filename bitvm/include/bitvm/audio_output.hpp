#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>

namespace bitvm
{

struct AudioOutputConfig {
    std::uint32_t sample_rate = 48000;
    std::uint16_t channels    = 2;
    std::uint16_t block_size  = 64;
};

struct BackendError {
    std::string message;
};

/// estimated time until the next written frame is heard, and cumulative device underruns.
struct OutputTiming {
    std::int64_t  delay_ns    = 0;
    std::uint64_t xruns       = 0;
    std::int64_t  observed_ns = 0;
};

/// write, timing and finish run on the output driver outside the dsp callback.
class AudioBackend {
public:
    explicit AudioBackend (AudioOutputConfig config = {}) : config_ (config) {}
    virtual OutputTiming
    timing () noexcept {
        return {};
    }
    virtual ~AudioBackend () = default;
    virtual const AudioOutputConfig&
    output_config () const noexcept {
        return config_;
    }
    virtual std::expected<void, BackendError> write (std::span<const float> samples) = 0;
    virtual std::expected<void, BackendError> finish ()                              = 0;

protected:
    AudioOutputConfig config_;
};

/// opens the system's default playback device for interleaved float32 output.
/// write may block until the device has room. finish drains the last frames.
[[nodiscard]] std::expected<std::unique_ptr<AudioBackend>, BackendError> open_device_output (
    AudioOutputConfig config
);

}  // namespace bitvm
