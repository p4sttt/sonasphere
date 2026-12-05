#include "sona/live.hpp"
#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>
#include "midi_clock.hpp"

namespace sona::lang
{
namespace
{
constexpr Tick kLookahead = 150000000;
struct Performance {
    std::shared_ptr<const Snapshot> snapshot;
    std::unique_ptr<Session>        session;
    std::unique_ptr<Calendar>       calendar;
    Tick                            origin = 0, stop_at = INT64_MAX, release_at = INT64_MAX;
    Tick                            pause_at = 0, last_group_change = 0;
    Tick
    horizon () const {
        return origin + calendar->horizon();
    }
};
Tick
absolute (Tick origin, Tick offset) {
    return offset > INT64_MAX - origin ? INT64_MAX : origin + offset;
}
}  // namespace
struct Player::Impl {
    ConnectionOptions                         options;
    mutable std::mutex                        mutex;
    std::condition_variable                   wake;
    std::unique_ptr<Performance>              active, pending;
    std::vector<std::unique_ptr<Performance>> retired;
    std::shared_ptr<const Snapshot>           last;
    std::vector<std::string>                  errors;
    bool                                      exiting = false, closing = false;
    std::unique_ptr<MidiClock>                midi;
    std::thread                               worker;
    Impl (ConnectionOptions o, std::unique_ptr<MidiOutput> output) :
        options (std::move (o)),
        midi (output ? std::make_unique<MidiClock> (std::move (output)) : nullptr),
        worker ([this] {
            loop();
        }) {}
    void
    record (Result<void> r) {
        if (!r)
            errors.push_back (r.error());
    }
    void
    finish (std::unique_ptr<Performance>& run, Tick now) {
        // wall time in a status reply does not fence a busy audio callback.
        // the end notification of a timestamped group free does.
        run->release_at = std::max (run->release_at, now + kLookahead);
        auto ok         = run->session->finish_at (run->release_at);
        if (!ok) {
            record (ok);
            run->release_at = now;
        }
        retired.push_back (std::move (run));
    }
    void
    retire (std::unique_ptr<Performance>& run, Tick now, std::optional<Tick> boundary = {}) {
        if (!run)
            return;
        // keep the range and private group id reserved until previously sent bundles have passed.
        if (!boundary || *boundary != run->pause_at) {
            record (run->session->run_group (boundary.value_or (0), false));
        }
        if (run->last_group_change > now)
            record (run->session->run_group (run->last_group_change, false));
        run->release_at = std::max (
            { now, run->calendar->horizon() ? run->horizon() : now, run->last_group_change }
        );
        finish (run, now);
    }
    void
    advance (Tick now) {
        if (pending && pending->origin <= now) {
            retire (active, now, pending->origin);
            active = std::move (pending);
            last   = active->snapshot;
        }
        if (active && active->release_at <= now) {
            // a busy renderer may still be producing the final frames of a finite set.
            // its own graph timers end the voices on the audio clock.
            finish (active, now);
        }
    }
    void
    schedule (Performance& r, Tick now) {
        if (pending && active.get() == &r && !r.pause_at &&
            r.stop_at <= now + r.calendar->lookahead_ns()) {
            auto ok = r.session->run_group (r.stop_at, false);
            if (ok)
                r.last_group_change = r.pause_at = r.stop_at;
            else
                record (ok);
        }
        if (r.horizon() >= r.stop_at)
            return;
        auto ok = r.calendar->tick (*r.session);
        if (!ok) {
            if (errors.empty() || errors.back() != ok.error())
                errors.push_back (ok.error());
            return;
        }
        for (auto& e : r.calendar->take_events()) {
            if (auto err = std::get_if<proto::ErrorEvent> (&e.data))
                errors.push_back (err->message);
            if (auto late = std::get_if<proto::Late> (&e.data); late && late->dropped)
                errors.push_back ("bitvm dropped a late bundle");
        }
    }
    void
    loop () {
        std::unique_lock lock (mutex);
        for (;;) {
            auto now = monotonic_ns();
            advance (now);
            if (active)
                schedule (*active, now);
            if (pending)
                schedule (*pending, now);
            for (size_t i = 0; i < retired.size();) {
                if (retired[i]->release_at > now) {
                    ++i;
                    continue;
                }
                auto done = retired[i]->session->finished();
                if (done && !*done && now - retired[i]->release_at < 2000000000) {
                    ++i;
                    continue;
                }
                if (!done)
                    errors.push_back (done.error());
                else if (!*done)
                    errors.push_back ("scene retirement acknowledgement timed out");
                auto old = std::move (retired[i]);
                retired.erase (retired.begin() + i);
                closing = true;
                lock.unlock();
                auto ok = old->session->close();
                lock.lock();
                closing = false;
                record (ok);
            }
            if (exiting && retired.empty())
                break;
            wake.wait_for (lock, std::chrono::milliseconds (5));
        }
    }
    Tick
    boundary (Tick now) const {
        if (pending && pending->origin > now)
            return pending->origin;
        if (!active)
            return now + kLookahead;
        if (active->stop_at != INT64_MAX && active->stop_at > now)
            return active->stop_at;
        auto horizon = std::max (active->horizon(), now + 20000000);
        return absolute (
            active->origin,
            active->snapshot->composition->next_bar (horizon - active->origin)
        );
    }
};
Player::Player (ConnectionOptions o, std::unique_ptr<MidiOutput> midi) :
    impl_ (std::make_unique<Impl> (std::move (o), std::move (midi))) {}
Player::~Player () {
    abort();
    {
        std::lock_guard lock (impl_->mutex);
        impl_->exiting = true;
    }
    impl_->wake.notify_one();
    impl_->worker.join();
}
Result<void>
Player::publish (std::shared_ptr<const Snapshot> snapshot) {
    auto& i          = *impl_;
    auto  r          = std::make_unique<Performance>();
    r->snapshot      = std::move (snapshot);
    auto composition = r->snapshot->composition;
    r->session       = std::make_unique<Session> (i.options, composition->scene);
    if (auto ok = r->session->prepare(); !ok)
        return ok;
    std::lock_guard lock (i.mutex);
    auto            now = monotonic_ns();
    i.advance (now);
    auto at = i.boundary (now);
    if (!i.active && !i.pending)
        at = std::max (at, now + r->session->client()->welcome().output_latency_ns + 20000000);
    r->origin = at;
    if (auto end = composition->end())
        r->release_at = absolute (at, *end);
    auto pattern = std::make_shared<Pattern> (
        [run = r.get(), composition] (Window w) -> Result<std::vector<TimedEvent>> {
            w.end = std::min (w.end, run->stop_at - run->origin);
            if (w.end <= w.begin)
                return std::vector<TimedEvent>{};
            return composition->events (w);
        }
    );
    auto calendar = Calendar::create ({ at, 1, 1, 1, kLookahead }, pattern);
    if (!calendar) {
        r->session->close();
        return std::unexpected (calendar.error());
    }
    r->calendar = std::move (*calendar);
    if (i.midi)
        i.midi->publish (at, composition);
    if (i.active)
        i.active->stop_at = at;
    i.retire (i.pending, now);
    i.pending = std::move (r);
    i.wake.notify_one();
    return {};
}
Result<void>
Player::stop () {
    auto&           i = *impl_;
    std::lock_guard lock (i.mutex);
    auto            now = monotonic_ns();
    i.advance (now);
    auto at = i.boundary (now);
    if (i.midi)
        i.midi->stop (at);
    i.retire (i.pending, now);
    if (i.active) {
        i.active->stop_at = at;
        auto end          = i.active->snapshot->composition->drain_end (at - i.active->origin);
        if (end)
            i.active->release_at =
                std::min (i.active->release_at, std::max (at, absolute (i.active->origin, *end)));
        if (i.active->pause_at) {
            i.record (i.active->session->run_group (i.active->pause_at, true));
            i.active->pause_at = 0;
        }
    }
    i.wake.notify_one();
    return {};
}
Result<void>
Player::abort () {
    auto&           i = *impl_;
    std::lock_guard lock (i.mutex);
    auto            now = monotonic_ns();
    if (i.midi)
        i.midi->abort();
    i.advance (now);
    i.retire (i.active, now);
    i.retire (i.pending, now);
    i.wake.notify_one();
    return {};
}
bool
Player::busy () const {
    std::lock_guard lock (impl_->mutex);
    return impl_->active || impl_->pending || !impl_->retired.empty() || impl_->closing;
}
bool
Player::playing () const {
    auto&           i = *impl_;
    std::lock_guard lock (i.mutex);
    i.advance (monotonic_ns());
    return bool (i.active);
}
std::shared_ptr<const Snapshot>
Player::sounding () const {
    auto&           i = *impl_;
    std::lock_guard lock (i.mutex);
    i.advance (monotonic_ns());
    return i.last;
}
std::vector<std::string>
Player::take_errors () {
    std::lock_guard lock (impl_->mutex);
    if (impl_->midi) {
        if (auto error = impl_->midi->take_error())
            impl_->errors.push_back (std::move (*error));
    }
    return std::exchange (impl_->errors, {});
}
std::vector<Diagnostic>
Editor::apply (const Program& p, bool replace_all) {
    if (!p.errors.empty())
        return p.errors;
    auto next = replace_all ? std::vector<Node>{} : definitions_;
    if (!replace_all) {
        std::erase_if (next, [&] (auto& old) {
            return std::ranges::any_of (p.statements, [&] (auto& n) {
                return n.form != Form::play && n.text == old.text;
            });
        });
    }
    next.insert (next.end(), p.statements.begin(), p.statements.end());
    auto result = evaluate (next);
    if (!result.errors.empty())
        return result.errors;
    if (result.composition) {
        auto snapshot = std::make_shared<Snapshot> (
            Snapshot{ next, result.composition, std::move (result.resources) }
        );
        if (auto ok = player_.publish (snapshot); !ok) {
            auto play = std::ranges::find (next, Form::play, &Node::form);
            return { { play->span, ok.error(), {} } };
        }
    }
    std::erase_if (next, [] (auto& n) {
        return n.form == Form::play;
    });
    definitions_ = std::move (next);
    return std::move (result.warnings);
}
}  // namespace sona::lang
