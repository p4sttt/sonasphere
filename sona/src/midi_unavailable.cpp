#include "sona/midi.hpp"

namespace sona
{
Result<std::vector<MidiPort>>
midi_outputs () {
    return std::unexpected ("this build has no MIDI output backend");
}
Result<std::unique_ptr<MidiOutput>>
open_midi_output (std::string_view) {
    return std::unexpected ("this build has no MIDI output backend");
}
}  // namespace sona
