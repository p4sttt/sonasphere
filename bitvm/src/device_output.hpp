#pragma once

#include "bitvm/audio_output.hpp"

namespace bitvm::detail
{

template <typename Device>
std::expected<std::unique_ptr<AudioBackend>, BackendError>
open_output (AudioOutputConfig config) {
    if (config.sample_rate == 0 || config.sample_rate > 768000 || config.channels == 0 ||
        config.channels > 64 || config.block_size == 0) {
        return std::unexpected (BackendError{ "invalid audio device format" });
    }
    auto output = std::make_unique<Device> (config);
    if (auto opened = output->open(); !opened) {
        return std::unexpected (opened.error());
    }
    return output;
}

}  // namespace bitvm::detail
