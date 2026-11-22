#include "sona/calendar.hpp"
#include <time.h>
#include <algorithm>

namespace sona
{
namespace
{
// intermediate products can exceed 64 bits even if the timestamp fits.
using Wide                       = __int128_t;
constexpr std::int64_t kMarginNs = 20000000;
Result<std::int64_t>
narrow (Wide value) {
    if (value > INT64_MAX || value < 0) {
        return std::unexpected ("musical time outside clock range");
    }
    return static_cast<std::int64_t> (value);
}
}  // namespace
std::int64_t
monotonic_ns () {
    timespec t{};
    clock_gettime (CLOCK_MONOTONIC, &t);
    return std::int64_t (t.tv_sec) * 1000000000 + t.tv_nsec;
}
Calendar::Calendar (Timing t, std::shared_ptr<const Pattern> initial) :
    timing_ (t), anchors_{ { 0, t.origin_ns, t.beat_ns } }, current_ (std::move (initial)) {}
Result<std::unique_ptr<Calendar>>
Calendar::create (Timing t, std::shared_ptr<const Pattern> initial) {
    if (t.origin_ns <= 0 || t.ticks_per_beat <= 0 || t.beat_ns < t.ticks_per_beat ||
        t.ticks_per_bar <= 0 || t.lookahead_ns <= 0 || !initial || !*initial) {
        return std::unexpected ("invalid musical clock or pattern");
    }
    return std::unique_ptr<Calendar> (new Calendar (t, std::move (initial)));
}
void
Calendar::publish (std::shared_ptr<const Pattern> pattern) {
#ifdef __cpp_lib_atomic_shared_ptr
    published_.store (std::move (pattern));
#else
    std::atomic_store (&published_, std::move (pattern));
#endif
}
Result<std::int64_t>
Calendar::time_at (Tick tick) const {
    auto a = std::prev (std::ranges::upper_bound (anchors_, tick, {}, &Anchor::tick));
    return narrow (a->time + Wide (tick - a->tick) * a->period / timing_.ticks_per_beat);
}
Result<Tick>
Calendar::first_at (std::int64_t ns) const {
    if (ns <= timing_.origin_ns) {
        return 0;
    }
    auto a         = std::prev (std::ranges::upper_bound (anchors_, ns, {}, &Anchor::time));
    auto numerator = Wide (ns - a->time) * timing_.ticks_per_beat;
    return narrow (a->tick + (numerator + a->period - 1) / a->period);
}
Result<void>
Calendar::tempo (Tick from, std::int64_t period) {
    if (from < cursor_ || from < anchors_.back().tick || period < timing_.ticks_per_beat) {
        return std::unexpected ("tempo change precedes horizon or has invalid period");
    }
    auto ns = time_at (from);
    if (!ns) {
        return std::unexpected (ns.error());
    }
    if (from == anchors_.back().tick) {
        anchors_.back().period = period;
    } else {
        anchors_.push_back ({ from, *ns, period });
    }
    return {};
}
Result<void>
Calendar::window (Tick end, const SendEvents& send) {
    if (cursor_ >= end) {
        return {};
    }
    auto notes = (*current_) ({ cursor_, end });
    if (!notes) {
        return std::unexpected (notes.error());
    }
    for (const auto& n : *notes) {
        if (n.tick < cursor_ || n.tick >= end) {
            return std::unexpected ("pattern returned event outside requested window");
        }
    }
    std::stable_sort (notes->begin(), notes->end(), [] (const auto& a, const auto& b) {
        return a.tick < b.tick;
    });
    for (std::size_t i = 0; i < notes->size();) {
        auto                      at = (*notes)[i].tick;
        std::vector<MusicalEvent> group;
        do {
            group.push_back (std::move ((*notes)[i++].event));
        } while (i < notes->size() && (*notes)[i].tick == at);
        auto time = time_at (at);
        if (!time) {
            return std::unexpected (time.error());
        }
        // a failed write may have reached the peer. do not replay that onset.
        cursor_ = at + 1;
        if (auto ok = send (*time, group); !ok) {
            return ok;
        }
    }
    cursor_ = end;
    return {};
}
Result<void>
Calendar::tick (std::int64_t now, const SendEvents& send) {
    if (now < 0) {
        return std::unexpected ("negative monotonic time");
    }
    auto deadline = narrow (Wide (now) + timing_.lookahead_ns);
    if (!deadline) {
        return std::unexpected (deadline.error());
    }
    auto begin = first_at (now);
    auto end   = first_at (*deadline);
    if (!begin || !end) {
        return std::unexpected ("tick outside clock range");
    }
    cursor_ = std::max (cursor_, *begin);
    if (pending_ && change_ <= cursor_) {
        current_ = std::move (pending_);
    }
#ifdef __cpp_lib_atomic_shared_ptr
    auto replacement = published_.exchange (nullptr);
#else
    auto replacement = std::atomic_exchange (&published_, std::shared_ptr<const Pattern>{});
#endif
    if (replacement) {
        if (!*replacement) {
            return std::unexpected ("empty pattern callback");
        }
        auto bar  = timing_.ticks_per_bar;
        auto next = narrow ((Wide (cursor_) + bar - 1) / bar * bar);
        if (!next) {
            return std::unexpected (next.error());
        }
        change_  = *next;
        pending_ = std::move (replacement);
    }
    if (pending_ && change_ < *end) {
        if (auto ok = window (change_, send); !ok) {
            return ok;
        }
        current_ = std::move (pending_);
    }
    return window (*end, send);
}
Result<void>
Calendar::tick (Session& session) {
    if (auto ok = session.prepare(); !ok) {
        return ok;
    }
    auto& client  = *session.client();
    auto  minimum = narrow (Wide (client.welcome().output_latency_ns) + kMarginNs);
    if (!minimum) {
        return std::unexpected (minimum.error());
    }
    timing_.lookahead_ns = std::max (timing_.lookahead_ns, *minimum);
    for (auto& notification : client.take_events()) {
        if (auto late = std::get_if<proto::Late> (&notification.data)) {
            auto raised =
                narrow (Wide (timing_.lookahead_ns) + std::max (kMarginNs, late->max_late_ns));
            if (!raised) {
                return std::unexpected (raised.error());
            }
            timing_.lookahead_ns = *raised;
        }
        events_.push_back (std::move (notification));
    }
    return tick (monotonic_ns(), [&] (auto time, auto events) -> Result<void> {
        auto r = session.play (time, events);
        if (!r) {
            return std::unexpected (r.error());
        }
        return {};
    });
}
}  // namespace sona
