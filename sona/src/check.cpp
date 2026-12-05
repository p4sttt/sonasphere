#include "check.hpp"
#include <algorithm>
#include <optional>
#include <set>

namespace sona::lang
{
namespace
{
using Types = uint32_t;
constexpr Types
bit (Type t) {
    return Types{ 1 } << static_cast<unsigned> (t);
}
constexpr Types kAll    = (bit (Type::gate_cell) << 1) - 1;
constexpr Types kScalar = (bit (Type::radians) << 1) - 1;
constexpr Types kTime   = bit (Type::seconds) | bit (Type::bars);
constexpr Types kSound  = bit (Type::sample) | bit (Type::voice);
constexpr Types kMusic  = kSound | bit (Type::clip) | bit (Type::pattern) | bit (Type::sequence);
constexpr Types kAudio  = bit (Type::signal) | bit (Type::number);
struct Variable {
    Types               allowed;
    std::optional<Span> previous;
    V                   known;
};
using Var = std::shared_ptr<Variable>;
Var
var (Types allowed = kAll, V known = {}) {
    return std::make_shared<Variable> (Variable{ allowed, {}, known });
}
std::string
describe (Types mask) {
    if (mask == kAll)
        return "Value";
    if (mask == kSound)
        return "Sound";
    std::string text;
    for (unsigned i = 0; bit (static_cast<Type> (i)) <= bit (Type::gate_cell); ++i) {
        if (mask & (Types{ 1 } << i)) {
            if (!text.empty())
                text += " or ";
            text += type_name (static_cast<Type> (i));
        }
    }
    return text;
}
void
require (Var x, Types accepted, const Span& where) {
    auto next = x->allowed & accepted;
    if (!next) {
        std::string help;
        if (x->previous) {
            auto& s     = *x->previous;
            auto  begin = s.source->text.rfind ('\n', s.begin ? s.begin - 1 : 0);
            help =
                "previous constraint at " + s.source->path.string() + ":" +
                std::to_string (
                    1 + std::count (s.source->text.begin(), s.source->text.begin() + s.begin, '\n')
                ) +
                ":" + std::to_string (s.begin - (begin == std::string::npos ? 0 : begin + 1) + 1);
        }
        error (where, "expected " + describe (accepted) + ", found " + describe (x->allowed), help);
    }
    if (next != x->allowed || !x->previous)
        x->previous = where;
    x->allowed = next;
}
Types
annotation (const Node& n) {
    if (n.text == "Sound")
        return kSound;
    Types result = 0;
    for (unsigned i = 0; i <= static_cast<unsigned> (Type::gate_cell); ++i)
        if (type_name (static_cast<Type> (i)) == n.text)
            result |= Types{ 1 } << i;
    if (!result)
        error (n.span, "unknown type '" + n.text + "'");
    return result;
}
class Checker {
    const ResolveName& resolve_;
    const Node&        function_;
    const CheckSample& sample_;
    using Locals = std::map<std::string, Var>;
    Var
    expr (const Node& n, Locals& env) {
        auto children = [&] {
            for (auto& ch : n.children)
                expr (ch, env);
        };
        switch (n.form) {
            case Form::name: {
                if (auto it = env.find (n.text); it != env.end())
                    return it->second;
                if (auto sep = n.text.find ("::"); sep != n.text.npos) {
                    auto local = env.find (n.text.substr (0, sep));
                    if (local != env.end()) {
                        require (local->second, bit (Type::kit), n.span);
                        return var();
                    }
                }
                auto v = resolve_ (n);
                if (v->declaration && v->declaration == &function_)
                    error (n.span, "recursive reference to '" + n.text + "'");
                return var (bit (v->type), v);
            }
            case Form::number: {
                auto p = n.text.find ('_');
                if (p == n.text.npos)
                    return var (bit (Type::number));
                auto unit = n.text.substr (p + 1);
                if (unit == "rad")
                    return var (bit (Type::radians));
                if (unit == "Hz")
                    return var (bit (Type::hz));
                if (unit == "ms" || unit == "s")
                    return var (bit (Type::seconds));
                if (unit == "bars" || unit == "bar")
                    return var (bit (Type::bars));
                if (unit == "bpm" || unit == "cps")
                    return var (bit (unit == "bpm" ? Type::bpm : Type::cps));
                error (n.span, "unknown unit '" + unit + "'");
            }
            case Form::string:
                return var (bit (Type::string), value (Type::string, n.span, n.text));
            case Form::rest:
                return var (bit (Type::rest));
            case Form::unary: {
                auto x = expr (n.children.front(), env);
                require (x, kScalar, n.span);
                return x;
            }
            case Form::binary: {
                auto a = expr (n.children[0], env), b = expr (n.children[1], env);
                auto numeric = kScalar | bit (Type::signal);
                require (a, numeric, n.children[0].span);
                require (b, numeric, n.children[1].span);
                if (a->allowed == bit (Type::signal) || b->allowed == bit (Type::signal)) {
                    return var (bit (Type::signal));
                }
                if (n.text == "+" || n.text == "-") {
                    auto common = a->allowed & b->allowed;
                    if ((a->allowed & kAudio) && (b->allowed & kAudio))
                        common |= kAudio;
                    require (a, common, n.children[0].span);
                    require (b, common, n.children[1].span);
                    return var (common);
                }
                if (b->allowed == bit (Type::number))
                    return a;
                if (n.text == "*" && a->allowed == bit (Type::number))
                    return b;
                return var (numeric);
            }
            case Form::list:
            case Form::subdivision: {
                for (auto& ch : n.children) {
                    auto cell = expr (ch, env);
                    // instruments with default arguments may be used directly in a cell.
                    require (
                        cell,
                        kSound | bit (Type::rest) | bit (Type::subdivision) | bit (Type::function) |
                            (n.form == Form::list ? bit (Type::pattern) : 0),
                        ch.span
                    );
                }
                return var (bit (n.form == Form::list ? Type::pattern : Type::subdivision));
            }
            case Form::array:
                children();
                return var (bit (Type::array));
            case Form::tuple:
                children();
                return var (bit (Type::tuple));
            case Form::keypoints:
                children();
                return var (bit (Type::curve));
            case Form::index: {
                auto a = expr (n.children[0], env);
                require (a, bit (Type::array), n.children[0].span);
                require (expr (n.children[1], env), bit (Type::number), n.children[1].span);
                return var();
            }
            case Form::with: {
                auto ref = n;
                ref.form = Form::name;
                auto kit = expr (ref, env);
                require (kit, bit (Type::kit), n.span);
                if (!kit->known)
                    return var();
                auto local = env;
                for (auto& [name, v] : kit->known->fields)
                    local[name] = var (bit (v->type), v);
                return body (n.children.front(), local);
            }
            case Form::call:
            case Form::construct:
                return apply (n, env);
            default:
                return var();
        }
    }
    Var
    apply (const Node& n, Locals& env) {
        auto base  = expr (n.children[0], env);
        auto known = base->known;
        auto name  = known ? known->name : "";
        auto decl  = known ? known->declaration : nullptr;
        auto local = env;
        for (size_t i = 1; i < n.children.size(); ++i) {
            auto& a             = n.children[i];
            bool  field         = a.form == Form::field;
            auto& x             = field ? a.children[0] : a;
            auto  key           = field ? a.text : "";
            bool  clip_sections = n.form == Form::construct && (key == "par" || key == "seq") &&
                                  ((base->allowed & bit (Type::clip)) ||
                                   (known && known->type == Type::builtin && name == "clip"));
            if (x.form == Form::list && (key == "effects" || clip_sections)) {
                for (auto& item : x.children)
                    require (
                        expr (item, local),
                        key == "effects" ? bit (Type::effect) : kMusic | bit (Type::function),
                        item.span
                    );
                continue;
            }
            auto arg = expr (x, local);
            if (name == "kit") {
                local[key] = arg;
                continue;
            }
            if (key == "length" || key == "stretch" || key == "dur")
                require (arg, kTime, x.span);
            if (name == "_path_join")
                require (arg, bit (Type::string), x.span);
            if (name == "_sine" || name == "_saw" || name == "_triangle" || name == "_pulse" ||
                name == "_lowpass" || name == "_grains" || name == "_table_osc") {
                if (auto params = native_parameters (name);
                    params && (field || i <= params->size())) {
                    auto  parameter = field ? key : (*params)[i - 1];
                    Types types     = 0;
                    if (parameter == "freq" || parameter == "cutoff" || parameter == "density")
                        types = bit (Type::hz);
                    else if (parameter == "phase")
                        types = bit (Type::radians);
                    else if (parameter == "width" || parameter == "resonance" ||
                             parameter == "speed")
                        types = bit (Type::number);
                    else if (parameter == "position")
                        types = bit (Type::number) | (name == "_grains" ? bit (Type::seconds) : 0);
                    if (types)
                        require (arg, types | bit (Type::signal) | bit (Type::curve), x.span);
                    else if (parameter == "input")
                        require (arg, bit (Type::signal), x.span);
                    else if (parameter == "sample")
                        require (arg, bit (Type::sample), x.span);
                    else if (parameter == "table")
                        require (arg, bit (Type::wavetable), x.span);
                    else if (parameter == "size")
                        require (arg, bit (Type::seconds), x.span);
                }
            }
            if (name == "_voice") {
                if (key == "signal" || key == "gain" || (key.empty() && (i == 1 || i == 3)))
                    require (arg, kAudio | bit (Type::curve), x.span);
                else if (key == "envelope" || (key.empty() && i == 2))
                    require (arg, bit (Type::envelope), x.span);
                else if (key.empty() && i == 4)
                    require (arg, kTime, x.span);
            }
            if (name == "_adsr") {
                if (key == "sustain" || (key.empty() && i == 3))
                    require (arg, bit (Type::number), x.span);
                else if (key.ends_with ("_shape") || (key.empty() && i >= 5))
                    require (arg, bit (Type::shape), x.span);
                else
                    require (arg, bit (Type::seconds), x.span);
            }
            if (name == "sine")
                require (arg, bit (Type::hz), x.span);
            if (name == "perc")
                require (arg, bit (Type::seconds), x.span);
            if (name == "midi")
                require (arg, bit (Type::number), x.span);
            if (name == "sample" && (key.empty() || key == "path")) {
                require (arg, bit (Type::string), x.span);
                sample_ (arg->known, x.span, n.span);
            }
            if (name == "delayed")
                require (
                    arg,
                    key == "delay" || (key.empty() && i == 2) ? bit (Type::seconds) :
                                                                bit (Type::signal),
                    x.span
                );
            if (decl) {
                auto index = i - 1 + (decl->form == Form::effect);
                for (size_t j = 0; j + 1 < decl->children.size(); ++j) {
                    auto& p = decl->children[j];
                    if (field ? p.text != key : j != index)
                        continue;
                    if (j == 0 && decl->form == Form::process)
                        require (arg, bit (Type::signal), x.span);
                    for (auto& part : p.children)
                        if (part.form == Form::name)
                            require (arg, annotation (part), x.span);
                }
            }
        }
        if (decl)
            return var (
                decl->form == Form::function ? kAll :
                                               bit (
                                                   decl->form == Form::effect ? Type::effect :
                                                   decl->form == Form::inst   ? Type::voice :
                                                                                Type::signal
                                               )
            );
        if (name == "_voice")
            return var (bit (Type::voice));
        if (name == "_adsr")
            return var (bit (Type::envelope));
        if (name == "_wavetable")
            return var (bit (Type::wavetable));
        if (name == "sine" || name == "perc" || name == "delayed" || name == "_sine" ||
            name == "_saw" || name == "_triangle" || name == "_pulse" || name == "_lowpass" ||
            name == "_grains" || name == "_table_osc")
            return var (bit (Type::signal));
        if (name == "_path_join")
            return var (bit (Type::string));
        if (name == "midi")
            return var (bit (Type::hz));
        if (name == "clip")
            return var (bit (Type::clip));
        if (name == "sample")
            return var (bit (Type::sample));
        if (name == "seq" && known->type == Type::builtin)
            return var (bit (Type::sequence));
        if (name == "kit")
            return var (bit (Type::kit));
        if (known && (known->type == Type::shape || (name == "bezier" || name == "exponential")))
            return var (bit (Type::shape));
        if (n.form == Form::construct) {
            require (
                base,
                kMusic | bit (Type::effect) | bit (Type::function) | bit (Type::envelope),
                n.children[0].span
            );
            return base;
        }
        require (base, bit (Type::function) | bit (Type::builtin), n.children[0].span);
        return var();
    }
    Var
    body (const Node& b, Locals& env) {
        for (auto& n : b.children) {
            if (n.form == Form::ret)
                return expr (n.children[0], env);
            if (n.form == Form::assignment) {
                auto v      = expr (n.children[0], env);
                env[n.text] = v;
            } else if (n.form == Form::import) {
                auto module = resolve_ (n);
                env[n.text] = var (bit (module->type), module);
            } else if (n.form == Form::play)
                error (n.span, "play is only allowed at top level");
            else
                env[n.text] = var();
        }
        error (b.span, "missing ret in value block");
    }

public:
    Checker (const Node& f, const ResolveName& r, const CheckSample& sample) :
        resolve_ (r), function_ (f), sample_ (sample) {}
    void
    run () {
        Locals env;
        for (size_t i = 0; i + 1 < function_.children.size(); ++i) {
            auto& p = function_.children[i];
            auto  x = var();
            if (i == 0 && (function_.form == Form::effect || function_.form == Form::process))
                require (x, bit (Type::signal), p.span);
            for (auto& ch : p.children) {
                if (ch.form == Form::field)
                    require (x, expr (ch.children[0], env)->allowed, ch.span);
                else
                    require (x, annotation (ch), ch.span);
            }
            env[p.text] = x;
        }
        auto result = body (function_.children.back(), env);
        if (function_.form == Form::inst)
            require (result, bit (Type::voice), function_.children.back().span);
        else if (function_.form == Form::source || function_.form == Form::process)
            require (result, bit (Type::signal), function_.children.back().span);
        else if (function_.form == Form::effect)
            require (result, kAudio | bit (Type::curve), function_.children.back().span);
    }
};
}  // namespace
void
check_function (const Node& n, const ResolveName& resolve, const CheckSample& sample) {
    Checker (n, resolve, sample).run();
}
}  // namespace sona::lang
