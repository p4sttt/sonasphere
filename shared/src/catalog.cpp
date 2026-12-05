#include "bitvm/proto/catalog.hpp"

#include <array>
#include <charconv>

namespace bitvm::proto
{
namespace
{

constexpr std::uint8_t kIr = 1U << static_cast<unsigned> (Rate::ir);
constexpr std::uint8_t kKr = 1U << static_cast<unsigned> (Rate::kr);
constexpr std::uint8_t kAr = 1U << static_cast<unsigned> (Rate::ar);

// the tables below are laid out by hand: one argument per line, labelled, so that a reader
// sees what each value means. clang-format would pack them.
// clang-format off

constexpr InputSpec kBinaryInputs[] = {
    {
        /* name: */          "a",
        /* required: */      true,
        /* default_value: */ 0.0F,
        /* read: */          InputRead::unit,
    },
    {
        /* name: */          "b",
        /* required: */      true,
        /* default_value: */ 0.0F,
        /* read: */          InputRead::unit,
    },
};

constexpr InputSpec kSinOscInputs[] = {
    {
        /* name: */          "freq",
        /* required: */      false,
        /* default_value: */ 440.0F,
        /* read: */          InputRead::unit,
    },
    {
        /* name: */          "phase",
        /* required: */      false,
        /* default_value: */ 0.0F,
        /* read: */          InputRead::ir,
    },
};

constexpr InputSpec kEnvPercInputs[] = {
    {
        /* name: */          "attack",
        /* required: */      false,
        /* default_value: */ 0.01F,
        /* read: */          InputRead::ir,
    },
    {
        /* name: */          "release",
        /* required: */      false,
        /* default_value: */ 1.0F,
        /* read: */          InputRead::ir,
    },
    {
        /* name: */          "level",
        /* required: */      false,
        /* default_value: */ 1.0F,
        /* read: */          InputRead::ir,
    },
    {
        /* name: */          "curve",
        /* required: */      false,
        /* default_value: */ -4.0F,
        /* read: */          InputRead::ir,
    },
    {
        /* name: */          "done",
        /* required: */      false,
        /* default_value: */ 0.0F,
        /* read: */          InputRead::ir,
    },
};

constexpr InputSpec kEnvAsrInputs[] = {
    {
        /* name: */          "gate",
        /* required: */      false,
        /* default_value: */ 1.0F,
        /* read: */          InputRead::kr,
    },
    {
        /* name: */          "attack",
        /* required: */      false,
        /* default_value: */ 0.01F,
        /* read: */          InputRead::ir,
    },
    {
        /* name: */          "level",
        /* required: */      false,
        /* default_value: */ 1.0F,
        /* read: */          InputRead::ir,
    },
    {
        /* name: */          "release",
        /* required: */      false,
        /* default_value: */ 0.3F,
        /* read: */          InputRead::ir,
    },
    {
        /* name: */          "done",
        /* required: */      false,
        /* default_value: */ 0.0F,
        /* read: */          InputRead::ir,
    },
};

constexpr InputSpec kOutInputs[] = {
    {
        /* name: */          "bus",
        /* required: */      true,
        /* default_value: */ 0.0F,
        /* read: */          InputRead::kr,
    },
};

constexpr InputSpec kInInputs[] = {
    {
        /* name: */          "bus",
        /* required: */      true,
        /* default_value: */ 0.0F,
        /* read: */          InputRead::kr,
    },
};

constexpr InputSpec kPulseInputs[] = {
    { "freq", false, 440.0F, InputRead::unit },
    { "phase", false, 0.0F, InputRead::ir },
    { "width", false, 0.5F, InputRead::unit },
};

constexpr InputSpec kNoiseInputs[] = {
    { "seed", false, 1.0F, InputRead::ir },
};

constexpr InputSpec kAdsrInputs[] = {
    { "gate", false, 1.0F, InputRead::kr },
    { "attack", false, 0.01F, InputRead::ir },
    { "decay", false, 0.1F, InputRead::ir },
    { "sustain", false, 0.7F, InputRead::ir },
    { "release", false, 0.3F, InputRead::ir },
    { "done", false, 0.0F, InputRead::ir },
};

constexpr InputSpec kFilterInputs[] = {
    { "signal", true, 0.0F, InputRead::unit },
    { "cutoff", false, 1000.0F, InputRead::unit },
};

constexpr InputSpec kDelayInputs[] = {
    { "signal", true, 0.0F, InputRead::unit },
    { "seconds", false, 0.25F, InputRead::unit },
    { "feedback", false, 0.0F, InputRead::unit },
};

constexpr InputSpec kReverbInputs[] = {
    { "signal", true, 0.0F, InputRead::unit },
    { "feedback", false, 0.75F, InputRead::unit },
    { "mix", false, 0.25F, InputRead::unit },
};

constexpr InputSpec kPanInputs[] = {
    { "signal", true, 0.0F, InputRead::unit },
    { "position", false, 0.0F, InputRead::unit },
};

constexpr InputSpec kPlayInputs[] = {
    { "buf", true, 0.0F, InputRead::ir },
    { "speed", false, 1.0F, InputRead::unit },
    { "start", false, 0.0F, InputRead::ir },
    { "loop", false, 0.0F, InputRead::ir },
    { "done", false, 0.0F, InputRead::ir },
};

constexpr InputSpec kPhaseOscInputs[] = {
    { "freq", true, 0.0F, InputRead::unit },
    { "phase", false, 0.0F, InputRead::unit },
};
constexpr InputSpec kResonantFilterInputs[] = {
    { "signal", true, 0.0F, InputRead::unit },
    { "cutoff", true, 0.0F, InputRead::unit },
    { "resonance", false, 0.707F, InputRead::unit },
};
constexpr InputSpec kGrainInputs[] = {
    { "buf", true, 0.0F, InputRead::ir },
    { "position", true, 0.0F, InputRead::unit },
    { "seconds_position", false, 0.0F, InputRead::ir },
    { "size", true, 0.0F, InputRead::ir },
    { "density", true, 0.0F, InputRead::unit },
    { "speed", false, 1.0F, InputRead::unit },
};
constexpr InputSpec kTableInputs[] = {
    { "buf", true, 0.0F, InputRead::ir },
    { "frame_size", true, 0.0F, InputRead::ir },
    { "freq", true, 0.0F, InputRead::unit },
    { "position", false, 0.0F, InputRead::unit },
};
constexpr InputSpec kVoiceAdsrInputs[] = {
    { "gate_seconds", true, 0.0F, InputRead::ir },
    { "attack", true, 0.0F, InputRead::ir },
    { "decay", true, 0.0F, InputRead::ir },
    { "sustain", true, 0.0F, InputRead::ir },
    { "release", true, 0.0F, InputRead::ir },
    { "attack_shape", true, 0.0F, InputRead::ir },
    { "attack_a", true, 0.0F, InputRead::ir },
    { "attack_b", true, 0.0F, InputRead::ir },
    { "attack_c", true, 0.0F, InputRead::ir },
    { "attack_d", true, 0.0F, InputRead::ir },
    { "decay_shape", true, 0.0F, InputRead::ir },
    { "decay_a", true, 0.0F, InputRead::ir },
    { "decay_b", true, 0.0F, InputRead::ir },
    { "decay_c", true, 0.0F, InputRead::ir },
    { "decay_d", true, 0.0F, InputRead::ir },
    { "release_shape", true, 0.0F, InputRead::ir },
    { "release_a", true, 0.0F, InputRead::ir },
    { "release_b", true, 0.0F, InputRead::ir },
    { "release_c", true, 0.0F, InputRead::ir },
    { "release_d", true, 0.0F, InputRead::ir },
};

constexpr std::array kUnits = {
    UnitSpec{ "sin_pm", kAr, kPhaseOscInputs, std::nullopt, 1, 1, false,
              "sine with audio-rate phase displacement in radians" },
    UnitSpec{ "res_lpf", kAr, kResonantFilterInputs, std::nullopt, 1, 1, false,
              "two-pole low-pass filter with Q" },
    UnitSpec{ "grains", kAr, kGrainInputs, std::nullopt, 1, 1, false,
              "overlapping Hann-windowed grains from a sample buffer" },
    UnitSpec{ "table_osc", kAr, kTableInputs, std::nullopt, 1, 1, false,
              "phase-continuous interpolated wavetable oscillator" },
    UnitSpec{ "voice_adsr", kAr, kVoiceAdsrInputs, std::nullopt, 1, 1, false,
              "timed ADSR with independent segment shapes" },

    UnitSpec{
        /* name: */        "add",
        /* rates: */       kIr | kKr | kAr,
        /* inputs: */      kBinaryInputs,
        /* variadic: */    std::nullopt,
        /* min_outputs: */ 1,
        /* max_outputs: */ 1,
        /* done: */        false,
        /* description: */ "a + b",
    },
    UnitSpec{
        /* name: */        "sub",
        /* rates: */       kIr | kKr | kAr,
        /* inputs: */      kBinaryInputs,
        /* variadic: */    std::nullopt,
        /* min_outputs: */ 1,
        /* max_outputs: */ 1,
        /* done: */        false,
        /* description: */ "a - b",
    },
    UnitSpec{
        /* name: */        "mul",
        /* rates: */       kIr | kKr | kAr,
        /* inputs: */      kBinaryInputs,
        /* variadic: */    std::nullopt,
        /* min_outputs: */ 1,
        /* max_outputs: */ 1,
        /* done: */        false,
        /* description: */ "a * b",
    },
    UnitSpec{
        /* name: */        "div",
        /* rates: */       kIr | kKr | kAr,
        /* inputs: */      kBinaryInputs,
        /* variadic: */    std::nullopt,
        /* min_outputs: */ 1,
        /* max_outputs: */ 1,
        /* done: */        false,
        /* description: */ "a / b, 0 when b is 0",
    },
    UnitSpec{
        /* name: */        "sin_osc",
        /* rates: */       kKr | kAr,
        /* inputs: */      kSinOscInputs,
        /* variadic: */    std::nullopt,
        /* min_outputs: */ 1,
        /* max_outputs: */ 1,
        /* done: */        false,
        /* description: */ "sine oscillator of amplitude 1, phase in turns",
    },
    UnitSpec{
        /* name: */        "env_perc",
        /* rates: */       kKr | kAr,
        /* inputs: */      kEnvPercInputs,
        /* variadic: */    std::nullopt,
        /* min_outputs: */ 1,
        /* max_outputs: */ 1,
        /* done: */        true,
        /* description: */ "percussive envelope: attack to level, then release to 0, both curved",
    },
    UnitSpec{
        /* name: */        "env_asr",
        /* rates: */       kKr | kAr,
        /* inputs: */      kEnvAsrInputs,
        /* variadic: */    std::nullopt,
        /* min_outputs: */ 1,
        /* max_outputs: */ 1,
        /* done: */        true,
        /* description: */ "attack, sustain and release envelope driven by gate",
    },
    UnitSpec{
        /* name: */        "out",
        /* rates: */       kKr | kAr,
        /* inputs: */      kOutInputs,
        /* variadic: */    VariadicSpec{
            /* name: */      "channels",
            /* read: */      InputRead::unit,
            /* min_count: */ 1,
            /* max_count: */ 64,
        },
        /* min_outputs: */ 0,
        /* max_outputs: */ 0,
        /* done: */        false,
        /* description: */ "writes channels to consecutive buses starting at bus",
    },
    UnitSpec{
        /* name: */        "in",
        /* rates: */       kKr | kAr,
        /* inputs: */      kInInputs,
        /* variadic: */    std::nullopt,
        /* min_outputs: */ 1,
        /* max_outputs: */ 64,
        /* done: */        false,
        /* description: */ "reads consecutive buses starting at bus",
    },
    UnitSpec{ "saw_osc", kKr | kAr, kSinOscInputs, std::nullopt, 1, 1, false,
              "rising saw oscillator, phase in turns" },
    UnitSpec{ "tri_osc", kKr | kAr, kSinOscInputs, std::nullopt, 1, 1, false,
              "triangle oscillator, phase in turns" },
    UnitSpec{ "pulse_osc", kKr | kAr, kPulseInputs, std::nullopt, 1, 1, false,
              "bipolar pulse oscillator with variable width" },
    UnitSpec{ "white_noise", kKr | kAr, kNoiseInputs, std::nullopt, 1, 1, false,
              "seeded xorshift32 white noise" },
    UnitSpec{ "env_adsr", kAr, kAdsrInputs, std::nullopt, 1, 1, true,
              "linear gated attack, decay, sustain and release" },
    UnitSpec{ "lpf", kAr, kFilterInputs, std::nullopt, 1, 1, false,
              "one-pole low-pass filter, cutoff in hertz" },
    UnitSpec{ "hpf", kAr, kFilterInputs, std::nullopt, 1, 1, false,
              "complementary one-pole high-pass filter, cutoff in hertz" },
    UnitSpec{ "delay", kAr, kDelayInputs, std::nullopt, 1, 1, false,
              "wet feedback delay, one sample to one second" },
    UnitSpec{ "reverb", kAr, kReverbInputs, std::nullopt, 1, 1, false,
              "mono schroeder reverberator with dry/wet mix" },
    UnitSpec{ "pan2", kAr, kPanInputs, std::nullopt, 2, 2, false,
              "equal-power stereo pan from -1 to 1" },
    UnitSpec{ "play_buf", kAr, kPlayInputs, std::nullopt, 1, 16, true,
              "linearly interpolated sample playback at source rate" },
};

// clang-format on

std::string_view
read_name (InputRead read) {
    switch (read) {
        case InputRead::ir: {
            return "ir";
        }
        case InputRead::kr: {
            return "kr";
        }
        case InputRead::ar: {
            return "ar";
        }
        case InputRead::unit: {
            return "unit";
        }
    }
    return "?";
}

std::string
format_float (float value) {
    std::array<char, 32> buf{};
    const auto           res = std::to_chars (buf.data(), buf.data() + buf.size(), value);
    return std::string (buf.data(), res.ptr);
}

std::string
format_count_range (unsigned min_count, unsigned max_count) {
    if (min_count == max_count) {
        return std::to_string (min_count);
    }
    return std::to_string (min_count) + "-" + std::to_string (max_count);
}

/// canonical text of one unit: a block with one property per line, so that a dump of the
/// catalog stays readable and a change shows up as a small diff.
///
/// exception safety: everything that can throw (only std::bad_alloc from the string) happens
/// while this function fills its own local string. it touches no other state, so a failure
/// leaves nothing half done; the caller commits the result with a single append.
std::string
format_unit (const UnitSpec& unit) {
    std::string text = "unit " + std::string (unit.name) + " {\n";

    text += "    rates: ";
    bool first = true;
    for (const auto rate : { Rate::ir, Rate::kr, Rate::ar }) {
        if (allows_rate (unit, rate)) {
            text += first ? "" : ",";
            text += name_of (rate);
            first = false;
        }
    }
    text += "\n";

    for (const auto& input : unit.inputs) {
        text += "    input: " + std::string (input.name) +
                " read=" + std::string (read_name (input.read));
        text += input.required ? " required" : " default=" + format_float (input.default_value);
        text += "\n";
    }
    if (unit.variadic) {
        text += "    variadic: " + std::string (unit.variadic->name) +
                " read=" + std::string (read_name (unit.variadic->read)) + " count=" +
                format_count_range (unit.variadic->min_count, unit.variadic->max_count) + "\n";
    }
    text += "    outputs: " + format_count_range (unit.min_outputs, unit.max_outputs) + "\n";
    text += unit.done ? "    done: true\n" : "    done: false\n";
    text += "    description: " + std::string (unit.description) + "\n";
    text += "}\n";
    return text;
}

}  // namespace

std::span<const UnitSpec>
catalog () noexcept {
    return kUnits;
}

const UnitSpec*
find_unit (std::string_view name) noexcept {
    for (const auto& u : kUnits) {
        if (u.name == name) {
            return &u;
        }
    }
    return nullptr;
}

bool
allows_rate (const UnitSpec& unit, Rate rate) noexcept {
    const auto raw = static_cast<unsigned> (rate);
    return raw <= static_cast<unsigned> (Rate::ar) && (unit.rates & (1U << raw)) != 0;
}

std::size_t
min_inputs (const UnitSpec& unit) noexcept {
    return unit.inputs.size() + (unit.variadic ? unit.variadic->min_count : 0U);
}

std::size_t
max_inputs (const UnitSpec& unit) noexcept {
    return unit.inputs.size() + (unit.variadic ? unit.variadic->max_count : 0U);
}

bool
has_variable_outputs (const UnitSpec& unit) noexcept {
    return unit.min_outputs != unit.max_outputs;
}

Rate
effective_read (InputRead read, Rate unit_rate) noexcept {
    switch (read) {
        case InputRead::ir:
            return Rate::ir;
        case InputRead::kr:
            return Rate::kr;
        case InputRead::ar:
            return Rate::ar;
        case InputRead::unit:
            break;
    }
    return unit_rate;
}

std::string
catalog_text () {
    std::string out;
    for (const auto& unit : kUnits) {
        // building the block may throw, appending it (strong guarantee) is the commit
        const std::string block = format_unit (unit);
        out += block;
    }
    return out;
}

/// FNV-1a, 64 bit: http://www.isthe.com/chongo/tech/comp/fnv/ (the constants are the
/// published offset basis and prime of that algorithm)
std::uint64_t
catalog_hash () {
    constexpr std::uint64_t kFnvOffsetBasis = 0xcbf29ce484222325ULL;
    constexpr std::uint64_t kFnvPrime       = 0x100000001b3ULL;

    std::uint64_t hash = kFnvOffsetBasis;
    for (const char c : catalog_text()) {
        hash ^= static_cast<std::uint8_t> (c);
        hash *= kFnvPrime;
    }
    return hash;
}

}  // namespace bitvm::proto
