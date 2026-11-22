#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#include "bitvm/audio_output.hpp"
#include "bitvm/engine.hpp"

namespace bitvm
{

/// stores interleaved samples in memory, or streams ieee float32 riff/wave to a file.
class OfflineBackend final : public AudioBackend {
public:
    explicit OfflineBackend (const EngineConfig& config);
    OfflineBackend (const EngineConfig& config, std::filesystem::path output);
    std::expected<void, BackendError> write (std::span<const float> samples) override;
    std::expected<void, BackendError> finish () override;
    const std::vector<float>&         samples () const noexcept;
    std::uint64_t                     frames () const noexcept;

private:
    std::expected<void, BackendError> open_file ();
    std::expected<void, BackendError> write_header ();
    std::filesystem::path             output_;
    std::ofstream                     file_;
    std::vector<float>                samples_;
    std::uint64_t                     frames_      = 0;
    bool                              file_output_ = false;
    bool                              finished_    = false;
};

}  // namespace bitvm
