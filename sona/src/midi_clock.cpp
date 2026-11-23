#include "midi_clock.hpp"
#include <cmath>
#ifdef __APPLE__
    #include <pthread/qos.h>
#endif

namespace sona::lang
{
namespace
{
Tick
absolute_time (Tick at, Tick offset) {
    return at + std::min (offset, INT64_MAX - at);
}
}  // namespace
MidiClock::MidiClock (std::unique_ptr<MidiOutput> output) :
    output_ (std::move (output)), worker_ ([this] {
        loop();
    }) {}
MidiClock::~MidiClock () {
    {
        std::lock_guard lock (mutex_);
        silence();
        exiting_ = true;
    }
    wake_.notify_one();
    worker_.join();
}
bool
MidiClock::send (MidiMessage message) {
    auto ok = output_->send (message);
    if (ok)
        return true;
    error_ = ok.error() + "; MIDI Clock disabled for this session";
    output_.reset();
    running_ = false;
    current_.reset();
    pending_.reset();
    return false;
}
void
MidiClock::silence () {
    if (running_)
        send (MidiMessage::stop);
    running_ = false;
    current_.reset();
    pending_.reset();
}
void
MidiClock::publish (Tick at, std::shared_ptr<const Composition> song) {
    std::lock_guard lock (mutex_);
    if (!output_)
        return;
    advance (monotonic_ns());
    if (!output_)
        return;
    auto end = song->musical_end.value_or (INT64_MAX);
    pending_ = Run{ at, absolute_time (at, end), std::move (song) };
    wake_.notify_one();
}
void
MidiClock::stop (Tick at) {
    std::lock_guard lock (mutex_);
    advance (monotonic_ns());
    pending_.reset();
    if (current_)
        current_->end = std::min (current_->end, at);
    wake_.notify_one();
}
void
MidiClock::abort () {
    std::lock_guard lock (mutex_);
    silence();
    wake_.notify_one();
}
std::optional<std::string>
MidiClock::take_error () {
    std::lock_guard lock (mutex_);
    return std::exchange (error_, {});
}
Tick
MidiClock::advance (Tick now) {
    // process due events in timestamp order. the outgoing interval is half-open:
    // a pulse exactly at the handover belongs to the new version.
    unsigned sent = 0;
    for (;;) {
        Tick change = pending_ ? pending_->origin : INT64_MAX;
        if (current_) {
            auto&       run      = *current_;
            auto        boundary = std::min (run.end, change);
            const auto& grid     = run.song->pulses;
            auto        due = absolute_time (run.origin, grid.time_at (next_pulse_ - run.phase));
            if (due < boundary) {
                if (due > now)
                    return due;
                // a suspended process cannot reconstruct live timing. stop the receiver
                // instead of flooding the port or silently losing its song position.
                if (++sent > 8 || now - due > 150000000 ||
                    absolute_time (run.origin, grid.time_at (next_pulse_ + 1 - run.phase)) <= due) {
                    silence();
                    output_.reset();
                    if (!error_)
                        error_ = "MIDI Clock deadline missed; MIDI Clock disabled for this session";
                    return INT64_MAX;
                }
                if (!send (MidiMessage::clock))
                    return INT64_MAX;
                ++next_pulse_;
                continue;
            }
            if (boundary > now)
                return boundary;
            if (run.end < change) {
                if (running_ && !send (MidiMessage::stop))
                    return INT64_MAX;
                running_ = false;
                current_.reset();
                continue;
            }
            auto local      = change - run.origin;
            pending_->phase = run.phase + grid.position_at (local);
            auto whole      = std::round (pending_->phase);
            if (whole >= run.phase && grid.time_at (whole - run.phase) == local)
                pending_->phase = whole;
        }
        if (!pending_ || change > now)
            return change;
        current_    = std::exchange (pending_, {});
        next_pulse_ = std::ceil (current_->phase);
        if (!running_ && current_->end > change) {
            if (!send (MidiMessage::start))
                return INT64_MAX;
            running_ = true;
        }
    }
}
void
MidiClock::loop () {
#ifdef __APPLE__
    pthread_set_qos_class_self_np (QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    std::unique_lock lock (mutex_);
    while (!exiting_) {
        auto due = advance (monotonic_ns());
        if (!output_)
            break;
        if (due == INT64_MAX)
            wake_.wait (lock);
        else
            wake_.wait_for (lock, std::chrono::nanoseconds (due - monotonic_ns()));
    }
}
}  // namespace sona::lang
