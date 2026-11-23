#include "midi_clock.hpp"
#include <cmath>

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
    // a gap ends transport even if the sender woke after both boundaries.
    if (current_ && current_->end <= now && (!pending_ || current_->end < pending_->origin)) {
        if (running_ && !send (MidiMessage::stop))
            return INT64_MAX;
        running_ = false;
        current_.reset();
    }
    if (pending_ && pending_->origin <= now) {
        if (current_) {
            const auto  local = pending_->origin - current_->origin;
            const auto& grid  = current_->song->pulses;
            pending_->phase   = current_->phase + grid.position_at (local);
            // both sides use the same rounded nanosecond at a pulse-aligned join.
            auto whole = std::round (pending_->phase);
            if (grid.time_at (whole - current_->phase) == local)
                pending_->phase = whole;
        }
        current_    = std::exchange (pending_, {});
        next_pulse_ = std::ceil (current_->phase);
    }
    auto boundary = pending_ ? pending_->origin : INT64_MAX;
    if (!current_)
        return boundary;
    auto& run = *current_;
    boundary  = std::min (boundary, run.end);
    if (now < run.end) {
        if (!running_) {
            if (!send (MidiMessage::start))
                return INT64_MAX;
            running_ = true;
        }
        const auto& grid     = run.song->pulses;
        auto        deadline = [&] {
            return absolute_time (run.origin, grid.time_at (next_pulse_ - run.phase));
        };
        auto due = deadline();
        if (due <= now) {
            // after a stalled process, resume on the grid without a burst of stale clocks.
            next_pulse_ = std::max (
                next_pulse_,
                std::floor (run.phase + grid.position_at (now - run.origin))
            );
            if (deadline() <= now) {
                if (!send (MidiMessage::clock))
                    return INT64_MAX;
                ++next_pulse_;
            }
            due = deadline();
        }
        return std::min (due, boundary);
    }
    return boundary;
}
void
MidiClock::loop () {
    std::unique_lock lock (mutex_);
    while (!exiting_) {
        auto due = advance (monotonic_ns());
        if (due == INT64_MAX)
            wake_.wait (lock);
        else
            wake_.wait_for (lock, std::chrono::nanoseconds (due - monotonic_ns()));
    }
}
}  // namespace sona::lang
