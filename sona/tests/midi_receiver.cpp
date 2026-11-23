// virtual destination for the installed cli acceptance test.
#include <unistd.h>
#include <chrono>
#include <cstdio>
#ifdef __APPLE__
    #include <CoreMIDI/CoreMIDI.h>
#else
    #include <alsa/asoundlib.h>
#endif

namespace
{
void
received (int byte) {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    std::printf (
        "%d %lld\n",
        byte,
        static_cast<long long> (std::chrono::duration_cast<std::chrono::nanoseconds> (now).count())
    );
}
#ifdef __APPLE__
void
receive (const MIDIPacketList* packets, void*, void*) {
    auto p = &packets->packet[0];
    for (UInt32 i = 0; i < packets->numPackets; ++i) {
        for (UInt16 j = 0; j < p->length; ++j)
            received (p->data[j]);
        p = MIDIPacketNext (p);
    }
}
#endif
}  // namespace
int
main () {
    setvbuf (stdout, nullptr, _IOLBF, 0);
#ifdef __APPLE__
    MIDIClientRef   client{};
    MIDIEndpointRef dest{};
    if (MIDIClientCreate (CFSTR ("sona test receiver"), nullptr, nullptr, &client))
        return 77;
    SInt32 id{};
    if (MIDIDestinationCreate (client, CFSTR ("sona test receiver"), receive, nullptr, &dest) ||
        MIDIObjectGetIntegerProperty (dest, kMIDIPropertyUniqueID, &id))
        return 1;
    std::printf ("%d\n", static_cast<int> (id));
    CFRunLoopRun();
#else
    snd_seq_t* seq{};
    if (snd_seq_open (&seq, "default", SND_SEQ_OPEN_INPUT, 0) < 0)
        return 77;
    snd_seq_set_client_name (seq, "sona test receiver");
    auto port = snd_seq_create_simple_port (
        seq,
        "Clock",
        SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
        SND_SEQ_PORT_TYPE_APPLICATION | SND_SEQ_PORT_TYPE_MIDI_GENERIC
    );
    if (port < 0)
        return 1;
    std::printf ("%d:%d\n", snd_seq_client_id (seq), port);
    snd_seq_event_t* event;
    while (snd_seq_event_input (seq, &event) >= 0) {
        switch (event->type) {
            case SND_SEQ_EVENT_START:
                received (0xfa);
                break;
            case SND_SEQ_EVENT_CLOCK:
                received (0xf8);
                break;
            case SND_SEQ_EVENT_STOP:
                received (0xfc);
                break;
        }
    }
#endif
    return 1;
}
