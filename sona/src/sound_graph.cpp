#include "sound_graph.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include "sona/graph.hpp"

namespace sona::lang
{
SampleInfo
inspect_sample (V v) {
    if (!std::filesystem::is_regular_file (v->name))
        error (v->span, "cannot open sample '" + v->name + "'");
    std::ifstream in (v->name, std::ios::binary);
    if (!in)
        error (v->span, "cannot open sample '" + v->name + "'");
    auto bytes = [&] (char* p, size_t n) {
        if (!in.read (p, n))
            error (v->span, "invalid or truncated WAV: " + v->name);
    };
    auto u16 = [] (const unsigned char* p) -> unsigned {
        return unsigned (p[0]) | (unsigned (p[1]) << 8);
    };
    auto u32 = [&] (const unsigned char* p) -> uint32_t {
        return u16 (p) | (uint32_t (u16 (p + 2)) << 16);
    };
    char riff[12];
    bytes (riff, 12);
    if (std::string_view (riff, 4) != "RIFF" || std::string_view (riff + 8, 4) != "WAVE")
        error (v->span, "expected a RIFF WAVE sample");
    unsigned channels = 0, rate = 0, align = 0;
    for (;;) {
        unsigned char header[8];
        bytes (reinterpret_cast<char*> (header), 8);
        auto size  = u32 (header + 4);
        auto id    = std::string_view (reinterpret_cast<char*> (header), 4);
        auto start = in.tellg();
        if (id == "fmt " && size >= 16) {
            unsigned char fmt[16];
            bytes (reinterpret_cast<char*> (fmt), 16);
            channels = u16 (fmt + 2);
            rate     = u32 (fmt + 4);
            align    = u16 (fmt + 12);
        }
        if (id == "data") {
            if (channels == 0 || channels > 16 || !rate || !align || !size || size % align)
                error (v->span, "invalid WAV sample format");
            in.seekg (0, std::ios::end);
            if (in.tellg() - start < size)
                error (v->span, "truncated WAV sample data");
            return { Real (size / align) / rate, channels, size / align };
        }
        in.seekg (start + std::streamoff (size) + std::streamoff (size % 2));
    }
}
namespace
{
using Wire = GraphBuilder::Wire;
struct Audio {
    Wire channel;
    Real end;
};
Real
coordinate (V x, Real reference, Real bar) {
    if (x->type == Type::number && !std::isfinite (reference))
        error (
            x->span,
            "relative keypoints require a finite owner",
            "use seconds or a finite clip"
        );
    return x->number * (x->type == Type::number ? reference : x->type == Type::bars ? bar : 1);
}
Real
transition (V shape, Real x) {
    if (!shape || shape->name == "linear")
        return x;
    if (shape->name == "fadein" || shape->name == "fadeout") {
        auto p = shape->fields.contains ("power") ? shape->fields.at ("power")->number : 2;
        return shape->name == "fadein" ? std::pow (x, p) : 1 - std::pow (1 - x, p);
    }
    if (shape->name == "exponential") {
        const auto c = shape->fields.at ("curve")->number;
        if (c == 0)
            return x;
        if (c < 0)
            return std::expm1 (c * x) / std::expm1 (c);
        return std::exp (c * (x - 1)) * std::expm1 (-c * x) / std::expm1 (-c);
    }
    auto o = shape->fields.at ("out")->items, i = shape->fields.at ("in")->items;
    auto cubic = [] (Real t, Real a, Real b) {
        Real u = 1 - t;
        return 3 * u * u * t * a + 3 * u * t * t * b + t * t * t;
    };
    Real lo = 0, hi = 1;
    for (int j = 0; j < 60; ++j) {
        auto mid = (lo + hi) / 2;
        if (cubic (mid, o[0]->number, i[0]->number) < x)
            lo = mid;
        else
            hi = mid;
    }
    return cubic ((lo + hi) / 2, o[1]->number, i[1]->number);
}
class Builder {
    Scene&            scene_;
    V                 owner_;
    GraphBuilder      graph_{ "sona_sound" };
    uint16_t          params_ = 0;
    Trigger           trigger_;
    Real              reference_, bar_;
    std::map<V, Wire> curves_;
    template <class T>
    T
    checked (GraphBuilder::Result<T> v) {
        if (!v)
            error (owner_->span, v.error().message);
        return std::move (*v);
    }
    Wire
    c (Real n) {
        return checked (graph_.constant (static_cast<float> (n)));
    }
    Wire
    param (std::string name) {
        ++params_;
        return checked (graph_.parameter (std::move (name), 0));
    }
    std::vector<Wire>
    unit (std::string name, std::vector<Wire> args, unsigned outputs = 1) {
        return checked (graph_.unit (std::move (name), proto::Rate::ar, std::move (args), outputs));
    }
    Wire
    op (std::string name, Wire a, Wire b) {
        return unit (std::move (name), { a, b })[0];
    }
    Wire
    envelope (Wire attack, Wire release) {
        return unit ("env_perc", { attack, release, c (1), c (0) })[0];
    }
    Wire
    after (Real time) {
        if (time <= 0)
            return c (1);
        auto remaining = envelope (c (0), c (time));
        return op ("sub", c (1), op ("div", remaining, remaining));
    }
    Wire
    clamp_fraction (Wire x) {
        // pan2 saturates at either endpoint. its zero channels give exact masks for
        // clipping a spline coordinate on the audio clock, even for sub-frame knots.
        auto position   = op ("sub", op ("mul", x, c (2)), c (1));
        auto sides      = unit ("pan2", { c (1), position }, 2);
        auto below_one  = op ("div", sides[0], sides[0]);
        auto above_zero = op ("div", sides[1], sides[1]);
        return op (
            "add",
            op ("sub", c (1), below_one),
            op ("mul", x, op ("mul", below_one, above_zero))
        );
    }
    Wire
    curve (V v) {
        if (auto it = curves_.find (v); it != curves_.end())
            return it->second;
        auto& pts     = v->items;
        auto  current = c (pts.front()->items[1]->number);
        for (size_t i = 1; i < pts.size(); ++i) {
            auto& p     = pts[i]->items;
            auto& prev  = pts[i - 1]->items;
            auto  from  = coordinate (prev[0], reference_, bar_),
                  to    = coordinate (p[0], reference_, bar_);
            Real  delta = p[1]->number - prev[1]->number;
            V     shape = p.size() == 3 ? p[2] : nullptr;
            if (shape && shape->name == "step") {
                current = op ("add", current, op ("mul", c (delta), after (to)));
                continue;
            }
            // the audio-rate envelope measures progress within this segment at every frame.
            auto x = op ("sub", c (1), envelope (c (from), c (to - from)));
            if (from > 0)
                x = op ("mul", x, after (from));
            Wire y = x;
            Real power =
                shape && shape->fields.contains ("power") ? shape->fields.at ("power")->number : 2;
            if (shape && (shape->name == "fadein" || shape->name == "fadeout") && power <= 8 &&
                power == std::floor (power)) {
                auto base = shape->name == "fadein" ? x : op ("sub", c (1), x);
                y         = base;
                for (int exponent = 1; exponent < int (power); ++exponent)
                    y = op ("mul", y, base);
                if (shape->name == "fadeout")
                    y = op ("sub", c (1), y);
            } else if (shape && shape->name != "linear") {
                // subdivide the normalized transition until a linear ramp fits the error budget.
                std::vector<std::pair<Real, Real>> knots{ { 0, 0 } };
                auto                               split =
                    [&] (auto&& self, Real a, Real ya, Real b, Real yb, unsigned depth) -> void {
                    bool accept = true;
                    for (Real f : { 0.125L, 0.25L, 0.5L, 0.75L, 0.875L }) {
                        auto exact = transition (shape, a + f * (b - a));
                        accept &= std::abs (exact - (ya + f * (yb - ya))) < 0.0004L;
                    }
                    if (accept) {
                        knots.emplace_back (b, yb);
                        return;
                    }
                    if (depth >= 60 || knots.size() > 600)
                        error (shape->span, "transition exceeds graph precision limits");
                    auto m = (a + b) / 2, ym = transition (shape, m);
                    self (self, a, ya, m, ym, depth + 1);
                    self (self, m, ym, b, yb, depth + 1);
                };
                split (split, 0, 0, 1, 1, 0);
                // every segment uses the same normalized audio-rate progress.
                y = c (0);
                for (size_t j = 1; j < knots.size(); ++j) {
                    auto [a, ya] = knots[j - 1];
                    auto [b, yb] = knots[j];
                    auto ramp    = clamp_fraction (op ("div", op ("sub", x, c (a)), c (b - a)));
                    y            = op ("add", y, op ("mul", ramp, c (yb - ya)));
                }
            }
            current = op ("add", current, op ("mul", c (delta), y));
        }
        curves_.emplace (v, current);
        return current;
    }
    Wire
    buffer (V sample) {
        auto it    = std::ranges::find_if (scene_.buffers, [&] (const auto& b) {
            const auto* load = std::get_if<proto::BufLoad> (&b);
            return load && load->path == sample->name;
        });
        auto index = static_cast<size_t> (it - scene_.buffers.begin());
        if (it == scene_.buffers.end())
            scene_.buffers.push_back (proto::BufLoad{ sample->name });
        trigger_.parameters.push_back ({ params_, BufferRef{ index } });
        return param ("buffer_" + std::to_string (params_));
    }
    void
    append_shape (std::vector<Wire>& args, V envelope, const char* key) {
        std::array<Real, 5> packed{};
        if (auto it = envelope->fields.find (key); it != envelope->fields.end()) {
            const auto& shape = it->second;
            if (shape->name == "step")
                packed[0] = 1;
            else if (shape->name == "fadein" || shape->name == "fadeout") {
                packed[0] = shape->name == "fadein" ? 2 : 3;
                packed[1] =
                    shape->fields.contains ("power") ? shape->fields.at ("power")->number : 2;
            } else if (shape->name == "exponential") {
                packed[0] = 4;
                packed[1] = shape->fields.at ("curve")->number;
            } else if (shape->name == "bezier") {
                packed[0]       = 5;
                const auto& out = shape->fields.at ("out")->items;
                const auto& in  = shape->fields.at ("in")->items;
                packed[1]       = out[0]->number;
                packed[2]       = out[1]->number;
                packed[3]       = in[0]->number;
                packed[4]       = in[1]->number;
            }
        }
        for (auto value : packed)
            args.push_back (c (value));
    }
    Audio
    signal (V v, std::optional<Audio> input, std::map<V, Audio>& cache) {
        if (auto i = cache.find (v); i != cache.end())
            return i->second;
        auto out = [&] () -> Audio {
            if (v->type == Type::curve)
                return { curve (v), kInfinity };
            if (v->type != Type::signal)
                return { c (v->number), v->number ? kInfinity : 0 };
            if (v->name == "input")
                return *input;
            auto& args = v->items;
            if (v->name == "sine")
                return { unit ("sin_osc", { c (args[0]->number) })[0], kInfinity };
            if (v->name == "perc")
                return { unit ("env_perc", { c (args[0]->number), c (args[1]->number) })[0],
                         args[0]->number + args[1]->number };
            auto wire = [&] (size_t index) {
                return signal (args[index], input, cache).channel;
            };
            if (v->name == "_sine") {
                if (args[1]->type == Type::radians && args[1]->number == 0)
                    return { unit ("sin_osc", { wire (0) })[0], kInfinity };
                return { unit ("sin_pm", { wire (0), wire (1) })[0], kInfinity };
            }
            if (v->name == "_saw" || v->name == "_triangle")
                return { unit (v->name == "_saw" ? "saw_osc" : "tri_osc", { wire (0) })[0],
                         kInfinity };
            if (v->name == "_pulse")
                return { unit ("pulse_osc", { wire (0), c (0), wire (1) })[0], kInfinity };
            if (v->name == "_lowpass")
                return { unit ("res_lpf", { wire (0), wire (1), wire (2) })[0],
                         signal (args[0], input, cache).end };
            if (v->name == "_grains")
                return { unit (
                             "grains",
                             { buffer (args[0]), wire (1), wire (2), wire (3), wire (4), wire (5) }
                         )[0],
                         kInfinity };
            if (v->name == "_table_osc")
                return { unit (
                             "table_osc",
                             { buffer (args[0]), c (args[0]->number), wire (1), wire (2) }
                         )[0],
                         kInfinity };
            auto a = signal (args[0], input, cache), b = signal (args[1], input, cache);
            if (v->name == "delayed") {
                auto d   = args[1];
                Real max = d->number;
                if (d->type == Type::curve)
                    for (auto p : d->items)
                        max = std::max (max, p->items[1]->number);
                return { unit ("delay", { a.channel, b.channel })[0], a.end + max };
            }
            auto name = v->name == "+" ? "add" :
                        v->name == "-" ? "sub" :
                        v->name == "*" ? "mul" :
                                         "div";
            return { op (name, a.channel, b.channel),
                     v->name == "*" || v->name == "/" ? std::min (a.end, b.end) :
                                                        std::max (a.end, b.end) };
        }();
        cache.emplace (v, out);
        return out;
    }

public:
    Builder (Scene& scene, V owner, Routing route, Real reference, Real bar) :
        scene_ (scene),
        owner_ (owner),
        trigger_{ 0, route.group, {} },
        reference_ (reference),
        bar_ (bar) {}
    BuiltSound
    run (Routing route, std::optional<size_t> input, Real end, Real gate_seconds) {
        auto out = param ("out_bus");
        if (route.bus)
            trigger_.parameters.push_back ({ 0, BusRef{ *route.bus } });
        std::vector<Audio> channels;
        if (input) {
            auto index = params_;
            auto bus   = param ("in_bus");
            trigger_.parameters.push_back ({ index, BusRef{ *input } });
            for (auto wire : unit ("in", { bus }, 2))
                channels.push_back ({ wire, end });
        } else if (owner_->type == Type::sample) {
            auto info = inspect_sample (owner_);
            for (auto wire : unit ("play_buf", { buffer (owner_) }, std::min (2U, info.channels)))
                channels.push_back ({ wire, info.seconds });
        } else {
            std::map<V, Audio> cache;
            channels.push_back (signal (owner_->items.front(), {}, cache));
        }
        if (auto it = owner_->fields.find ("envelope"); it != owner_->fields.end()) {
            const auto& env    = it->second;
            auto        number = [&] (const char* field) {
                return env->fields.at (field)->number;
            };
            auto attack = number ("attack"), decay = number ("decay"), sustain = number ("sustain"),
                 release = number ("release");
            std::vector<Wire> args{ c (gate_seconds),
                                    c (attack),
                                    c (decay),
                                    c (sustain),
                                    c (release) };
            for (auto shape : { "attack_shape", "decay_shape", "release_shape" })
                append_shape (args, env, shape);
            auto envelope     = unit ("voice_adsr", std::move (args))[0];
            auto envelope_end = gate_seconds + release;
            if (sustain == 0 && gate_seconds >= attack + decay)
                envelope_end = attack + decay;
            for (auto& ch : channels) {
                ch.channel = op ("mul", ch.channel, envelope);
                ch.end     = std::min (ch.end, envelope_end);
            }
        }
        auto length = owner_->fields.find ("length");
        Real limit  = length == owner_->fields.end() ?
                          kInfinity :
                          length->second->number * (length->second->type == Type::bars ? bar_ : 1);
        if (sound (owner_->type))
            reference_ = std::min (channels.front().end, limit);
        if (auto it = owner_->fields.find ("effects"); it != owner_->fields.end())
            for (auto fx : it->second->items)
                for (auto& audio : channels) {
                    std::map<V, Audio> cache;
                    audio = signal (fx->items[0], audio, cache);
                }
        auto              lifetime = params_;
        auto              duration = param ("lifetime");
        auto              bounded  = params_;
        auto              finite   = param ("bounded");
        auto              timer = unit ("env_perc", { c (0), duration, c (1), c (0), finite })[0];
        auto              gate  = op ("add", op ("sub", c (1), finite), op ("div", timer, timer));
        std::vector<Wire> wires{ out };
        Real              audible = 0;
        for (auto& ch : channels) {
            wires.push_back (op ("mul", ch.channel, gate));
            audible = std::max (audible, ch.end);
        }
        if (wires.size() == 2)
            wires.push_back (wires.back());
        unit ("out", wires, 0);
        auto graph          = checked (graph_.finish());
        auto it             = std::ranges::find (scene_.definitions, graph);
        trigger_.definition = it - scene_.definitions.begin();
        if (it == scene_.definitions.end())
            scene_.definitions.push_back (std::move (graph));
        return { std::move (trigger_), std::min (audible, limit), lifetime, bounded };
    }
};
}  // namespace
Real
effect_end (V owner, Real input_end) {
    auto bound = [] (auto&& self, V v, Real input) -> Real {
        if (v->type != Type::signal)
            return v->type == Type::number && v->number == 0 ? 0 : kInfinity;
        if (v->name == "input")
            return input;
        if (v->name == "sine" || v->name == "_sine" || v->name == "_saw" ||
            v->name == "_triangle" || v->name == "_pulse" || v->name == "_table_osc" ||
            v->name == "_grains")
            return kInfinity;
        if (v->name == "_lowpass")
            return self (self, v->items[0], input);
        if (v->name == "perc")
            return v->items[0]->number + v->items[1]->number;
        auto a = self (self, v->items[0], input);
        if (v->name == "delayed") {
            auto d     = v->items[1];
            Real delay = d->number;
            for (auto& p : d->items)
                delay = std::max (delay, p->items[1]->number);
            return a + delay;
        }
        auto b = self (self, v->items[1], input);
        return v->name == "*" || v->name == "/" ? std::min (a, b) : std::max (a, b);
    };
    Real t = input_end;
    for (auto& fx : owner->fields.at ("effects")->items)
        t = bound (bound, fx->items.front(), t);
    return t;
}
BuiltSound
build_sound (
    Scene&                scene,
    V                     v,
    Routing               r,
    std::optional<size_t> input,
    Real                  end,
    Real                  reference,
    Real                  bar,
    Real                  gate
) {
    return Builder (scene, v, r, reference, bar).run (r, input, end, gate);
}
}  // namespace sona::lang
