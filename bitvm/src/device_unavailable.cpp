#include "bitvm/audio_output.hpp"

namespace bitvm
{

std::expected<std::unique_ptr<AudioBackend>, BackendError>
open_device_output (AudioOutputConfig) {
    return std::unexpected (BackendError{ "this build has no audio device backend" });
}

}  // namespace bitvm
