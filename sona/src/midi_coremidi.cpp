#include "sona/midi.hpp"
#include <CoreMIDI/CoreMIDI.h>

namespace sona
{
namespace
{
struct Output final : MidiOutput {
    MIDIClientRef   client{};
    MIDIPortRef     port{};
    MIDIEndpointRef destination{};
    SInt32          id{};
    ~Output () override {
        if (client)
            MIDIClientDispose (client);
    }
    Result<void>
    send (MidiMessage message) override {
        SInt32 current{}, offline{};
        if (MIDIObjectGetIntegerProperty (destination, kMIDIPropertyUniqueID, &current) ||
            current != id ||
            (!MIDIObjectGetIntegerProperty (destination, kMIDIPropertyOffline, &offline) &&
             offline))
            return std::unexpected ("MIDI destination disconnected");
        MIDIPacketList packets{};
        auto           byte   = static_cast<Byte> (message);
        auto           packet = MIDIPacketListInit (&packets);
        MIDIPacketListAdd (&packets, sizeof packets, packet, 0, 1, &byte);
        if (auto status = MIDISend (port, destination, &packets))
            return std::unexpected ("CoreMIDI send failed (" + std::to_string (status) + ")");
        return {};
    }
};
Result<std::unique_ptr<Output>>
client () {
    auto out = std::make_unique<Output>();
    if (auto status = MIDIClientCreate (CFSTR ("sona"), nullptr, nullptr, &out->client))
        return std::unexpected ("CoreMIDI unavailable (" + std::to_string (status) + ")");
    return out;
}
std::string
name (MIDIEndpointRef dest) {
    CFStringRef value{};
    if (MIDIObjectGetStringProperty (dest, kMIDIPropertyDisplayName, &value))
        return "unnamed";
    std::string result (
        CFStringGetMaximumSizeForEncoding (CFStringGetLength (value), kCFStringEncodingUTF8) + 1,
        '\0'
    );
    bool ok = CFStringGetCString (value, result.data(), result.size(), kCFStringEncodingUTF8);
    CFRelease (value);
    if (!ok)
        return "unnamed";
    result.resize (result.find ('\0'));
    return result;
}
template <class F>
void
destinations (F visit) {
    auto count = MIDIGetNumberOfDestinations();
    for (ItemCount i = 0; i < count; ++i) {
        auto   dest = MIDIGetDestination (i);
        SInt32 id{}, offline{};
        if (dest && !MIDIObjectGetIntegerProperty (dest, kMIDIPropertyUniqueID, &id) &&
            (MIDIObjectGetIntegerProperty (dest, kMIDIPropertyOffline, &offline) || !offline))
            visit (dest, id);
    }
}
}  // namespace
Result<std::vector<MidiPort>>
midi_outputs () {
    auto out = client();
    if (!out)
        return std::unexpected (out.error());
    std::vector<MidiPort> ports;
    destinations ([&] (auto dest, auto id) {
        ports.push_back ({ std::to_string (id), name (dest) });
    });
    return ports;
}
Result<std::unique_ptr<MidiOutput>>
open_midi_output (std::string_view id) {
    auto out = client();
    if (!out)
        return std::unexpected (out.error());
    destinations ([&] (auto dest, auto uid) {
        if (std::to_string (uid) == id) {
            (*out)->destination = dest;
            (*out)->id          = uid;
        }
    });
    if (!(*out)->destination)
        return std::unexpected ("unknown MIDI output '" + std::string (id) + "'");
    if (auto status = MIDIOutputPortCreate ((*out)->client, CFSTR ("Clock"), &(*out)->port))
        return std::unexpected ("CoreMIDI output unavailable (" + std::to_string (status) + ")");
    return std::move (*out);
}
}  // namespace sona
