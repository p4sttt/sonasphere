#include <alsa/asoundlib.h>
#include "sona/midi.hpp"

namespace sona
{
namespace
{
struct Output final : MidiOutput {
    snd_seq_t*     seq{};
    snd_seq_addr_t source{}, dest{};
    ~Output () override {
        if (seq)
            snd_seq_close (seq);
    }
    Result<void>
    send (MidiMessage message) override {
        snd_seq_port_subscribe_t* sub;
        snd_seq_port_subscribe_alloca (&sub);
        snd_seq_port_subscribe_set_sender (sub, &source);
        snd_seq_port_subscribe_set_dest (sub, &dest);
        if (snd_seq_get_port_subscription (seq, sub) < 0)
            return std::unexpected ("MIDI destination disconnected");
        snd_seq_event_t event{};
        event.type = message == MidiMessage::clock ? SND_SEQ_EVENT_CLOCK :
                     message == MidiMessage::start ? SND_SEQ_EVENT_START :
                                                     SND_SEQ_EVENT_STOP;
        snd_seq_ev_set_source (&event, source.port);
        snd_seq_ev_set_subs (&event);
        snd_seq_ev_set_direct (&event);
        if (auto err = snd_seq_event_output_direct (seq, &event); err < 0)
            return std::unexpected (std::string ("ALSA MIDI send: ") + snd_strerror (err));
        return {};
    }
};
Result<std::unique_ptr<Output>>
client () {
    auto out = std::make_unique<Output>();
    if (auto err = snd_seq_open (&out->seq, "default", SND_SEQ_OPEN_OUTPUT, SND_SEQ_NONBLOCK);
        err < 0)
        return std::unexpected (std::string ("ALSA sequencer unavailable: ") + snd_strerror (err));
    snd_seq_set_client_name (out->seq, "sona");
    return out;
}
template <class F>
Result<void>
destinations (snd_seq_t* seq, F visit) {
    snd_seq_client_info_t* client_info;
    snd_seq_port_info_t*   port;
    snd_seq_client_info_alloca (&client_info);
    snd_seq_port_info_alloca (&port);
    snd_seq_client_info_set_client (client_info, -1);
    int err;
    while ((err = snd_seq_query_next_client (seq, client_info)) == 0) {
        auto client_id = snd_seq_client_info_get_client (client_info);
        if (client_id == SND_SEQ_CLIENT_SYSTEM)
            continue;
        snd_seq_port_info_set_client (port, client_id);
        snd_seq_port_info_set_port (port, -1);
        while ((err = snd_seq_query_next_port (seq, port)) == 0) {
            constexpr auto caps = SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE;
            if ((snd_seq_port_info_get_capability (port) & caps) == caps) {
                auto addr = *snd_seq_port_info_get_addr (port);
                visit (
                    addr,
                    MidiPort{ std::to_string (addr.client) + ":" + std::to_string (addr.port),
                              std::string (snd_seq_client_info_get_name (client_info)) + " / " +
                                  snd_seq_port_info_get_name (port) }
                );
            }
        }
        if (err != -ENOENT)
            break;
    }
    if (err != -ENOENT)
        return std::unexpected (std::string ("ALSA MIDI enumeration: ") + snd_strerror (err));
    return {};
}
}  // namespace
Result<std::vector<MidiPort>>
midi_outputs () {
    auto out = client();
    if (!out)
        return std::unexpected (out.error());
    std::vector<MidiPort> ports;
    if (auto ok = destinations (
            (*out)->seq,
            [&] (auto, MidiPort p) {
                ports.push_back (std::move (p));
            }
        );
        !ok)
        return std::unexpected (ok.error());
    return ports;
}
Result<std::unique_ptr<MidiOutput>>
open_midi_output (std::string_view id) {
    auto out = client();
    if (!out)
        return std::unexpected (out.error());
    auto&                         o = **out;
    std::optional<snd_seq_addr_t> target;
    if (auto ok = destinations (
            o.seq,
            [&] (auto addr, const MidiPort& p) {
                if (p.id == id)
                    target = addr;
            }
        );
        !ok)
        return std::unexpected (ok.error());
    if (!target)
        return std::unexpected ("unknown MIDI output '" + std::string (id) + "'");
    auto port = snd_seq_create_simple_port (
        o.seq,
        "Clock",
        SND_SEQ_PORT_CAP_READ,
        SND_SEQ_PORT_TYPE_APPLICATION | SND_SEQ_PORT_TYPE_MIDI_GENERIC
    );
    if (port < 0)
        return std::unexpected (std::string ("ALSA MIDI output: ") + snd_strerror (port));
    o.dest   = *target;
    o.source = { static_cast<unsigned char> (snd_seq_client_id (o.seq)),
                 static_cast<unsigned char> (port) };
    if (auto err = snd_seq_connect_to (o.seq, port, o.dest.client, o.dest.port); err < 0)
        return std::unexpected (std::string ("ALSA MIDI connect: ") + snd_strerror (err));
    return std::move (*out);
}
}  // namespace sona
