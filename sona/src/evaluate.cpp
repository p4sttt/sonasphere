#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <set>
#ifdef __APPLE__
    #include <mach-o/dyld.h>
#endif
#include "check.hpp"
#include "sona_paths.hpp"
#include "sound_graph.hpp"

namespace sona::lang
{
namespace fs = std::filesystem;
fs::path
executable_directory () {
    std::error_code ec;
    fs::path        executable;
#ifdef __APPLE__
    uint32_t size = 0;
    _NSGetExecutablePath (nullptr, &size);
    std::vector<char> buffer (size);
    if (_NSGetExecutablePath (buffer.data(), &size) == 0)
        executable = fs::weakly_canonical (buffer.data(), ec);
#else
    executable = fs::read_symlink ("/proc/self/exe", ec);
#endif
    return ec ? fs::path{} : executable.parent_path();
}
fs::path
library_directory () {
    if (auto p = std::getenv ("SONA_STDLIB"))
        return p;
    auto directory = executable_directory();
    if (directory == SONA_BUILD_BIN)
        return SONA_BUILD_LIBRARY;
    return directory.empty() ? fs::path (SONA_INSTALLED_LIBRARY) : directory / SONA_DATA_LIBRARY;
}
fs::path
source_path (const fs::path& path) {
    std::error_code ec;
    auto            key = fs::weakly_canonical (fs::absolute (path), ec);
    return ec ? fs::absolute (path).lexically_normal() : key;
}
fs::path
module_path (const Node& import, const SourceBuffers& buffers) {
    const auto& module = import.children.front();
    bool        quoted = module.form == Form::string;
    auto        name   = quoted ? module.text : module.text + ".sona";
    auto        local  = source_path (import.span.source->path.parent_path() / name);
    if (quoted || buffers.contains (local) || fs::exists (local))
        return local;
    return source_path (library_directory() / name);
}
std::optional<Program>
module_program (const fs::path& path, const SourceBuffers& buffers) {
    if (auto it = buffers.find (path); it != buffers.end())
        return parse ({ path, it->second });
    std::error_code ec;
    if (!fs::is_regular_file (path, ec))
        return {};
    std::ifstream input (path, std::ios::binary);
    if (!input)
        return {};
    return parse ({ path, { std::istreambuf_iterator<char> (input), {} } });
}
namespace
{
constexpr std::pair<std::string_view, Type> kNative[] = {
    { "sine", Type::builtin },       { "perc", Type::builtin },
    { "delayed", Type::builtin },    { "midi", Type::builtin },
    { "seq", Type::builtin },        { "kit", Type::builtin },
    { "sample", Type::builtin },     { "clip", Type::builtin },
    { "bezier", Type::builtin },     { "_path_join", Type::builtin },
    { "cells", Type::grid },         { "points", Type::grid },
    { "_step", Type::shape },        { "_linear", Type::shape },
    { "_fadein", Type::shape },      { "_fadeout", Type::shape },
    { "cell", Type::gate_cell },     { "_perc", Type::builtin },
    { "_sine", Type::builtin },      { "_saw", Type::builtin },
    { "_triangle", Type::builtin },  { "_pulse", Type::builtin },
    { "_lowpass", Type::builtin },   { "_voice", Type::builtin },
    { "_grains", Type::builtin },    { "_wavetable", Type::builtin },
    { "_table_osc", Type::builtin }, { "_adsr", Type::builtin },
    { "exponential", Type::builtin }
};
}
std::span<const std::string_view>
native_names () {
    static constexpr auto names = [] {
        std::array<std::string_view, std::size (kNative)> result;
        for (size_t i = 0; i < result.size(); ++i)
            result[i] = kNative[i].first;
        return result;
    }();
    return names;
}

const std::vector<std::string>*
native_parameters (std::string_view name) {
    static const std::map<std::string, std::vector<std::string>, std::less<>> sigs = {
        { "sine", { "freq" } },
        { "_sine", { "freq", "phase" } },
        { "_saw", { "freq" } },
        { "_triangle", { "freq" } },
        { "_pulse", { "freq", "width" } },
        { "_lowpass", { "input", "cutoff", "resonance" } },
        { "_grains", { "sample", "position", "size", "density", "speed" } },
        { "_wavetable", { "path", "frame_size" } },
        { "_table_osc", { "table", "freq", "position" } },
        { "_voice", { "signal", "envelope", "gain", "length" } },
        { "_adsr",
          { "attack",
            "decay",
            "sustain",
            "release",
            "attack_shape",
            "decay_shape",
            "release_shape" } },
        { "exponential", { "curve" } },
        { "midi", { "note" } },
        { "perc", { "attack", "release" } },
        { "delayed", { "input", "delay" } },
        { "sample", { "path" } },
        { "_path_join", { "base", "path" } },
        { "clip", { "par", "seq", "dur", "tempo", "meter" } },
        { "fadein", { "power" } },
        { "fadeout", { "power" } },
        { "bezier", { "out", "in" } }
    };
    auto it = sigs.find (name);
    return it == sigs.end() ? nullptr : &it->second;
}

V
value (Type t, const Span& span, std::string name, Real n, std::vector<V> items, Fields fields) {
    return std::make_shared<Value> (
        Value{ t, span, std::move (name), n, std::move (items), std::move (fields) }
    );
}
[[noreturn]] void
error (const Span& s, std::string m, std::string h) {
    throw Diagnostic{ s, std::move (m), std::move (h) };
}
std::string
type_name (Type t) {
    constexpr const char* names[] = {
        "Number",     "Duration",  "Bars",        "Frequency", "BPM",         "CPS",
        "Angle",      "Meter",     "Grid",        "String",    "Rest",        "Array",
        "Tuple",      "Pattern",   "Subdivision", "Pattern",   "Clip",        "Sample",
        "Voice",      "Effect",    "Kit",         "Function",  "Constructor", "Signal",
        "Transition", "Keypoints", "Envelope",    "Wavetable", "Cell"
    };
    return names[static_cast<int> (t)];
}
bool
sound (Type t) {
    return t == Type::voice || t == Type::sample;
}
bool
playable (Type t) {
    return sound (t) || t == Type::clip || t == Type::pattern || t == Type::sequence;
}
struct Scope {
    Scope*                             parent;
    Fields                             values;
    std::map<std::string, const Node*> defs;
    std::set<std::string>              failed;
};
namespace
{
struct Invalid {};
void
expect (V v, Type t, const Span& s) {
    if (v->type != t)
        error (s, "expected " + type_name (t) + ", found " + type_name (v->type));
}
void
positive (V v) {
    if (v->number <= 0)
        error (v->span, "expected a positive " + type_name (v->type));
}
bool
duration (Type t) {
    return t == Type::seconds || t == Type::bars;
}
Type
scalar (V v) {
    if (v->type == Type::curve)
        return v->items.front()->items[1]->type;
    return v->type == Type::signal ? v->dimension : v->type;
}
constexpr std::pair<std::string_view, Type> kUnits[] = {
    { "", Type::number },   { "Hz", Type::hz },    { "ms", Type::seconds },
    { "s", Type::seconds }, { "bar", Type::bars }, { "bars", Type::bars },
    { "bpm", Type::bpm },   { "cps", Type::cps },  { "rad", Type::radians }
};
V
literal (const Node& n) {
    char*            end    = nullptr;
    auto             x      = std::strtold (n.text.c_str(), &end);
    std::string_view suffix = end;
    if (!std::isfinite (x))
        error (n.span, "number outside supported range");
    if (!suffix.empty()) {
        suffix.remove_prefix (1);
        if (suffix.empty())
            error (n.span, "expected a unit after '_'");
    }
    for (auto [unit, t] : kUnits)
        if (suffix == unit)
            return value (t, n.span, {}, unit == "ms" ? x / 1000 : x);
    error (n.span, "unknown unit '" + std::string (suffix) + "'");
}
V
pitch (const Span& s, Real n) {
    if (n != std::floor (n) || n < 0 || n > 127)
        error (s, "MIDI note must be an integer from 0 to 127");
    return value (Type::hz, s, {}, 440 * std::exp2 ((n - 69) / 12));
}
std::optional<V>
note (const Node& n) {
    auto& s = n.text;
    if (s.size() < 2 || s[0] < 'A' || s[0] > 'G')
        return {};
    size_t i          = 1;
    int    accidental = 0;
    if (s[i] == '#' || s[i] == 'b')
        accidental = s[i++] == '#' ? 1 : -1;
    bool negative = i < s.size() && s[i] == '-';
    if (negative)
        ++i;
    if (i == s.size())
        return {};
    int oct = 0;
    for (; i < s.size(); ++i) {
        if (s[i] < '0' || s[i] > '9')
            return {};
        oct = std::min (100, oct * 10 + s[i] - '0');
    }
    constexpr int keys[] = { 9, 11, 0, 2, 4, 5, 7 };
    return pitch (n.span, ((negative ? -oct : oct) + 1) * 12 + keys[s[0] - 'A'] + accidental);
}
class Evaluator {
    const SourceBuffers&     buffers_;
    std::deque<Scope>        scopes_;
    std::deque<Program>      modules_;
    std::map<fs::path, V>    imports_;
    std::vector<fs::path>    importing_;
    std::vector<const Node*> resolving_, calling_;
    Evaluation               result_;
    Scope*                   base_ = nullptr;
    Scope&
    scope (Scope* parent) {
        return scopes_.emplace_back (Scope{ parent, {}, {}, {} });
    }
    V
    load (const fs::path& file, const Span& where, Scope* parent) {
        std::error_code ec;
        auto            path = fs::weakly_canonical (file, ec);
        if (ec)
            error (where, "cannot resolve module '" + file.string() + "'");
        if (imports_.contains (path))
            return imports_.at (path);
        if (std::ranges::find (importing_, path) != importing_.end()) {
            std::string chain;
            for (auto& p : importing_)
                chain += p.string() + " -> ";
            error (where, "cyclic import: " + chain + path.string());
        }
        auto program = module_program (path, buffers_);
        if (!program)
            error (where, "cannot open module '" + path.string() + "'");
        importing_.push_back (path);
        struct Pop {
            std::vector<fs::path>& v;
            ~Pop () {
                v.pop_back();
            }
        } pop{ importing_ };
        auto& mod = modules_.emplace_back (std::move (*program));
        if (!mod.errors.empty()) {
            result_.errors.insert (result_.errors.end(), mod.errors.begin(), mod.errors.end());
            throw Invalid{};
        }
        auto& env = scope (parent);
        collect (mod.statements, env);
        auto errors = result_.errors.size();
        check (env);
        if (errors != result_.errors.size() || !env.failed.empty())
            throw Invalid{};
        auto v         = value (Type::kit, where, {}, 0, {}, env.values);
        imports_[path] = v;
        return v;
    }
    V
    module (const Node& n) {
        auto file = module_path (n, buffers_);
        result_.resources.push_back ({ n.children.front().span, file, true });
        auto v = load (file, n.span, base_);
        for (size_t i = 1; i < n.children.size(); ++i)
            v = member (v, n.children[i].text, n.children[i].span);
        return v;
    }
    V
    member (V v, const std::string& name, const Span& s) {
        if (v->type != Type::kit || !v->fields.contains (name))
            error (s, "no member named '" + name + "'");
        return v->fields.at (name);
    }
    void
    collect (const std::vector<Node>& stmts, Scope& env) {
        for (auto& n : stmts) {
            if (n.form == Form::play)
                continue;
            if (n.form == Form::ret) {
                result_.errors.push_back ({ n.span, "ret outside a value block", {} });
                continue;
            }
            auto name = n.text;
            if (!env.defs.emplace (name, &n).second)
                result_.errors.push_back ({ n.span, "duplicate definition of '" + name + "'", {} });
        }
    }
    void
    check (Scope& env) {
        for (auto& [name, n] : env.defs) {
            try {
                resolve (env, name, n->span);
            } catch (const Diagnostic& d) {
                result_.errors.push_back (d);
            } catch (Invalid&) {}
        }
        for (auto& [name, n] : env.defs) {
            if (n->form != Form::function && n->form != Form::effect && n->form != Form::inst &&
                n->form != Form::source && n->form != Form::process)
                continue;
            try {
                check_function (
                    *n,
                    [&] (const Node& ref) {
                        return ref.form == Form::import ? module (ref) : lookup (env, ref);
                    },
                    [&] (V path, const Span& arg, const Span& owner) {
                        if (path)
                            sample (path, arg, owner);
                        else
                            result_.resources.push_back ({ arg, {}, false });
                    }
                );
            } catch (const Diagnostic& d) {
                result_.errors.push_back (d);
                env.failed.insert (name);
            } catch (Invalid&) {
                env.failed.insert (name);
            }
        }
    }
    V
    resolve (Scope& env, const std::string& name, const Span& s) {
        if (env.failed.contains (name))
            throw Invalid{};
        if (auto it = env.values.find (name); it != env.values.end())
            return it->second;
        auto it = env.defs.find (name);
        if (it == env.defs.end()) {
            if (env.parent)
                return resolve (*env.parent, name, s);
            error (s, "unknown name '" + name + "'");
        }
        auto* n = it->second;
        if (std::ranges::find (resolving_, n) != resolving_.end()) {
            std::string chain;
            for (auto* p : resolving_)
                chain += p->text + " -> ";
            error (s, "cyclic definition: " + chain + name);
        }
        resolving_.push_back (n);
        struct Pop {
            std::vector<const Node*>& v;
            ~Pop () {
                v.pop_back();
            }
        } pop{ resolving_ };
        try {
            auto v           = definition (*n, env);
            env.values[name] = v;
            return v;
        } catch (...) {
            env.failed.insert (name);
            throw;
        }
    }
    V
    lookup (Scope& env, const Node& n) {
        if (auto v = note (n))
            return *v;
        auto& p   = n.text;
        auto  sep = p.find ("::");
        auto  v   = resolve (env, p.substr (0, sep), n.span);
        while (sep != p.npos) {
            auto start = sep + 2;
            sep        = p.find ("::", start);
            v          = member (v, p.substr (start, sep - start), n.span);
        }
        return v;
    }
    V
    meter (const Node& n, Scope& env) {
        if (n.form == Form::binary && n.text == "/") {
            std::vector<V> v;
            for (auto& ch : n.children) {
                auto x = eval (ch, env);
                expect (x, Type::number, ch.span);
                positive (x);
                if (x->number != std::floor (x->number) || x->number > INT32_MAX)
                    error (ch.span, "expected a positive meter integer");
                v.push_back (x);
            }
            auto d = static_cast<unsigned> (v[1]->number);
            if (d & (d - 1))
                error (n.span, "meter denominator must be a power of two");
            return value (Type::meter, n.span, {}, 0, v);
        }
        auto v = eval (n, env);
        expect (v, Type::meter, n.span);
        return v;
    }
    V
    setting (const std::string& name, const Node& n, Scope& env) {
        if (name == "meter")
            return meter (n, env);
        auto v = eval (n, env);
        if (name == "tempo") {
            if (v->type != Type::bpm && v->type != Type::cps)
                error (n.span, "expected BPM or CPS for tempo");
            positive (v);
        }
        if (name == "grid")
            expect (v, Type::grid, n.span);
        return v;
    }
    V
    definition (const Node& n, Scope& env) {
        if (n.form == Form::assignment) {
            auto v = setting (n.text, n.children[0], env);
            if (v->type == Type::pattern || v->type == Type::sequence) {
                auto named     = std::make_shared<Value> (*v);
                named->binding = n.text;
                return named;
            }
            return v;
        }
        if (n.form == Form::import)
            return module (n);
        if (n.form == Form::context) {
            auto kit = lookup (env, n.children[0]);
            expect (kit, Type::kit, n.span);
            auto& opened  = scope (&env);
            opened.values = kit->fields;
            auto& block   = scope (&opened);
            collect (n.children[1].children, block);
            check (block);
            if (!block.failed.empty())
                throw Invalid{};
            return value (Type::kit, n.span, {}, 0, {}, block.values);
        }
        std::set<std::string> names;
        for (size_t i = 0; i + 1 < n.children.size(); ++i) {
            auto& p = n.children[i];
            if (!names.insert (p.text).second)
                error (p.span, "duplicate parameter '" + p.text + "'");
        }
        if ((n.form == Form::effect || n.form == Form::process) && n.children.size() < 2)
            error (n.span, "declaration requires a signal input");
        return std::make_shared<Value> (
            Value{ Type::function, n.span, n.text, 0, {}, {}, &n, &env }
        );
    }
    V
    block (const Node& body, Scope& env) {
        for (auto& n : body.children) {
            if (n.form == Form::ret)
                return eval (n.children[0], env);
            if (n.form == Form::play)
                error (n.span, "play is only allowed at top level");
            auto name = n.text;
            if (env.values.contains (name))
                error (n.span, "duplicate local name '" + name + "'");
            env.values[name] = definition (n, env);
        }
        error (body.span, "missing ret in value block");
    }
    using Arguments = std::vector<std::pair<std::string, V>>;
    Fields
    bind (const Arguments& args, const std::vector<std::string>& names, const Span& s) {
        Fields out;
        size_t i     = 0;
        bool   named = false;
        for (auto& [key, v] : args) {
            if (key.empty() && (named || i >= names.size()))
                error (
                    v->span,
                    named ? "positional argument after named argument" :
                            "too many positional arguments"
                );
            auto name = key.empty() ? names[i++] : key;
            named |= !key.empty();
            if (std::ranges::find (names, name) == names.end())
                error (v->span, "unknown parameter '" + name + "'");
            if (!out.emplace (name, v).second)
                error (v->span, "duplicate argument '" + name + "'");
        }
        (void)s;
        return out;
    }
    V
    invoke (V fn, const Arguments& args, const Span& s) {
        auto& n = *fn->declaration;
        if (std::ranges::find (calling_, &n) != calling_.end())
            error (s, "recursive call to '" + n.text + "'");
        calling_.push_back (&n);
        struct Pop {
            std::vector<const Node*>& v;
            ~Pop () {
                v.pop_back();
            }
        } pop{ calling_ };
        auto&                    env = scope (fn->scope);
        bool                     fx  = n.form == Form::effect;
        std::vector<std::string> names;
        for (size_t i = fx ? 1 : 0; i + 1 < n.children.size(); ++i)
            names.push_back (n.children[i].text);
        auto vals = bind (args, names, s);
        if (fx)
            env.values[n.children.front().text] = value (Type::signal, s, "input");
        for (size_t i = fx ? 1 : 0; i + 1 < n.children.size(); ++i) {
            auto&       p = n.children[i];
            V           def;
            std::string annotation;
            for (auto& ch : p.children) {
                if (ch.form == Form::field)
                    def = eval (ch.children[0], env);
                else
                    annotation = ch.text;
            }
            V v = vals.contains (p.text) ? vals.at (p.text) : def;
            if (!v)
                error (s, "missing argument '" + p.text + "'");
            if (i == 0 && n.form == Form::process) {
                expect (v, Type::signal, v->span);
                if (scalar (v) != Type::number)
                    error (v->span, "expected a dimensionless audio signal");
            }
            auto t = fx && v->type == Type::curve ? scalar (v) : v->type;
            if (v->type == Type::function && annotation == "Sound") {
                v = instantiate (v, s);
                t = v->type;
            }
            if ((def && def->type != t) || (!annotation.empty() && annotation != type_name (t) &&
                                            !(annotation == "Sound" && sound (t)))) {
                auto expected = annotation.empty() ? type_name (def->type) : annotation;
                error (
                    v->span,
                    "expected " + expected + ", found " + type_name (t),
                    expected == "Frequency" ?
                        "use a frequency such as 110_Hz or midi(45)" :
                        "see parameter '" + p.text + "' at " + p.span.source->path.string() + ":" +
                            std::to_string (
                                1 + std::count (
                                        p.span.source->text.begin(),
                                        p.span.source->text.begin() + p.span.begin,
                                        '\n'
                                    )
                            )
                );
            }
            env.values[p.text] = v;
        }
        auto out = block (n.children.back(), env);
        if (n.form == Form::function)
            return out;
        if (n.form == Form::source || n.form == Form::process) {
            expect (out, Type::signal, out->span);
            if (scalar (out) != Type::number)
                error (out->span, "expected a dimensionless audio signal");
            return out;
        }
        if (fx && scalar (out) != Type::number)
            error (out->span, "expected Signal, found " + type_name (out->type));
        if (!fx)
            expect (out, Type::voice, out->span);
        auto result =
            fx ? std::make_shared<Value> (Value{ Type::effect, s, n.text, 0, { out }, {} }) :
                 std::make_shared<Value> (*out);
        result->span        = s;
        result->constructor = fn;
        for (auto& key : names)
            result->arguments[key] = env.values.at (key);
        return result;
    }
    V
    instantiate (V v, const Span& s) {
        if (v->type == Type::function && v->declaration->form == Form::inst)
            return invoke (v, {}, s);
        return v;
    }
    V
    sequence (const Node& n, Scope& env, bool collection = false) {
        std::vector<V> v;
        for (auto& ch : n.children)
            v.push_back (instantiate (eval (ch, env), ch.span));
        if (collection || n.form == Form::array || n.form == Form::tuple)
            return value (n.form == Form::tuple ? Type::tuple : Type::array, n.span, {}, 0, v);
        return pattern (n, env, std::move (v));
    }
    V
    pattern (const Node& n, Scope& env, std::vector<V> v) {
        bool sub = n.form == Form::subdivision;
        if (v.empty())
            error (n.span, sub ? "empty subdivision" : "empty pattern", "use [-] for a silent bar");
        bool matrix = !sub && v.front()->type == Type::pattern;
        for (auto& item : v) {
            if (matrix && item->type == Type::pattern)
                continue;
            if (!matrix &&
                (sound (item->type) || item->type == Type::rest || item->type == Type::subdivision))
                continue;
            error (
                item->span,
                "invalid " + std::string (sub ? "subdivision" : "pattern") + " cell of type " +
                    type_name (item->type),
                "use rows for parallel parts or sub for a divided cell"
            );
        }
        return value (
            sub ? Type::subdivision : Type::pattern,
            n.span,
            matrix ? "matrix" : resolve (env, "grid", n.span)->name,
            0,
            v
        );
    }
    V
    calc (const Node& n, V a, V b) {
        auto op   = n.text;
        bool sig  = a->type == Type::signal || b->type == Type::signal || a->type == Type::curve ||
                    b->type == Type::curve;
        auto left = scalar (a), right = scalar (b);
        if (left > Type::radians || right > Type::radians)
            error (n.span, "expected numeric operands");
        auto t = left;
        if (op == "+" || op == "-") {
            if (left != right)
                error (n.span, "incompatible units in arithmetic");
        } else if (op == "*" && left == Type::number) {
            t = right;
        } else if (op == "/" && left == right) {
            t = Type::number;
        } else if (right != Type::number) {
            error (n.span, "expected a dimensionless factor");
        }
        if (sig) {
            auto signal =
                std::make_shared<Value> (Value{ Type::signal, n.span, op, 0, { a, b }, {} });
            signal->dimension = t;
            return signal;
        }
        if (op == "/" && b->number == 0)
            error (b->span, "division by zero");
        Real x = op == "+" ? a->number + b->number :
                 op == "-" ? a->number - b->number :
                 op == "*" ? a->number * b->number :
                             a->number / b->number;
        if (!std::isfinite (x))
            error (n.span, "arithmetic overflow");
        return value (t, n.span, {}, x);
    }
    V
    points (const Node& n, Scope& env) {
        std::vector<V> points;
        for (auto& ch : n.children) {
            auto p = eval (ch, env);
            if (p->type != Type::tuple || p->items.size() < 2 || p->items.size() > 3)
                error (ch.span, "expected (position, value, transition?)");
            auto x = p->items[0], y = p->items[1];
            if (!duration (x->type) && x->type != Type::number)
                error (x->span, "invalid time coordinate");
            if (x->type == Type::number && (x->number < 0 || x->number > 1))
                error (x->span, "relative position must be in [0, 1]");
            if (y->type > Type::radians)
                error (y->span, "expected a numeric keypoint value");
            if (points.empty()) {
                if (x->number != 0)
                    error (x->span, "first keypoint must be at zero");
            } else {
                auto& prev = points.back()->items;
                if (prev[0]->type != x->type || x->number <= prev[0]->number)
                    error (x->span, "positions must increase in one time scale");
                expect (y, prev[1]->type, y->span);
            }
            if (p->items.size() == 3)
                expect (p->items[2], Type::shape, p->items[2]->span);
            points.push_back (p);
        }
        if (points.empty())
            error (n.span, "expected a keypoint at zero");
        return value (Type::curve, n.span, {}, 0, points);
    }
    V
    sample (V path, const Span& argument, const Span& s) {
        auto file = fs::absolute (s.source->path.parent_path() / path->name).lexically_normal();
        result_.resources.push_back ({ argument, file, false });
        auto sample = value (Type::sample, s, file.string());
        inspect_sample (sample);
        return sample;
    }
    V
    builtin (V fn, const Arguments& args, const Span& s, bool call) {
        auto name = fn->name;
        if (name == "seq") {
            if (!call || args.empty())
                error (s, "expected seq(pattern, ...)");
            std::vector<V> parts;
            for (auto& [k, v] : args) {
                if (!k.empty() || (v->type != Type::pattern && v->type != Type::sequence))
                    error (v->span, "expected a pattern for seq");
                parts.push_back (v);
            }
            return value (Type::sequence, s, {}, 0, parts);
        }
        const auto* parameters = native_parameters (name);
        if (!parameters)
            error (s, "unknown constructor '" + name + "'");
        bool function = name == "sine" || name == "midi" || name == "perc" || name == "delayed" ||
                        name == "_path_join" || name == "_sine" || name == "_saw" ||
                        name == "_triangle" || name == "_pulse" || name == "_lowpass" ||
                        name == "_grains" || name == "_table_osc";
        if (call != function)
            error (s, function ? "use parentheses for a function" : "use braces for a constructor");
        auto f   = bind (args, *parameters, s);
        auto get = [&] (std::string key) {
            if (!f.contains (key))
                error (s, "missing argument '" + key + "'");
            return f.at (key);
        };
        if (name == "_path_join") {
            auto base = get ("base"), path = get ("path");
            expect (base, Type::string, base->span);
            expect (path, Type::string, path->span);
            return value (Type::string, s, (fs::path (base->name) / path->name).string());
        }
        if (name == "midi") {
            auto a = get ("note");
            expect (a, Type::number, a->span);
            return pitch (s, a->number);
        }
        auto optional = [&] (const char* key, Type t, Real n) {
            return f.contains (key) ? f.at (key) : value (t, s, {}, n);
        };
        auto dimension = [&] (V v, Type t) {
            if (scalar (v) != t)
                error (v->span, "expected " + type_name (t) + ", found " + type_name (scalar (v)));
            return v;
        };
        if (name == "_sine" || name == "_saw" || name == "_triangle" || name == "_pulse") {
            auto freq = dimension (get ("freq"), Type::hz);
            if (name == "_sine")
                return value (
                    Type::signal,
                    s,
                    name,
                    0,
                    { freq, dimension (optional ("phase", Type::radians, 0), Type::radians) }
                );
            if (name == "_pulse")
                return value (
                    Type::signal,
                    s,
                    name,
                    0,
                    { freq, dimension (optional ("width", Type::number, 0.5), Type::number) }
                );
            return value (Type::signal, s, name, 0, { freq });
        }
        if (name == "_lowpass") {
            auto in = get ("input");
            expect (in, Type::signal, in->span);
            return value (
                Type::signal,
                s,
                name,
                0,
                { dimension (in, Type::number),
                  dimension (get ("cutoff"), Type::hz),
                  dimension (optional ("resonance", Type::number, 0.707), Type::number) }
            );
        }
        if (name == "_wavetable") {
            auto path = get ("path");
            expect (path, Type::string, path->span);
            auto wav  = sample (path, path->span, s);
            auto size = get ("frame_size");
            expect (size, Type::number, size->span);
            auto frames = inspect_sample (wav).frames;
            if (size->number < 2 || size->number > frames ||
                std::floor (size->number) != size->number ||
                frames % static_cast<unsigned> (size->number))
                error (size->span, "frame_size must divide the WAV into whole waves");
            return value (Type::wavetable, s, wav->name, size->number);
        }
        if (name == "_table_osc") {
            auto table = get ("table");
            expect (table, Type::wavetable, table->span);
            return value (
                Type::signal,
                s,
                name,
                0,
                { table,
                  dimension (get ("freq"), Type::hz),
                  dimension (optional ("position", Type::number, 0), Type::number) }
            );
        }
        if (name == "_grains") {
            auto wav = get ("sample"), position = optional ("position", Type::number, 0);
            auto size = get ("size");
            expect (wav, Type::sample, wav->span);
            if (scalar (position) != Type::number && scalar (position) != Type::seconds)
                error (position->span, "expected a position as a fraction or duration");
            expect (size, Type::seconds, size->span);
            positive (size);
            auto density = dimension (get ("density"), Type::hz);
            auto speed   = dimension (optional ("speed", Type::number, 1), Type::number);
            if (density->type == Type::hz &&
                (density->number < 0 || density->number * size->number > 64))
                error (density->span, "grain density must allow at most 64 overlapping grains");
            return value (
                Type::signal,
                s,
                name,
                0,
                { wav,
                  position,
                  value (Type::number, s, {}, scalar (position) == Type::seconds),
                  size,
                  density,
                  speed }
            );
        }
        if (name == "_voice") {
            auto sig  = dimension (get ("signal"), Type::number);
            auto gain = dimension (optional ("gain", Type::number, 1), Type::number);
            for (auto key : { "length", "envelope" }) {
                if (!f.contains (key))
                    continue;
                auto v = f.at (key);
                if (std::string_view (key) == "length") {
                    if (!duration (v->type))
                        error (v->span, "expected a duration for 'length'");
                    positive (v);
                } else {
                    expect (v, Type::envelope, v->span);
                }
            }
            f.erase ("signal");
            f.erase ("gain");
            return value (
                Type::voice,
                s,
                {},
                0,
                { value (Type::signal, s, "*", 0, { sig, gain }) },
                f
            );
        }
        if (name == "_adsr") {
            for (auto [key, fallback] :
                 { std::pair{ "attack", 0.01 }, { "decay", 0.1 }, { "release", 0.3 } }) {
                auto v = optional (key, Type::seconds, fallback);
                expect (v, Type::seconds, v->span);
                if (v->number < 0)
                    error (v->span, "duration must be nonnegative");
                f[key] = v;
            }
            auto sustain = optional ("sustain", Type::number, 0.7);
            expect (sustain, Type::number, sustain->span);
            if (sustain->number < 0 || sustain->number > 1)
                error (sustain->span, "sustain must be in [0, 1]");
            f["sustain"] = sustain;
            for (auto key : { "attack_shape", "decay_shape", "release_shape" }) {
                if (f.contains (key))
                    expect (f.at (key), Type::shape, f.at (key)->span);
            }
            return value (Type::envelope, s, {}, 0, {}, f);
        }
        if (name == "exponential") {
            auto curve = optional ("curve", Type::number, 0);
            expect (curve, Type::number, curve->span);
            f["curve"] = curve;
            return value (Type::shape, s, name, 0, {}, f);
        }
        if (name == "sine") {
            auto a = get ("freq");
            expect (a, Type::hz, a->span);
            positive (a);
            return value (Type::signal, s, name, 0, { a });
        }
        if (name == "perc") {
            auto a = get ("attack"), b = get ("release");
            for (auto x : { a, b }) {
                expect (x, Type::seconds, x->span);
                positive (x);
            }
            return value (Type::signal, s, name, 0, { a, b });
        }
        if (name == "delayed") {
            auto a = get ("input"), b = get ("delay");
            expect (a, Type::signal, a->span);
            if (scalar (b) != Type::seconds)
                error (b->span, "expected a delay in seconds");
            auto delay_check = [] (V v) {
                if (v->number <= 0 || v->number > 1)
                    error (v->span, "delay must be positive and at most one second");
            };
            if (b->type == Type::curve) {
                for (auto p : b->items)
                    delay_check (p->items[1]);
            } else
                delay_check (b);
            return value (Type::signal, s, name, 0, { a, b });
        }
        if (name == "sample") {
            auto path = get ("path");
            expect (path, Type::string, path->span);
            return sample (path, path->span, s);
        }
        if (name == "clip") {
            if (f.contains ("par") == f.contains ("seq"))
                error (s, "clip requires exactly one of par and seq");
            auto mode   = f.contains ("par") ? "par" : "seq";
            auto layers = f.at (mode);
            expect (layers, Type::array, layers->span);
            if (layers->items.empty())
                error (s, "empty clip");
            for (auto v : layers->items)
                if (!playable (v->type))
                    error (v->span, "expected a playable layer");
            if (f.contains ("dur")) {
                auto d = f.at ("dur");
                if (!duration (d->type))
                    error (d->span, "expected a duration");
                positive (d);
            }
            return value (Type::clip, s, mode, 0, layers->items, f);
        }
        if (name == "bezier") {
            for (auto key : { "out", "in" }) {
                auto p = get (key);
                if (p->type != Type::tuple || p->items.size() != 2)
                    error (p->span, "expected a pair of handle coordinates");
                for (auto x : p->items) {
                    expect (x, Type::number, x->span);
                    if (x->number < 0 || x->number > 1)
                        error (x->span, "handle must be in [0, 1]");
                }
            }
            if (f.at ("out")->items[0]->number > f.at ("in")->items[0]->number)
                error (s, "horizontal handles must be ordered");
        } else if (f.contains ("power")) {
            expect (f.at ("power"), Type::number, s);
            positive (f.at ("power"));
        }
        return value (Type::shape, s, name, 0, {}, f);
    }
    V
    apply (const Node& n, Scope& env) {
        bool call = n.form == Form::call;
        auto fn   = eval (n.children[0], env);
        if (!call && fn->type == Type::builtin && fn->name == "kit") {
            auto& kit = scope (&env);
            for (size_t i = 1; i < n.children.size(); ++i) {
                auto& a = n.children[i];
                if (a.form != Form::field || kit.values.contains (a.text))
                    error (a.span, "expected a unique named kit field");
                kit.values[a.text] = setting (a.text, a.children[0], kit);
            }
            return value (Type::kit, n.span, {}, 0, {}, kit.values);
        }
        Arguments args;
        Fields    props;
        bool      named = false;
        for (size_t i = 1; i < n.children.size(); ++i) {
            auto& arg   = n.children[i];
            bool  field = arg.form == Form::field;
            if (!field && named)
                error (arg.span, "positional argument after named argument");
            named |= field;
            auto  key = field ? arg.text : "";
            auto& x   = field ? arg.children[0] : arg;
            bool  property =
                !call &&
                (playable (fn->type) ||
                 (fn->type == Type::function && fn->declaration->form == Form::inst) ||
                 (fn->type == Type::builtin && (fn->name == "sample" || fn->name == "clip")));
            bool list =
                (property && key == "effects") ||
                ((fn->name == "clip" || fn->type == Type::clip) && (key == "par" || key == "seq"));
            auto v = list && x.form == Form::list ? sequence (x, env, true) : setting (key, x, env);
            if (property &&
                (key == "effects" || key == "length" || key == "stretch" || key == "gate")) {
                if (!props.emplace (key, v).second)
                    error (arg.span, "duplicate field '" + key + "'");
                if (key == "effects") {
                    expect (v, Type::array, x.span);
                    for (auto e : v->items)
                        expect (e, Type::effect, e->span);
                } else if (key == "gate") {
                    if (v->type != Type::gate_cell && v->type != Type::seconds)
                        error (v->span, "expected a duration in seconds or cell for 'gate'");
                    if (v->type == Type::seconds && v->number < 0)
                        error (v->span, "gate must be nonnegative");
                } else if (!duration (v->type))
                    error (
                        x.span,
                        "expected a duration for '" + key + "', found " + type_name (v->type),
                        v->type == Type::hz ? "use _ms for milliseconds" : ""
                    );
                else
                    positive (v);
            } else {
                auto argument  = std::make_shared<Value> (*v);
                argument->span = x.span;
                args.emplace_back (key, argument);
            }
        }
        V out;
        if (fn->type == Type::function) {
            if (call !=
                (fn->declaration->form != Form::inst && fn->declaration->form != Form::effect))
                error (
                    n.span,
                    call ? "use braces for an instrument or effect" :
                           "use parentheses for a function"
                );
            out = invoke (fn, args, n.span);
        } else if (fn->type == Type::builtin || fn->type == Type::shape)
            out = builtin (fn, args, n.span, call);
        else if (!call && fn->type == Type::envelope) {
            auto fields   = fn->fields;
            auto supplied = bind (args, *native_parameters ("_adsr"), n.span);
            for (auto& [key, v] : supplied)
                fields[key] = v;
            out = builtin (
                value (Type::builtin, n.span, "_adsr"),
                Arguments (fields.begin(), fields.end()),
                n.span,
                false
            );
        } else if (!call && fn->constructor && !args.empty()) {
            auto&                    d = *fn->constructor->declaration;
            std::vector<std::string> names;
            for (size_t i = d.form == Form::effect ? 1 : 0; i + 1 < d.children.size(); ++i)
                names.push_back (d.children[i].text);
            auto supplied = bind (args, names, n.span);
            auto saved    = fn->arguments;
            for (auto& [k, v] : supplied)
                saved[k] = v;
            out = invoke (fn->constructor, Arguments (saved.begin(), saved.end()), n.span);
            for (auto& [k, v] : fn->overrides)
                props.try_emplace (k, v);
        } else if (!call && fn->type == Type::clip && !args.empty()) {
            auto saved = fn->fields;
            for (auto k : { "effects", "length" })
                if (saved.contains (k)) {
                    props.try_emplace (k, saved.at (k));
                    saved.erase (k);
                }
            std::set<std::string> seen;
            for (auto& [key, v] : args) {
                if (key.empty() || !seen.insert (key).second)
                    error (v->span, "expected a unique named clip field");
                if (key == "par")
                    saved.erase ("seq");
                else if (key == "seq")
                    saved.erase ("par");
                saved[key] = v;
            }
            out = builtin (
                value (Type::builtin, n.span, "clip"),
                Arguments (saved.begin(), saved.end()),
                n.span,
                false
            );
        } else if (!call && (playable (fn->type) || fn->type == Type::effect)) {
            if (!args.empty())
                error (n.span, "unknown field on " + type_name (fn->type));
            out = fn;
        } else
            error (n.span, "value is not callable");
        if (props.empty())
            return out;
        auto copy  = std::make_shared<Value> (*out);
        copy->span = n.span;
        for (auto& [k, v] : props) {
            if (k == "gate" && (out->type != Type::voice || !out->fields.contains ("envelope")))
                error (v->span, "gate requires a voice with an ADSR envelope");
            if (k == "stretch" && out->type != Type::pattern && out->type != Type::sequence)
                error (v->span, "stretch requires a pattern");
            copy->fields[k]    = v;
            copy->overrides[k] = v;
        }
        return copy;
    }
    V
    eval (const Node& n, Scope& env) {
        switch (n.form) {
            case Form::name:
                return lookup (env, n);
            case Form::number:
                return literal (n);
            case Form::string:
                return value (Type::string, n.span, n.text);
            case Form::rest:
                return value (Type::rest, n.span);
            case Form::list:
            case Form::array:
            case Form::tuple:
            case Form::subdivision:
                return sequence (n, env);
            case Form::unary: {
                auto v = eval (n.children[0], env);
                if (v->type > Type::radians)
                    error (n.span, "expected a number");
                return value (v->type, n.span, {}, -v->number);
            }
            case Form::binary: {
                auto a = eval (n.children[0], env);
                return calc (n, a, eval (n.children[1], env));
            }
            case Form::keypoints:
                return points (n, env);
            case Form::call:
            case Form::construct:
                return apply (n, env);
            case Form::index: {
                auto a = eval (n.children[0], env), i = eval (n.children[1], env);
                expect (a, Type::array, n.span);
                expect (i, Type::number, i->span);
                if (i->number < 0 || i->number >= a->items.size() ||
                    std::floor (i->number) != i->number)
                    error (
                        i->span,
                        "index outside array of length " + std::to_string (a->items.size())
                    );
                return a->items[static_cast<size_t> (i->number)];
            }
            case Form::with: {
                auto p   = n;
                p.form   = Form::name;
                auto kit = lookup (env, p);
                expect (kit, Type::kit, n.span);
                auto& opened  = scope (&env);
                opened.values = kit->fields;
                return block (n.children[0], scope (&opened));
            }
            default:
                error (n.span, "expected an expression");
        }
    }

public:
    explicit Evaluator (const SourceBuffers& buffers) : buffers_ (buffers) {}
    Evaluation
    run (const std::vector<Node>& stmts) {
        Span s{ std::make_shared<Source> (Source{ "<stdlib>", "" }), 0, 0 };
        try {
            auto& native = scope (nullptr);
            for (auto [name, t] : kNative) {
                native.values[std::string (name)] = value (
                    t,
                    s,
                    std::string (t == Type::shape || name == "_perc" ? name.substr (1) : name)
                );
            }
            base_         = &native;
            auto prelude  = load (library_directory() / "prelude.sona", s, &native);
            base_         = &scope (&native);
            base_->values = prelude->fields;
            auto& env     = scope (base_);
            collect (stmts, env);
            check (env);
            bool played = false;
            for (auto& n : stmts) {
                if (n.form != Form::play)
                    continue;
                if (played) {
                    result_.errors.push_back ({ n.span, "only one top-level play is allowed", {} });
                    continue;
                }
                played  = true;
                auto& e = n.children[0];
                V     root;
                if (e.form == Form::list) {
                    auto layers = sequence (e, env, true);
                    if (layers->items.empty())
                        error (e.span, "empty play list");
                    if (std::ranges::any_of (layers->items, [] (V v) {
                            return v->type == Type::rest || v->type == Type::subdivision;
                        }))
                        root = pattern (e, env, layers->items);
                    else
                        root = value (Type::clip, e.span, "par", 0, layers->items);
                } else
                    root = instantiate (eval (e, env), e.span);
                auto t = resolve (env, "tempo", n.span), m = resolve (env, "meter", n.span);
                if (t->type != Type::bpm && t->type != Type::cps)
                    error (n.span, "expected BPM or CPS for tempo");
                expect (m, Type::meter, n.span);
                result_.composition = arrange (
                    root,
                    { t->number, t->type == Type::cps, m->items[0]->number, m->items[1]->number },
                    result_.warnings
                );
            }
        } catch (const Diagnostic& d) {
            result_.errors.push_back (d);
        } catch (Invalid&) {
        } catch (const fs::filesystem_error& e) {
            result_.errors.push_back ({ s, e.what(), {} });
        }
        if (!result_.errors.empty())
            result_.composition.reset();
        return std::move (result_);
    }
};
}  // namespace
Evaluation
evaluate (const std::vector<Node>& stmts, const SourceBuffers& buffers) {
    return Evaluator{ buffers }.run (stmts);
}
}  // namespace sona::lang
