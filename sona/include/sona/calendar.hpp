#pragma once

#include <atomic>
#include <functional>
#include "sona/session.hpp"

namespace sona
{
std::int64_t monotonic_ns ();
using Tick = std::int64_t;
struct Window {
    Tick begin, end;
};
struct TimedEvent {
    Tick         tick;
    MusicalEvent event;
};
using Pattern    = std::function<Result<std::vector<TimedEvent>> (Window)>;
using SendEvents = std::function<Result<void> (std::int64_t, std::span<const MusicalEvent>)>;
struct Timing {
    std::int64_t origin_ns;
    Tick         ticks_per_beat;
    std::int64_t beat_ns;
    Tick         ticks_per_bar;
    std::int64_t lookahead_ns = 150000000;
};

class Calendar {
public:
    static Result<std::unique_ptr<Calendar>>
    create (Timing timing, std::shared_ptr<const Pattern> initial);
    // only publish is called by the editor thread.
    void         publish (std::shared_ptr<const Pattern> pattern);
    Result<void> tempo (Tick from, std::int64_t beat_ns);
    Result<void> tick (std::int64_t now_ns, const SendEvents& send);
    Result<void> tick (Session& session);
    Tick
    horizon () const {
        return cursor_;
    }
    std::int64_t
    lookahead_ns () const {
        return timing_.lookahead_ns;
    }
    std::vector<Notification>
    take_events () {
        return std::exchange (events_, {});
    }

private:
    struct Anchor {
        Tick         tick;
        std::int64_t time, period;
    };
    Calendar (Timing timing, std::shared_ptr<const Pattern> initial);
    Result<std::int64_t>           time_at (Tick tick) const;
    Result<Tick>                   first_at (std::int64_t ns) const;
    Result<void>                   window (Tick end, const SendEvents& send);
    Timing                         timing_;
    std::vector<Anchor>            anchors_;
    Tick                           cursor_ = 0;
    std::shared_ptr<const Pattern> current_, pending_;
#ifdef __cpp_lib_atomic_shared_ptr
    std::atomic<std::shared_ptr<const Pattern>> published_;
#else
    std::shared_ptr<const Pattern> published_;
#endif
    Tick                      change_ = 0;
    std::vector<Notification> events_;
};
}  // namespace sona
