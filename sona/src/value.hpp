#pragma once
#include <limits>
#include <map>
#include "sona/language.hpp"

namespace sona::lang
{
using Real               = long double;
constexpr Real kInfinity = std::numeric_limits<Real>::infinity();
enum class Type {
    number,
    seconds,
    bars,
    hz,
    bpm,
    cps,
    radians,
    meter,
    grid,
    string,
    rest,
    array,
    tuple,
    pattern,
    subdivision,
    sequence,
    clip,
    sample,
    voice,
    effect,
    kit,
    function,
    builtin,
    signal,
    shape,
    curve,
    envelope,
    wavetable,
    gate_cell
};
struct Scope;
struct Value;
using V      = std::shared_ptr<const Value>;
using Fields = std::map<std::string, V>;
struct Value {
    Type           type;
    Span           span;
    std::string    name;
    Real           number = 0;
    std::vector<V> items;
    Fields         fields;
    const Node*    declaration = nullptr;
    Scope*         scope       = nullptr;
    V              constructor{};
    Fields         arguments{};
    Type           dimension = Type::number;
    std::string    binding{};
    Fields         overrides{};
};
V value (
    Type           t,
    const Span&    span,
    std::string    name   = {},
    Real           n      = 0,
    std::vector<V> items  = {},
    Fields         fields = {}
);
[[noreturn]] void error (const Span&, std::string, std::string help = {});
std::string       type_name (Type);
bool              sound (Type);
bool              playable (Type);
struct Transport {
    Real tempo     = 120;
    bool cps       = false;
    Real numerator = 4, denominator = 4;
    Real
    bar () const {
        return cps ? 1 / tempo : 60 / tempo * numerator * 4 / denominator;
    }
};
std::shared_ptr<const Composition>
arrange (V root, Transport clock, std::vector<Diagnostic>& warnings);
}  // namespace sona::lang
