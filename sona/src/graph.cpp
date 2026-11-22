#include "sona/graph.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include "bitvm/proto/catalog.hpp"

namespace sona
{
using namespace bitvm::proto;
GraphBuilder::GraphBuilder (std::string name) {
    graph_.name = std::move (name);
}
GraphBuilder::Result<GraphBuilder::Wire>
GraphBuilder::constant (float value) {
    if (!std::isfinite (value)) {
        return std::unexpected (Error{ "non-finite constant" });
    }
    auto i = std::ranges::find (graph_.consts, std::bit_cast<std::uint32_t> (value), [] (float f) {
        return std::bit_cast<std::uint32_t> (f);
    });
    auto index = i - graph_.consts.begin();
    if (i == graph_.consts.end()) {
        if (graph_.consts.size() == kMaxGraphConsts) {
            return std::unexpected (Error{ "too many constants" });
        }
        graph_.consts.push_back (value);
    }
    return Wire (this, { InputSource::constant, static_cast<std::uint16_t> (index), 0 });
}
GraphBuilder::Result<GraphBuilder::Wire>
GraphBuilder::parameter (std::string name, float value) {
    if (graph_.params.size() == kMaxGraphParams || !is_valid_name (name) ||
        !std::isfinite (value) ||
        std::ranges::find (graph_.params, name, &GraphParam::name) != graph_.params.end()) {
        return std::unexpected (Error{ "invalid or duplicate parameter" });
    }
    auto index = static_cast<std::uint16_t> (graph_.params.size());
    graph_.params.push_back ({ std::move (name), value });
    return Wire (this, { InputSource::param, index, 0 });
}
GraphBuilder::Result<std::vector<GraphBuilder::Wire>>
GraphBuilder::unit (
    std::string                 type,
    Rate                        rate,
    std::vector<Wire>           inputs,
    std::optional<std::uint8_t> outputs
) {
    auto spec = find_unit (type);
    if (!spec || static_cast<unsigned> (rate) > static_cast<unsigned> (Rate::ar) ||
        !allows_rate (*spec, rate)) {
        return std::unexpected (Error{ "unknown unit or unsupported rate" });
    }
    auto count = outputs.value_or (spec->min_outputs);
    if (count < spec->min_outputs || count > spec->max_outputs ||
        inputs.size() > max_inputs (*spec) || graph_.units.size() == kMaxGraphUnits ||
        (spec->variadic && inputs.size() < min_inputs (*spec))) {
        return std::unexpected (Error{ "unit arity or graph limit" });
    }
    GraphUnit u;
    u.rate  = rate;
    u.n_out = count;
    for (auto wire : inputs) {
        if (wire.owner_ != this) {
            return std::unexpected (Error{ "wire belongs to another graph" });
        }
        if (rate == Rate::ir && wire.input_.src == InputSource::unit &&
            graph_.units[wire.input_.index].rate != Rate::ir) {
            return std::unexpected (Error{ "invalid init-rate input" });
        }
        u.inputs.push_back (wire.input_);
    }
    for (auto i = u.inputs.size(); i < spec->inputs.size(); ++i) {
        if (spec->inputs[i].required) {
            return std::unexpected (Error{ "missing required input" });
        }
        auto w = constant (spec->inputs[i].default_value);
        if (!w) {
            return std::unexpected (w.error());
        }
        u.inputs.push_back (w->input_);
    }
    auto it = std::ranges::find (graph_.types, type);
    u.type  = static_cast<std::uint16_t> (it - graph_.types.begin());
    if (it == graph_.types.end()) {
        graph_.types.push_back (std::move (type));
    }
    auto index = static_cast<std::uint16_t> (graph_.units.size());
    graph_.units.push_back (std::move (u));
    std::vector<Wire> wires;
    for (std::uint8_t i = 0; i < count; ++i) {
        wires.push_back (Wire (this, { InputSource::unit, index, i }));
    }
    return wires;
}
GraphBuilder::Result<GraphDef>
GraphBuilder::finish () const {
    if (!is_valid_name (graph_.name)) {
        return std::unexpected (Error{ "invalid graph name" });
    }
    if (auto ok = validate (graph_); !ok) {
        return std::unexpected (ok.error());
    }
    return canonicalize (graph_);
}
}  // namespace sona
