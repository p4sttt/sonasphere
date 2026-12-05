#include "bitvm/graph.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>
#include <string_view>
#include <utility>

#include "bitvm/proto/catalog.hpp"

namespace bitvm
{
namespace
{

double
duration_frames (float seconds, std::uint32_t sample_rate) noexcept {
    return std::round (std::max (0.0, static_cast<double> (seconds)) * sample_rate);
}

double
curved_fraction (double position, double curve) noexcept {
    if (position <= 0) {
        return 0;
    }
    if (position >= 1) {
        return 1;
    }
    if (curve == 0) {
        return position;
    }
    if (curve < 0) {
        return std::expm1 (curve * position) / std::expm1 (curve);
    }
    // factoring out exp(curve) avoids overflow for arbitrarily large positive curves.
    return std::exp (curve * (position - 1)) * (-std::expm1 (-curve * position)) /
           (-std::expm1 (-curve));
}

std::optional<std::uint32_t>
bus_index (float value, std::uint32_t channel, std::uint32_t count) noexcept {
    if (!std::isfinite (value) || value < 0) {
        return std::nullopt;
    }
    const double rounded = std::round (static_cast<double> (value));
    if (rounded >= count) {
        return std::nullopt;
    }
    const auto index = static_cast<std::uint64_t> (rounded) + channel;
    if (index >= count) {
        return std::nullopt;
    }
    return static_cast<std::uint32_t> (index);
}

double
shape_fraction (double t, const float* shape) noexcept {
    if (t <= 0 || t >= 1)
        return std::clamp (t, 0.0, 1.0);
    switch (static_cast<int> (std::clamp (shape[0], 0.F, 5.F))) {
        case 1:
            return 0;
        case 2:
            return std::pow (t, std::max (std::numeric_limits<float>::min(), shape[1]));
        case 3:
            return 1 - std::pow (1 - t, std::max (std::numeric_limits<float>::min(), shape[1]));
        case 4:
            return curved_fraction (t, double (shape[1]));
        case 5: {
            auto cubic = [] (double u, double a, double b) {
                const auto v = 1 - u;
                return 3 * v * v * u * a + 3 * v * u * u * b + u * u * u;
            };
            double lo = 0, hi = 1;
            for (int i = 0; i < 20; ++i) {
                const auto mid = (lo + hi) / 2;
                if (cubic (mid, double (shape[1]), double (shape[3])) < t)
                    lo = mid;
                else
                    hi = mid;
            }
            return cubic ((lo + hi) / 2, double (shape[2]), double (shape[4]));
        }
        default:
            return t;
    }
}

double
read_sample (
    const SampleView& sample,
    std::uint32_t     base,
    std::uint32_t     length,
    double            position,
    bool              loop
) noexcept {
    const auto frame  = static_cast<std::uint32_t> (position);
    const auto next   = frame + 1 < length ? frame + 1 : (loop ? 0 : frame);
    double     result = 0;
    for (std::uint32_t channel = 0; channel < sample.channels; ++channel) {
        const auto first = sample.samples[(base + std::size_t (frame)) * sample.channels + channel];
        const auto second = sample.samples[(base + std::size_t (next)) * sample.channels + channel];
        result +=
            std::lerp (static_cast<double> (first), static_cast<double> (second), position - frame);
    }
    return result / sample.channels;
}

}  // namespace

std::expected<std::shared_ptr<const CompiledGraph>, proto::GraphError>
CompiledGraph::compile (const proto::GraphDef& graph) {
    if (auto result = proto::validate (graph); !result) {
        return std::unexpected (result.error());
    }
    static constexpr std::array<std::pair<std::string_view, Kind>, 25> kKinds = {
        std::pair{ "add", Kind::add },
        std::pair{ "sub", Kind::sub },
        std::pair{ "mul", Kind::mul },
        std::pair{ "div", Kind::div },
        std::pair{ "sin_osc", Kind::sin_osc },
        std::pair{ "sin_pm", Kind::sin_pm },
        std::pair{ "res_lpf", Kind::res_lpf },
        std::pair{ "grains", Kind::grains },
        std::pair{ "table_osc", Kind::table_osc },
        std::pair{ "voice_adsr", Kind::voice_adsr },
        std::pair{ "env_perc", Kind::env_perc },
        std::pair{ "env_asr", Kind::env_asr },
        std::pair{ "out", Kind::out },
        std::pair{ "saw_osc", Kind::saw_osc },
        std::pair{ "tri_osc", Kind::tri_osc },
        std::pair{ "pulse_osc", Kind::pulse_osc },
        std::pair{ "white_noise", Kind::white_noise },
        std::pair{ "env_adsr", Kind::env_adsr },
        std::pair{ "lpf", Kind::lpf },
        std::pair{ "hpf", Kind::hpf },
        std::pair{ "delay", Kind::delay },
        std::pair{ "reverb", Kind::reverb },
        std::pair{ "pan2", Kind::pan2 },
        std::pair{ "play_buf", Kind::play_buf },
        std::pair{ "in", Kind::in }
    };
    const auto resolve = [] (std::string_view name) -> std::optional<Kind> {
        for (const auto& [candidate, kind] : kKinds) {
            if (candidate == name) {
                return kind;
            }
        }
        return std::nullopt;
    };
    for (const auto& entry : proto::catalog()) {
        if (!resolve (entry.name)) {
            return std::unexpected (proto::GraphError{ "catalog unit has no dsp implementation" });
        }
    }

    auto result    = std::shared_ptr<CompiledGraph> (new CompiledGraph);
    result->graph_ = graph;
    result->units_.reserve (graph.units.size());
    for (const auto& unit : graph.units) {
        const auto* spec = proto::find_unit (graph.types[unit.type]);
        Unit        compiled{ *resolve (spec->name),
                              unit.rate,
                              static_cast<std::uint32_t> (result->inputs_.size()),
                              result->output_count_,
                              static_cast<std::uint16_t> (unit.inputs.size()),
                              unit.n_out };
        for (std::size_t index = 0; index < unit.inputs.size(); ++index) {
            const auto& input = unit.inputs[index];
            const auto  mode =
                index < spec->inputs.size() ? spec->inputs[index].read : spec->variadic->read;
            const auto    read         = proto::effective_read (mode, unit.rate);
            std::uint32_t source_index = input.index;
            bool          audio_source = false;
            if (input.src == proto::InputSource::unit) {
                const auto& source = result->units_[input.index];
                source_index       = source.output_offset + input.output;
                audio_source       = source.rate == proto::Rate::ar;
            }
            result->inputs_.push_back ({ input.src, read, source_index, audio_source });
        }
        result->output_count_ += unit.n_out;
        result->grain_units_ += compiled.kind == Kind::grains;
        result->delays_ += compiled.kind == Kind::delay;
        result->reverbs_ += compiled.kind == Kind::reverb;
        result->units_.push_back (compiled);
    }
    return std::shared_ptr<const CompiledGraph> (std::move (result));
}

const proto::GraphDef&
CompiledGraph::graph () const noexcept {
    return graph_;
}

std::uint64_t
CompiledGraph::effect_bytes (std::uint32_t sample_rate) const noexcept {
    return delay_reverb_bytes (sample_rate) +
           static_cast<std::uint64_t> (grain_units_) * sizeof (GraphInstance::GrainBank);
}

std::uint64_t
CompiledGraph::delay_reverb_bytes (std::uint32_t sample_rate) const noexcept {
    return sizeof (float) *
           (static_cast<std::uint64_t> (delays_) * sample_rate +
            static_cast<std::uint64_t> (reverbs_) * ReverbLayout (sample_rate).samples());
}

GraphInstance::GraphInstance (
    std::shared_ptr<const CompiledGraph> graph,
    std::uint32_t                        sample_rate,
    std::uint16_t                        block_size,
    std::span<const proto::Pair>         params,
    std::span<const SampleView>          buffers
) :
    graph_ (std::move (graph)),
    sample_rate_ (std::max (sample_rate, 1U)),
    block_size_ (std::max<std::uint16_t> (block_size, 1)),
    params_ (graph_->graph_.params.size()),
    first_params_ (params_.size()),
    inputs_ (graph_->inputs_.size()),
    outputs_ (graph_->output_count_),
    first_outputs_ (outputs_.size()),
    states_ (graph_->units_.size()),
    buffers_ (buffers),
    grain_banks_ (graph_->grain_units_),
    reverb_ (sample_rate_),
    effect_memory_ (graph_->delay_reverb_bytes (sample_rate_) / sizeof (float)) {
    std::size_t effect_offset = 0;
    for (std::size_t index = 0; index < params_.size(); ++index) {
        params_[index].value = graph_->graph_.params[index].default_value;
    }
    for (const auto& param : params) {
        set_param (param.index, param.value, 0);
    }
    for (std::size_t index = 0; index < params_.size(); ++index) {
        first_params_[index] = finite_sample (params_[index].value);
    }
    for (std::size_t index = 0, grain_index = 0; index < graph_->units_.size(); ++index) {
        const auto& unit = graph_->units_[index];
        for (std::uint16_t item = 0; item < unit.input_count; ++item) {
            const auto  flat  = unit.input_offset + item;
            const auto& input = graph_->inputs_[flat];
            switch (input.source) {
                case proto::InputSource::constant: {
                    inputs_[flat] = graph_->graph_.consts[input.index];
                    break;
                }
                case proto::InputSource::param: {
                    inputs_[flat] = first_params_[input.index];
                    break;
                }
                case proto::InputSource::unit: {
                    inputs_[flat] = outputs_[input.index];
                    break;
                }
            }
        }
        states_[index].effect_offset = effect_offset;
        if (unit.kind == CompiledGraph::Kind::grains) {
            states_[index].effect_offset = grain_index++;
        } else if (unit.kind == CompiledGraph::Kind::delay) {
            effect_offset += sample_rate_;
        } else if (unit.kind == CompiledGraph::Kind::reverb) {
            effect_offset += reverb_.samples();
        }
        if (unit.rate == proto::Rate::ir) {
            evaluate (index, nullptr, 0);
        }
    }
}

std::uint16_t
GraphInstance::param_count () const noexcept {
    return static_cast<std::uint16_t> (params_.size());
}

void
GraphInstance::set_param (std::uint16_t index, float value, std::uint64_t ramp_frames) noexcept {
    if (index >= params_.size() || !std::isfinite (value)) {
        return;
    }
    auto& param     = params_[index];
    param.target    = value;
    param.remaining = ramp_frames;
    if (ramp_frames == 0) {
        param.value = value;
        param.step  = 0;
    } else {
        param.step =
            (static_cast<double> (value) - param.value) / static_cast<double> (ramp_frames);
    }
}

void
GraphInstance::prepare_inputs (std::size_t index) noexcept {
    const auto& unit  = graph_->units_[index];
    const auto& state = states_[index];
    for (std::uint16_t item = 0; item < unit.input_count; ++item) {
        const auto  flat  = unit.input_offset + item;
        const auto& input = graph_->inputs_[flat];
        if (input.read == proto::Rate::ir) {
            // direct parameters were latched in the constructor; unit sources become ready
            // in topological order at the first active frame.
            if (!state.initialized && input.source == proto::InputSource::unit) {
                inputs_[flat] = outputs_[input.index];
            }
            continue;
        }
        switch (input.source) {
            case proto::InputSource::constant: {
                break;
            }
            case proto::InputSource::param: {
                inputs_[flat] = first_params_[input.index];
                break;
            }
            case proto::InputSource::unit: {
                inputs_[flat] = input.read == proto::Rate::kr && input.audio_source ?
                                    first_outputs_[input.index] :
                                    outputs_[input.index];
                break;
            }
        }
    }
}

void
GraphInstance::play_buffer (State& state, const float* args, std::span<float> channels) noexcept {
    std::ranges::fill (channels, 0.F);
    if (state.stage == Stage::finished) {
        return;
    }
    const auto id     = bus_index (args[0], 0, static_cast<std::uint32_t> (buffers_.size()));
    const auto finish = [&] {
        state.stage = Stage::finished;
        state.done  = args[4] == 1.F;
    };
    if (!id || buffers_[*id].frames == 0) {
        finish();
        return;
    }
    const auto& sample = buffers_[*id];
    if (!state.initialized) {
        state.generation = sample.generation;
        state.phase      = static_cast<double> (args[2]);
    } else if (sample.generation != state.generation) {
        finish();
        return;
    }
    const bool loop = args[3] > 0;
    if (state.phase < 0 || state.phase >= sample.frames) {
        if (!loop) {
            finish();
            return;
        }
        state.phase = std::fmod (state.phase, sample.frames);
        if (state.phase < 0) {
            state.phase += sample.frames;
        }
        // adding a tiny negative remainder to the length can round up to the endpoint.
        if (state.phase >= sample.frames) {
            state.phase = 0;
        }
    }
    const auto frame  = static_cast<std::uint32_t> (state.phase);
    const auto next   = frame == sample.frames - 1 ? (loop ? 0U : frame) : frame + 1;
    const auto count  = std::min<std::size_t> (channels.size(), sample.channels);
    const auto source = [&] (std::size_t f, std::size_t ch) {
        return static_cast<double> (sample.samples[f * sample.channels + ch]);
    };
    for (std::size_t ch = 0; ch < count; ++ch) {
        channels[ch] =
            finite_sample (std::lerp (source (frame, ch), source (next, ch), state.phase - frame));
    }
    const double speed = std::clamp (static_cast<double> (args[1]), -64.0, 64.0);
    state.phase += speed * sample.sample_rate / sample_rate_;
    if (!loop && (state.phase < 0 || state.phase >= sample.frames)) {
        finish();
    }
}

const SampleView*
GraphInstance::synth_buffer (State& state, float buffer) const noexcept {
    if (state.stage == Stage::finished)
        return nullptr;
    const auto id = bus_index (buffer, 0, static_cast<std::uint32_t> (buffers_.size()));
    if (!id || !buffers_[*id].frames ||
        (state.initialized && state.generation != buffers_[*id].generation)) {
        state.stage = Stage::finished;
        return nullptr;
    }
    state.generation = buffers_[*id].generation;
    return &buffers_[*id];
}

float
GraphInstance::render_grains (State& state, const float* args) noexcept {
    const auto* sample = synth_buffer (state, args[0]);
    if (!sample)
        return 0.F;
    const auto size    = std::max (2.0, duration_frames (args[3], sample_rate_));
    auto&      bank    = grain_banks_[state.effect_offset];
    const auto density = std::clamp (
        static_cast<double> (args[4]),
        0.0,
        std::min (double (sample_rate_), kMaxGrains * sample_rate_ / size)
    );
    if (!state.initialized)
        state.phase = 1;
    if (state.phase + 1e-12 >= 1) {
        state.phase = std::max (0.0, state.phase - 1);
        if (bank.count < bank.grains.size()) {
            const auto at       = args[2] > 0 ? double (args[1]) * sample->sample_rate :
                                                double (args[1]) * sample->frames;
            const auto position = std::clamp (at, 0.0, double (sample->frames - 1));
            const auto step =
                std::clamp (double (args[5]), -64.0, 64.0) * sample->sample_rate / sample_rate_;
            bank.grains[bank.count++] = { position, step, 0 };
        }
    }
    state.phase += density / sample_rate_;
    double out = 0;
    for (std::size_t i = 0; i < bank.count;) {
        auto& grain = bank.grains[i];
        if (grain.age >= size || grain.position < 0 || grain.position >= sample->frames) {
            grain = bank.grains[--bank.count];
            continue;
        }
        const double window = 0.5 - 0.5 * std::cos (2 * std::numbers::pi * grain.age / (size - 1));
        out += window * read_sample (*sample, 0, sample->frames, grain.position, false);
        grain.position += grain.step;
        ++grain.age;
        if (grain.age >= size || grain.position < 0 || grain.position >= sample->frames)
            grain = bank.grains[--bank.count];
        else
            ++i;
    }
    return finite_sample (out);
}

float
GraphInstance::render_table (State& state, const float* args) noexcept {
    const auto* sample = synth_buffer (state, args[0]);
    if (!sample || args[1] < 2 || double (args[1]) > sample->frames ||
        std::floor (args[1]) != args[1])
        return 0.F;
    const auto width = static_cast<std::uint32_t> (args[1]);
    if (sample->frames % width)
        return 0.F;
    const auto waves    = sample->frames / width;
    const auto wave     = std::clamp (double (args[3]), 0.0, 1.0) * (waves - 1);
    const auto left     = static_cast<std::uint32_t> (wave);
    const auto right    = std::min (left + 1, waves - 1);
    const auto position = state.phase * width;
    const auto a        = read_sample (*sample, left * width, width, position, true);
    const auto b        = read_sample (*sample, right * width, width, position, true);
    state.phase += std::fmod (double (args[2]) / sample_rate_, 1.0);
    state.phase -= std::floor (state.phase);
    return finite_sample (std::lerp (a, b, wave - left));
}

void
GraphInstance::evaluate (std::size_t index, Buses* buses, std::uint16_t offset) noexcept {
    const auto&  unit  = graph_->units_[index];
    auto&        state = states_[index];
    const auto*  args  = inputs_.data() + unit.input_offset;
    const double delta =
        state.initialized ? static_cast<double> (active_frames_ - state.last_frame) : 0;
    using Kind = CompiledGraph::Kind;
    switch (unit.kind) {
        case Kind::add: {
            outputs_[unit.output_offset] =
                finite_sample (static_cast<double> (args[0]) + static_cast<double> (args[1]));
            break;
        }
        case Kind::sub: {
            outputs_[unit.output_offset] =
                finite_sample (static_cast<double> (args[0]) - static_cast<double> (args[1]));
            break;
        }
        case Kind::mul: {
            outputs_[unit.output_offset] =
                finite_sample (static_cast<double> (args[0]) * static_cast<double> (args[1]));
            break;
        }
        case Kind::div: {
            outputs_[unit.output_offset] =
                args[1] == 0 ?
                    0.0F :
                    finite_sample (static_cast<double> (args[0]) / static_cast<double> (args[1]));
            break;
        }
        case Kind::saw_osc:
        case Kind::tri_osc:
        case Kind::pulse_osc:
        case Kind::sin_osc:
        case Kind::sin_pm: {
            if (!state.initialized) {
                state.phase = unit.kind == Kind::sin_pm ? 0 : double (args[1]);
            } else {
                state.phase += std::fmod (state.frequency / sample_rate_ * delta, 1.0);
            }
            state.phase -= std::floor (state.phase);
            double wave;
            if (unit.kind == Kind::saw_osc) {
                wave = 2 * state.phase - 1;
            } else if (unit.kind == Kind::tri_osc) {
                wave = 1 - 4 * std::abs (state.phase - 0.5);
            } else if (unit.kind == Kind::pulse_osc) {
                wave = state.phase < std::clamp (static_cast<double> (args[2]), 0.0, 1.0) ? 1 : -1;
            } else {
                wave = std::sin (
                    2 * std::numbers::pi * state.phase +
                    (unit.kind == Kind::sin_pm ? double (args[1]) : 0)
                );
            }
            outputs_[unit.output_offset] = finite_sample (wave);
            state.frequency              = args[0];
            break;
        }
        case Kind::voice_adsr: {
            const auto   gate    = duration_frames (args[0], sample_rate_);
            const auto   attack  = duration_frames (args[1], sample_rate_);
            const auto   decay   = duration_frames (args[2], sample_rate_);
            const double sustain = std::clamp (double (args[3]), 0.0, 1.0);
            const auto   release = duration_frames (args[4], sample_rate_);
            const auto   frame   = static_cast<double> (active_frames_);
            const auto   on      = [&] (double t) {
                if (t < attack)
                    return shape_fraction (t / attack, args + 5);
                if (t < attack + decay)
                    return std::lerp (
                        1.0,
                        sustain,
                        shape_fraction ((t - attack) / decay, args + 10)
                    );
                return sustain;
            };
            double level = 0;
            if (frame < gate)
                level = on (frame);
            else if (frame < gate + release) {
                if (frame == gate)
                    state.segment_start = on (gate);
                level = state.segment_start *
                        (1 - shape_fraction ((frame - gate) / release, args + 15));
            }
            outputs_[unit.output_offset] = finite_sample (level);
            break;
        }
        case Kind::res_lpf: {
            const double cutoff = std::clamp (double (args[1]), 0.0, sample_rate_ * 0.49);
            const double q      = std::clamp (double (args[2]), 0.05, 40.0);
            if (!state.initialized || state.frequency != cutoff) {
                state.frequency   = cutoff;
                state.coefficient = std::tan (std::numbers::pi * cutoff / sample_rate_);
            }
            const auto g                 = state.coefficient;
            const auto norm              = 1 / (1 + g * (g + 1 / q));
            const auto difference        = double (args[0]) - state.segment_start;
            const auto band              = norm * (state.value + g * difference);
            const auto low               = state.segment_start + g * band;
            state.value                  = 2 * band - state.value;
            state.segment_start          = 2 * low - state.segment_start;
            outputs_[unit.output_offset] = finite_sample (low);
            break;
        }
        case Kind::grains:
            outputs_[unit.output_offset] = render_grains (state, args);
            break;
        case Kind::table_osc:
            outputs_[unit.output_offset] = render_table (state, args);
            break;
        case Kind::env_perc: {
            const double attack  = duration_frames (args[0], sample_rate_);
            const double release = duration_frames (args[1], sample_rate_);
            const double frame   = static_cast<double> (active_frames_);
            double       value   = 0;
            if (frame < attack) {
                value = static_cast<double> (args[2]) * curved_fraction (frame / attack, args[3]);
            } else if (frame < attack + release) {
                value = static_cast<double> (args[2]) *
                        (1 - curved_fraction ((frame - attack) / release, args[3]));
            } else {
                state.done = args[4] == 1.0F;
            }
            outputs_[unit.output_offset] = finite_sample (value);
            break;
        }
        case Kind::env_adsr:
        case Kind::env_asr: {
            const bool   adsr    = unit.kind == Kind::env_adsr;
            const double attack  = duration_frames (args[1], sample_rate_);
            const double decay   = adsr ? duration_frames (args[2], sample_rate_) : 0;
            const double peak    = adsr ? 1.F : args[2];
            const double sustain = adsr ? std::clamp (args[3], 0.F, 1.F) : args[2];
            const double release = duration_frames (args[adsr ? 4 : 3], sample_rate_);
            const bool   gate    = args[0] > 0;
            const auto   advance = [&] {
                const auto t = state.segment_elapsed;
                if (state.stage == Stage::attack) {
                    if (t < attack) {
                        state.value = std::lerp (state.segment_start, peak, t / attack);
                    } else if (t < attack + decay) {
                        state.value = std::lerp (peak, sustain, (t - attack) / decay);
                    } else {
                        state.value = sustain;
                        state.stage = Stage::sustain;
                    }
                } else if (state.stage == Stage::release) {
                    if (t < release) {
                        state.value = state.segment_start * (1 - t / release);
                    } else {
                        state.value = 0;
                        state.stage = Stage::finished;
                    }
                }
            };
            if (!state.initialized) {
                state.gate  = gate;
                state.stage = gate ? Stage::attack : Stage::finished;
            }
            state.segment_elapsed += delta;
            advance();
            if (gate != state.gate) {
                state.gate            = gate;
                state.stage           = gate ? Stage::attack : Stage::release;
                state.segment_start   = state.value;
                state.segment_elapsed = 0;
                advance();
            }
            state.done = state.stage == Stage::finished && args[adsr ? 5 : 4] == 1.F;
            outputs_[unit.output_offset] = finite_sample (state.value);
            break;
        }
        case Kind::white_noise: {
            if (!state.initialized) {
                state.random = static_cast<std::uint32_t> (std::clamp (args[0], 1.F, 16777215.F));
            }
            auto& x = state.random;
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            outputs_[unit.output_offset] = static_cast<float> (x >> 8) / 8388608.F - 1.F;
            break;
        }
        case Kind::lpf:
        case Kind::hpf: {
            const double cutoff =
                std::clamp (static_cast<double> (args[1]), 0.0, 0.5 * sample_rate_);
            if (!state.initialized || state.frequency != cutoff) {
                state.frequency   = cutoff;
                state.coefficient = -std::expm1 (-2 * std::numbers::pi * cutoff / sample_rate_);
            }
            const double input = args[0];
            state.value += state.coefficient * (input - state.value);
            outputs_[unit.output_offset] =
                finite_sample (unit.kind == Kind::lpf ? state.value : input - state.value);
            break;
        }
        case Kind::delay: {
            auto line = std::span (effect_memory_).subspan (state.effect_offset, sample_rate_);
            outputs_[unit.output_offset] =
                delay_sample (line, active_frames_, args[0], args[1], args[2]);
            break;
        }
        case Kind::reverb: {
            auto lines = std::span (effect_memory_).subspan (state.effect_offset);
            outputs_[unit.output_offset] =
                reverb_.process (lines, active_frames_, args[0], args[1], args[2]);
            break;
        }
        case Kind::pan2: {
            const double position = std::clamp (args[1], -1.F, 1.F);
            const double angle    = (position + 1) * std::numbers::pi / 4;
            const double signal   = args[0];
            outputs_[unit.output_offset] =
                position == 1 ? 0.F : finite_sample (signal * std::cos (angle));
            outputs_[unit.output_offset + 1] = finite_sample (signal * std::sin (angle));
            break;
        }
        case Kind::play_buf: {
            play_buffer (
                state,
                args,
                std::span (outputs_).subspan (unit.output_offset, unit.output_count)
            );
            break;
        }
        case Kind::out: {
            const bool audio = unit.rate == proto::Rate::ar;
            const auto count = audio ? buses->audio_count() : buses->control_count();
            for (std::uint16_t channel = 0; channel < unit.input_count - 1; ++channel) {
                if (auto bus = bus_index (args[0], channel, count)) {
                    if (audio) {
                        buses->add_audio (*bus, offset, args[channel + 1]);
                    } else {
                        buses->write_control (*bus, args[channel + 1]);
                    }
                }
            }
            break;
        }
        case Kind::in: {
            const bool audio = unit.rate == proto::Rate::ar;
            const auto count = audio ? buses->audio_count() : buses->control_count();
            for (std::uint8_t channel = 0; channel < unit.output_count; ++channel) {
                const auto bus                         = bus_index (args[0], channel, count);
                outputs_[unit.output_offset + channel] = !bus  ? 0.0F :
                                                         audio ? buses->read_audio (*bus, offset) :
                                                                 buses->read_control (*bus);
            }
            break;
        }
    }
    state.initialized = true;
    state.last_frame  = active_frames_;
}

bool
GraphInstance::process (Buses& buses, std::uint16_t offset) noexcept {
    if (offset >= block_size_) {
        return false;
    }
    for (auto& param : params_) {
        if (param.remaining != 0) {
            --param.remaining;
            param.value = param.remaining == 0 ? param.target : param.value + param.step;
        }
    }
    const bool first =
        active_frames_ == 0 || offset == 0 || block_generation_ != buses.block_generation();
    block_generation_ = buses.block_generation();
    if (first) {
        for (std::size_t index = 0; index < params_.size(); ++index) {
            first_params_[index] = finite_sample (params_[index].value);
        }
    }
    bool done = false;
    for (std::size_t index = 0; index < graph_->units_.size(); ++index) {
        const auto& unit = graph_->units_[index];
        if (unit.rate == proto::Rate::ar || (unit.rate == proto::Rate::kr && first)) {
            prepare_inputs (index);
            evaluate (index, &buses, offset);
        }
        if (first) {
            for (std::uint8_t output = 0; output < unit.output_count; ++output) {
                first_outputs_[unit.output_offset + output] = outputs_[unit.output_offset + output];
            }
        }
        done = done || states_[index].done;
    }
    ++active_frames_;
    return done;
}

}  // namespace bitvm
