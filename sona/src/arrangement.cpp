#include <algorithm>
#include <cmath>
#include <iomanip>
#include <set>
#include <sstream>
#include <tuple>
#include "sound_graph.hpp"

namespace sona::lang
{
namespace
{
// all subdivision offsets are measured from the same pass origin before rounding.
Tick
tick (Real seconds) {
    auto ns = seconds * 1000000000.L;
    if (ns >= Real (INT64_MAX) || !std::isfinite (ns))
        return INT64_MAX;
    // adding exact millisecond sections can land one ulp above an integral nanosecond.
    auto lower = std::floor (ns);
    if (lower > 0 && std::nextafter (ns, Real (0)) == lower)
        return static_cast<Tick> (lower);
    return static_cast<Tick> (std::ceil (ns));
}
struct Part;
using PartPtr = std::shared_ptr<Part>;
struct Branch {
    Real    offset;
    PartPtr part;
};
struct Part {
    std::optional<BuiltSound> source;
    std::vector<Branch>       children;
    Real                      period = kInfinity, starts_until = kInfinity, cutoff = kInfinity;
    PartPtr                   feed{};
    V                         effect_owner{};
};
struct MeterSpan {
    Real      start, end, anchor;
    Transport transport;
};
Real
pulse_period (Transport t) {
    return t.cps ? t.bar() * t.denominator / (96 * t.numerator) : 60 / (24 * t.tempo);
}
PulseGrid
pulse_grid (const std::vector<MeterSpan>& clocks, Transport fallback) {
    PulseGrid grid{ { { 0, 0, pulse_period (fallback) } } };
    auto      change = [&] (Real seconds, Transport transport) {
        auto  period = pulse_period (transport);
        auto& prev   = grid.segments.back();
        if (seconds == prev.seconds)
            prev.period = period;
        else if (period != prev.period)
            grid.segments.push_back (
                { seconds, prev.pulse + (seconds - prev.seconds) / prev.period, period }
            );
    };
    Real end     = 0;
    auto ordered = clocks;
    std::ranges::sort (ordered, {}, &MeterSpan::start);
    for (auto span : ordered) {
        if (span.end <= end)
            continue;
        if (end < span.start)
            change (end, fallback);
        change (std::max (end, span.start), span.transport);
        end = span.end;
    }
    if (std::isfinite (end))
        change (end, fallback);
    return grid;
}
struct Plan {
    PartPtr                root;
    Real                   music, pass, audio;
    std::vector<MeterSpan> clocks;
};
Real
seconds (V v, Real bar) {
    return v->number * (v->type == Type::bars ? bar : 1);
}
Real
field (V v, const std::string& key, Real fallback, Real bar) {
    auto it = v->fields.find (key);
    return it == v->fields.end() ? fallback : seconds (it->second, bar);
}
PartPtr
group (std::vector<Branch> children = {}, Real period = kInfinity) {
    return std::make_shared<Part> (Part{ {}, std::move (children), period });
}
PartPtr
source (BuiltSound s) {
    return std::make_shared<Part> (Part{ std::move (s), {} });
}
bool
equivalent (Transport a, Transport b) {
    return a.bar() == b.bar() && a.numerator == b.numerator && a.denominator == b.denominator;
}
void
events (const Part& p, Real origin, Real until, Real cut, Window w, std::vector<TimedEvent>& out) {
    auto start = tick (origin);
    if (start >= w.end || origin >= until || origin >= cut)
        return;
    if (p.source && start >= w.begin) {
        auto life = std::min (p.source->audible, cut - origin);
        if (life > 0) {
            auto trigger = p.source->trigger;
            if (std::isfinite (life)) {
                trigger.parameters.push_back ({ p.source->lifetime, static_cast<float> (life) });
                trigger.parameters.push_back ({ p.source->bounded, 1.F });
            }
            out.push_back ({ start, std::move (trigger) });
        }
    }
    until         = std::min (until, origin + p.starts_until);
    cut           = std::min (cut, origin + p.cutoff);
    int64_t cycle = 0;
    if (std::isfinite (p.period)) {
        // one extra pass covers both a rounded boundary and an onset at its last tick.
        cycle = static_cast<int64_t> (std::min (
            Real (INT64_MAX - 2048),
            std::max (Real (0), std::floor ((Real (w.begin) / 1e9L - origin) / p.period) - 1)
        ));
    }
    for (;;) {
        Real at = std::isfinite (p.period) ? origin + cycle * p.period : origin;
        if (at >= until || at >= cut || tick (at) >= w.end)
            break;
        for (auto& child : p.children)
            events (*child.part, at + child.offset, std::min (until, at + p.period), cut, w, out);
        if (!std::isfinite (p.period) || cycle == INT64_MAX)
            break;
        ++cycle;
    }
}
// find the last sounding frame without enumerating every pass of a long finite clip.
Real
last (const Part& p, Real until, Real cut) {
    if (until <= 0 || cut <= 0)
        return 0;
    Real end = p.source ? std::min (cut, p.source->audible) : 0;
    until    = std::min (until, p.starts_until);
    cut      = std::min (cut, p.cutoff);
    if (p.feed) {
        auto input_end = last (*p.feed, until, cut);
        return std::min (cut, effect_end (p.effect_owner, input_end));
    }
    auto stop = std::min (until, cut);
    if (std::isfinite (p.period) && std::isinf (stop))
        return kInfinity;
    auto final =
        std::isfinite (p.period) ? std::max (Real (0), std::ceil (stop / p.period) - 1) : 0;
    for (int back = 1; back >= 0; --back) {
        if (final < back)
            continue;
        auto cycle = final - back;
        auto at    = cycle == 0 ? 0 : cycle * p.period;
        for (auto& child : p.children) {
            auto pos       = at + child.offset;
            auto sound_end = last (*child.part, std::min (until, at + p.period) - pos, cut - pos);
            if (sound_end > 0)
                end = std::max (end, pos + sound_end);
        }
    }
    return end;
}
class Arranger {
    std::vector<Diagnostic>&                                          warnings_;
    std::set<std::tuple<std::filesystem::path, size_t, size_t, Real>> warned_;
    static std::string
    decimal (Real value) {
        std::ostringstream out;
        out << std::setprecision (15) << value;
        return out.str();
    }
    static std::string
    time_label (Real seconds) {
        return seconds >= 1 ? decimal (seconds) + "_s" : decimal (seconds * 1000) + "_ms";
    }
    struct GateGrid {
        std::string_view    part, mode;
        size_t              cells;
        Real                pass;
        std::vector<size_t> subdivisions{};
    };
    Real
    gate (V voice, Transport clock, Real interval = 0, const GateGrid* grid = nullptr) {
        if (!voice->fields.contains ("envelope"))
            return 0;
        auto supplied = voice->fields.find ("gate");
        if (supplied != voice->fields.end() && supplied->second->type == Type::seconds)
            return supplied->second->number;
        if (!grid)
            error (
                voice->span,
                "ADSR voice outside a pattern requires a gate duration",
                "write a duration such as gate = 200_ms"
            );
        const auto& span = voice->span;
        if (supplied == voice->fields.end() &&
            warned_.emplace (span.source->path, span.begin, span.end, interval).second) {
            auto time = time_label (interval);
            auto name = grid->part.empty() ? "play pattern" : std::string (grid->part);
            auto note = decimal (clock.tempo) + (clock.cps ? "_cps" : "_bpm") + " in " +
                        decimal (clock.numerator) + "/" + decimal (clock.denominator) + " -> " +
                        time_label (clock.bar()) + " per bar";
            if (grid->mode == "points")
                note += " -> points grid";
            if (grid->pass != clock.bar())
                note += " -> " + time_label (grid->pass) + " pattern pass";
            note += " -> " + std::to_string (grid->cells) + " equal cells";
            for (auto subdivision : grid->subdivisions)
                note += " -> sub divides by " + std::to_string (subdivision);
            note += " -> " + time + " per cell";
            warnings_.push_back (
                { span,
                  "implicit gate of " + time + " in `" + name + "`",
                  "write `gate = cell` to follow the grid, or `gate = " + time +
                      "` to fix the duration",
                  true,
                  std::move (note) }
            );
        }
        return interval;
    }
    Scene scene_;
    Routing
    route (std::optional<size_t> bus) {
        auto i = scene_.parents.size();
        scene_.parents.push_back ({});
        return { bus, i };
    }
    static Transport
    transport (V v, Transport t) {
        if (auto it = v->fields.find ("tempo"); it != v->fields.end()) {
            t.tempo = it->second->number;
            t.cps   = it->second->type == Type::cps;
        }
        if (auto it = v->fields.find ("meter"); it != v->fields.end()) {
            auto& m       = it->second->items;
            t.numerator   = m[0]->number;
            t.denominator = m[1]->number;
        }
        if (t.bar() < 1e-9L || tick (t.bar()) == INT64_MAX)
            error (v->span, "bar outside musical clock range");
        return t;
    }
    Real
    pass (V v, Real bar) {
        if (v->fields.contains ("stretch"))
            return field (v, "stretch", bar, bar);
        if (v->type == Type::sequence) {
            Real sum = 0;
            for (auto child : v->items)
                sum += pass (child, bar);
            return sum;
        }
        if (v->name == "matrix") {
            Real longest = 0;
            for (auto ch : v->items)
                longest = std::max (longest, pass (ch, bar));
            return longest;
        }
        if (v->name == "points" && v->items.size() > 1)
            return bar * v->items.size() / (v->items.size() - 1);
        return bar;
    }
    PartPtr
    cell (V v, Real interval, Transport t, Routing r, const GateGrid& grid) {
        if (v->type == Type::rest)
            return group();
        if (sound (v->type))
            return source (
                build_sound (scene_, v, r, {}, 0, 0, t.bar(), gate (v, t, interval, &grid))
            );
        std::vector<Branch> children;
        auto                step   = interval / v->items.size();
        auto                nested = grid;
        nested.subdivisions.push_back (v->items.size());
        for (size_t i = 0; i < v->items.size(); ++i)
            children.push_back ({ step * i, cell (v->items[i], step, t, r, nested) });
        return group (std::move (children));
    }
    Plan
    motif (V v, Transport t, Routing r, Real scale) {
        auto bar   = t.bar();
        auto total = pass (v, bar) * scale;
        if (total < 1e-9L || tick (total) == INT64_MAX)
            error (v->span, "pattern period outside clock range");
        std::vector<Branch> parts;
        if (v->type == Type::sequence || v->name == "matrix") {
            bool seq     = v->type == Type::sequence;
            Real natural = 0, offset = 0;
            for (auto ch : v->items)
                natural = seq ? natural + pass (ch, bar) : std::max (natural, pass (ch, bar));
            for (auto ch : v->items) {
                auto child = plan (ch, t, r, total / natural);
                if (seq) {
                    auto one          = group ({ { 0, child.root } });
                    one->starts_until = child.pass;
                    parts.push_back ({ offset, one });
                    offset += child.pass;
                } else
                    parts.push_back ({ 0, child.root });
            }
            if (!seq)
                return { group (std::move (parts)),
                         kInfinity,
                         total,
                         kInfinity,
                         { { 0, kInfinity, 0, t } } };
        } else {
            auto           step = total / v->items.size();
            const GateGrid grid{ v->binding, v->name, v->items.size(), total };
            for (size_t i = 0; i < v->items.size(); ++i)
                parts.push_back ({ i * step, cell (v->items[i], step, t, r, grid) });
        }
        return { group (std::move (parts), total),
                 kInfinity,
                 total,
                 kInfinity,
                 { { 0, kInfinity, 0, t } } };
    }
    Plan
    clip (V v, Transport t, Routing r) {
        Real                   length = field (v, "dur", kInfinity, t.bar()), end = 0;
        bool                   seq = v->name == "seq";
        std::vector<Branch>    parts;
        std::vector<MeterSpan> clocks;
        for (auto ch : v->items) {
            if (!playable (ch->type))
                error (ch->span, "expected a playable layer, found " + type_name (ch->type));
            auto pos = seq ? end : 0;
            if (std::isinf (pos))
                error (
                    ch->span,
                    "unreachable section after an infinite part",
                    "wrap the preceding pattern in a clip with 'dur'"
                );
            auto p = plan (ch, t, r, 1);
            for (auto seg : p.clocks) {
                seg.start += pos;
                seg.end = std::min (length, seg.end + pos);
                seg.anchor += pos;
                if (seg.start >= seg.end)
                    continue;
                if (!seq)
                    for (auto old : clocks)
                        if (old.start < seg.end && seg.start < old.end &&
                            !equivalent (old.transport, seg.transport))
                            error (ch->span, "conflicting transport settings in parallel layers");
                clocks.push_back (seg);
            }
            parts.push_back ({ pos, p.root });
            end = seq ? pos + p.music : std::max (end, p.music);
        }
        if (std::isfinite (length))
            end = length;
        auto root    = group (std::move (parts));
        root->cutoff = length;
        // silence after the last child still belongs to the enclosing clip's transport.
        Real covered = 0;
        for (auto span : clocks)
            covered = std::max (covered, span.end);
        if (covered < end)
            clocks.push_back ({ covered, end, 0, t });
        return { root, end, end, last (*root, kInfinity, kInfinity), std::move (clocks) };
    }
    Plan
    plan (V v, Transport t, Routing r, Real scale) {
        t = transport (v, t);
        if (sound (v->type)) {
            auto s = build_sound (scene_, v, r, {}, 0, 0, t.bar(), gate (v, t));
            return { source (s), s.audible, s.audible, s.audible, { { 0, s.audible, 0, t } } };
        }
        if (!playable (v->type))
            error (v->span, "expected a playable object, found " + type_name (v->type));
        auto                  output = r;
        std::optional<size_t> bus;
        if (auto it = v->fields.find ("effects");
            it != v->fields.end() && !it->second->items.empty()) {
            bus = scene_.buses.size();
            scene_.buses.push_back ({ proto::BusKind::audio, 2 });
            r = route (bus);
        }
        auto p = v->type == Type::clip ? clip (v, t, r) : motif (v, t, r, scale);
        if (bus) {
            // child groups run before their mixer, including effects of nested clips.
            auto mix             = route (output.bus);
            auto fx              = build_sound (scene_, v, mix, bus, p.audio, p.pass, t.bar());
            auto feed            = p.root;
            p.root               = group ({ { 0, feed }, { 0, source (fx) } });
            p.root->feed         = feed;
            p.root->effect_owner = v;
            p.audio              = fx.audible;
        }
        auto limit = field (v, "length", kInfinity, t.bar());
        if (std::isfinite (limit)) {
            p.root         = group ({ { 0, p.root } });
            p.root->cutoff = limit;
            p.audio        = std::min (limit, p.audio);
        }
        return p;
    }

public:
    explicit Arranger (std::vector<Diagnostic>& warnings) : warnings_ (warnings) {}
    std::shared_ptr<const Composition>
    run (V v, Transport clock) {
        auto p   = plan (v, clock, route ({}), 1);
        auto end = [&] (Real x) -> std::optional<Tick> {
            if (std::isinf (x))
                return {};
            if (tick (x) == INT64_MAX)
                error (v->span, "composition exceeds clock range");
            return tick (x);
        };
        auto result         = std::make_shared<Composition>();
        result->pulses      = pulse_grid (p.clocks, clock);
        result->scene       = std::move (scene_);
        result->musical_end = end (p.music);
        result->audible_end = end (p.audio);
        result->drain_end   = [root = p.root] (Tick stop) -> std::optional<Tick> {
            auto t = last (*root, Real (stop) / 1e9L, kInfinity);
            if (!std::isfinite (t))
                return {};
            return tick (t);
        };
        result->events = [root = p.root] (Window w) -> Result<std::vector<TimedEvent>> {
            if (w.begin < 0 || w.end < w.begin)
                return std::unexpected ("invalid composition window");
            std::vector<TimedEvent> out;
            events (*root, 0, kInfinity, kInfinity, w, out);
            std::stable_sort (out.begin(), out.end(), [] (auto& a, auto& b) {
                return a.tick < b.tick;
            });
            return out;
        };
        result->next_bar = [clocks = p.clocks, clock] (Tick horizon) {
            Real at = Real (horizon) / 1e9L, bar = clock.bar(), anchor = 0, end = kInfinity;
            for (auto seg : clocks) {
                if (seg.start <= at && at < seg.end) {
                    bar    = seg.transport.bar();
                    anchor = seg.anchor;
                    end    = seg.end;
                    break;
                }
            }
            auto n    = std::max (Real (0), std::floor ((at - anchor) / bar));
            auto next = tick (anchor + n * bar);
            if (next < horizon)
                next = tick (anchor + (n + 1) * bar);
            return std::min (next, tick (end));
        };
        return result;
    }
};
}  // namespace
Tick
PulseGrid::time_at (Real pulse) const {
    auto it =
        std::upper_bound (segments.begin(), segments.end(), pulse, [] (Real x, const Segment& s) {
            return x < s.pulse;
        });
    auto& span = it == segments.begin() ? segments.front() : *std::prev (it);
    return tick (span.seconds + (pulse - span.pulse) * span.period);
}
Real
PulseGrid::position_at (Tick time) const {
    Real seconds = Real (time) / 1e9L;
    auto it =
        std::upper_bound (segments.begin(), segments.end(), seconds, [] (Real x, const Segment& s) {
            return x < s.seconds;
        });
    auto& span = *std::prev (it);
    return span.pulse + (seconds - span.seconds) / span.period;
}
std::shared_ptr<const Composition>
arrange (V v, Transport clock, std::vector<Diagnostic>& warnings) {
    return Arranger{ warnings }.run (v, clock);
}
}  // namespace sona::lang
