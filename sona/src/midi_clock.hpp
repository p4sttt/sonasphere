#pragma once

#include <condition_variable>
#include <mutex>
#include <thread>
#include "sona/language.hpp"
#include "sona/midi.hpp"

namespace sona::lang
{
// one sender owns the port and both sides of a quantized handover.
class MidiClock {
public:
    explicit MidiClock (std::unique_ptr<MidiOutput> output);
    ~MidiClock ();
    void                       publish (Tick at, std::shared_ptr<const Composition> song);
    void                       stop (Tick at);
    void                       abort ();
    std::optional<std::string> take_error ();

private:
    struct Run {
        Tick                               origin, end;
        std::shared_ptr<const Composition> song;
        long double                        phase = 0;
    };
    std::unique_ptr<MidiOutput> output_;
    std::mutex                  mutex_;
    std::condition_variable     wake_;
    std::optional<Run>          current_, pending_;
    std::optional<std::string>  error_;
    bool                        running_ = false, exiting_ = false;
    long double                 next_pulse_ = 0;
    std::thread                 worker_;
    void                        loop ();
    bool                        send (MidiMessage message);
    void                        silence ();
    Tick                        advance (Tick now);
};
}  // namespace sona::lang
