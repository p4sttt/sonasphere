#pragma once

#include "sona/client.hpp"

namespace sona
{
enum class MidiMessage : std::uint8_t {
    clock = 0xf8,
    start = 0xfa,
    stop  = 0xfc
};
struct MidiPort {
    std::string id, name;
};
class MidiOutput {
public:
    virtual ~MidiOutput ()                          = default;
    virtual Result<void> send (MidiMessage message) = 0;
};

Result<std::vector<MidiPort>>       midi_outputs ();
Result<std::unique_ptr<MidiOutput>> open_midi_output (std::string_view id);
}  // namespace sona
