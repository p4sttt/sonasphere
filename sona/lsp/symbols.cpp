#include "symbols.hpp"
#include <deque>
#include <set>

namespace sona::lsp
{
using namespace lang;
namespace
{
using Env = std::map<std::string, struct Binding>;
struct Binding {
    const Node*         node = nullptr;
    const Env*          env  = nullptr;
    std::optional<Span> location{};
    std::string_view    native{};
};
bool
declares (const Node& n) {
    return n.form == Form::function || n.form == Form::source || n.form == Form::process ||
           n.form == Form::inst || n.form == Form::effect || n.form == Form::assignment ||
           n.form == Form::context || n.form == Form::import;
}
bool
contains (const Span& span, size_t at) {
    return span.begin <= at && at <= span.end;
}
std::string
spelling (const Span& span) {
    return span.source->text.substr (span.begin, span.end - span.begin);
}
Binding
find (const Env& env, const std::string& name) {
    auto it = env.find (name);
    return it == env.end() ? Binding{} : it->second;
}
Binding
binding (const Node& n, const Env& env) {
    return { &n, &env, n.identifiers.empty() ? n.span : n.identifiers.front() };
}
int
kind (const Binding& b) {
    if (b.node) {
        switch (b.node->form) {
            case Form::inst:
            case Form::effect:
            case Form::source:
            case Form::process:
            case Form::function:
                return 3;
            case Form::import:
            case Form::context:
                return 9;
            case Form::field:
                return 5;
            default:
                break;
        }
    }
    return 6;
}

std::string
effect_signature (const Node& effect) {
    std::string text = "effect " + effect.text + "(";
    for (size_t i = 1; i + 1 < effect.children.size(); ++i) {
        if (i > 1)
            text += ", ";
        text += spelling (effect.children[i].span);
    }
    return text + ")";
}

class Lookup {
    const SourceBuffers&                     buffers_;
    std::deque<Env>                          scopes_;
    Env                                      base_;
    std::map<std::filesystem::path, Program> programs_;
    std::map<std::filesystem::path, Env>     exports_;
    std::set<const Node*>                    visiting_;
    const size_t                             at_;
    Symbols                                  result_;
    bool                                     completing_;

    Env&
    scope (const Env& parent) {
        return scopes_.emplace_back (parent);
    }

    Env
    declarations (const std::vector<Node>& nodes, Env& env) {
        Env own;
        for (const auto& n : nodes)
            if (declares (n))
                own.try_emplace (n.text, binding (n, env));
        for (const auto& [name, b] : own)
            env[name] = b;
        return own;
    }
    const Env&
    module (const std::filesystem::path& path) {
        auto [it, fresh] = exports_.try_emplace (path);
        if (fresh) {
            auto parsed = module_program (path, buffers_);
            if (!parsed)
                return it->second;
            auto& program = programs_.emplace (path, std::move (*parsed)).first->second;
            it->second    = declarations (program.statements, scope (base_));
        }
        return it->second;
    }
    Binding
    resolve (const Node& path, const Env& env) {
        Binding value;
        for (size_t i = 0; i < path.identifiers.size(); ++i) {
            auto name = spelling (path.identifiers[i]);
            value     = i == 0 ? find (env, name) : find (members (value), name);
        }
        return value;
    }
    Env&
    opened (const Node& target, const Env& env) {
        auto& local = scope (env);
        for (auto& [name, b] : members (resolve (target, env)))
            local[name] = b;
        return local;
    }
    Env
    members (Binding b) {
        if (!b.node || !visiting_.insert (b.node).second)
            return {};
        struct Guard {
            std::set<const Node*>& seen;
            const Node*            node;
            ~Guard () {
                seen.erase (node);
            }
        } guard{ visiting_, b.node };
        const auto& n   = *b.node;
        const auto& env = *b.env;
        if (n.form == Form::import) {
            Env fields = module (module_path (n, buffers_));
            for (size_t i = 1; i < n.children.size(); ++i)
                fields = members (find (fields, n.children[i].text));
            return fields;
        }
        if (n.form == Form::context)
            return declarations (n.children[1].children, opened (n.children[0], env));
        if (n.form == Form::field || n.form == Form::assignment)
            return members (binding (n.children[0], env));
        if (n.form == Form::name)
            return members (resolve (n, env));
        Env fields;
        if (is_kit (n, env)) {
            const Env* local = &env;
            for (size_t i = 1; i < n.children.size(); ++i) {
                const auto& field = n.children[i];
                if (field.form != Form::field)
                    continue;
                auto bfield        = binding (field, *local);
                fields[field.text] = bfield;
                auto& next         = scope (*local);
                next[field.text]   = bfield;
                local              = &next;
            }
        }
        return fields;
    }
    bool
    is_kit (const Node& n, const Env& env) {
        return n.form == Form::construct && n.children[0].form == Form::name &&
               n.children[0].text == "kit" && !find (env, "kit").node;
    }
    void
    suggest (const Env& env, bool keywords = true) {
        result_.completions.clear();
        for (auto& [name, b] : env) {
            auto& item = result_.completions[name];
            item.kind  = kind (b);
            if (completing_ && b.node && b.node->form == Form::effect)
                item.detail = effect_signature (*b.node);
        }
        if (keywords)
            for (auto word : { "fn",
                               "effect",
                               "inst",
                               "source",
                               "process",
                               "import",
                               "as",
                               "play",
                               "ret",
                               "with",
                               "array",
                               "sub",
                               "keypoints" })
                result_.completions.emplace (word, 14);
    }
    void
    reference (const Node& n, const Env& env) {
        Binding value;
        for (size_t i = 0; i < n.identifiers.size(); ++i) {
            auto& part = n.identifiers[i];
            auto  name = spelling (part);
            if (i == 0)
                value = find (env, name);
            else {
                auto fields = members (value);
                if (contains (part, at_))
                    suggest (fields, false);
                value = find (fields, name);
            }
            if (contains (part, at_)) {
                result_.definition = value.location;
                return;
            }
        }
    }
    // follow the source declaration without evaluating the buffer or constructing a sound.
    struct Origin {
        Binding binding;
        bool    applied = false;

        bool
        pattern () const {
            return (binding.node && binding.node->form == Form::list) ||
                   (applied && binding.native == "seq");
        }
        bool
        playable () const {
            return pattern() || binding.native == "clip" || binding.native == "sample" ||
                   (binding.node && binding.node->form == Form::inst);
        }
    };
    Origin
    origin (Binding b) {
        std::set<const Node*> seen;
        bool                  applied = false;
        while (b.node) {
            const auto& n = *b.node;
            if (!seen.insert (&n).second)
                return {};
            const auto& env = *b.env;
            if (n.form == Form::name)
                b = resolve (n, env);
            else if (n.form == Form::field || n.form == Form::assignment)
                b = binding (n.children.front(), env);
            else if (n.form == Form::call || n.form == Form::construct) {
                applied = true;
                b       = binding (n.children.front(), env);
            } else if (n.form == Form::import && n.children.size() > 1) {
                b = find (module (module_path (n, buffers_)), n.children[1].text);
                for (size_t i = 2; i < n.children.size(); ++i)
                    b = find (members (b), n.children[i].text);
            } else
                break;
        }
        return { b, applied };
    }

    void
    argument_names (const Node& call, const Node& slot, const Origin& target) {
        const auto& [b, applied] = target;
        std::vector<std::pair<std::string, std::string>> parameters;
        const bool                                       braces = call.form == Form::construct;
        if (b.node) {
            const auto& decl = *b.node;
            if (decl.form == Form::inst || decl.form == Form::effect ||
                decl.form == Form::function || decl.form == Form::source ||
                decl.form == Form::process) {
                const bool function = decl.form != Form::inst && decl.form != Form::effect;
                if (braces == function || (applied && function))
                    return;
                for (size_t i = decl.form == Form::effect ? 1 : 0; i + 1 < decl.children.size();
                     ++i) {
                    const auto& param = decl.children[i];
                    parameters.emplace_back (param.text, spelling (param.span));
                }
            }
        } else {
            auto name = b.native;
            if (name == "_fadein" || name == "_fadeout" || name == "_perc")
                name.remove_prefix (1);
            const bool constructor = name == "clip" || name == "sample" || name == "fadein" ||
                                     name == "fadeout" || name == "bezier" ||
                                     name == "exponential" || name == "_voice" || name == "_adsr" ||
                                     name == "_wavetable";
            if (constructor == braces &&
                (!applied || name == "clip" || name == "fadein" || name == "fadeout"))
                if (auto names = native_parameters (name))
                    for (auto& param : *names)
                        parameters.emplace_back (param, std::string (name));
        }
        size_t                positional = 0;
        std::set<std::string> used;
        for (size_t i = 1; i < call.children.size(); ++i) {
            const auto& arg = call.children[i];
            if (&arg == &slot)
                continue;
            if (arg.form == Form::field)
                used.insert (arg.text);
            else if (arg.span.end <= slot.span.begin)
                ++positional;
        }
        for (size_t i = 0; i < std::min (positional, parameters.size()); ++i)
            used.insert (parameters[i].first);
        if (braces && target.playable()) {
            parameters.emplace_back ("effects", "effects = [ … ]");
            parameters.emplace_back ("length", "length");
            if (target.pattern())
                parameters.emplace_back ("stretch", "stretch");
        }
        for (auto& [name, detail] : parameters) {
            if (used.contains (name))
                continue;
            result_.completions[name] = { 5,
                                          detail,
                                          slot.form == Form::field ? name : name + " = " };
        }
    }

    void
    effect_names (const Node& ref, const Env& env, bool has_braces) {
        result_.completions.clear();
        auto add = [&] (const std::string& name, Binding candidate, bool import_fx = false) {
            auto [b, applied] = origin (candidate);
            if (!b.node || b.node->form != Form::effect)
                return;
            result_.completions[name] = { applied ? 6 : 3,
                                          effect_signature (*b.node) +
                                              (import_fx ? " (import fx)" : ""),
                                          applied || has_braces ? name : name + " {}",
                                          import_fx };
        };
        auto    library_fx   = source_path (library_directory() / "fx.sona");
        auto    local_fx     = source_path (ref.span.source->path.parent_path() / "fx.sona");
        bool    offer_import = !env.contains ("fx") && ref.span.source->path != library_fx &&
                               (local_fx == library_fx || (!buffers_.contains (local_fx) &&
                                                           !std::filesystem::exists (local_fx)));
        Binding parent;
        for (size_t i = 0; i < ref.identifiers.size(); ++i) {
            const auto& part = ref.identifiers[i];
            if (contains (part, at_)) {
                if (i > 0) {
                    for (auto& [name, b] : members (parent))
                        add (name, b);
                    if (offer_import && i == 1 && spelling (ref.identifiers.front()) == "fx")
                        for (auto& [name, b] : module (library_fx))
                            add (name, b, true);
                } else {
                    for (auto& [name, b] : env) {
                        add (name, b);
                        if (b.node && b.node->form == Form::import) {
                            if (b.node->children.size() == 1 &&
                                module_path (*b.node, buffers_) == library_fx)
                                offer_import = false;
                            for (auto& [member, child] : members (b))
                                add (name + "::" + member, child);
                        }
                    }
                    if (offer_import)
                        for (auto& [name, b] : module (library_fx))
                            add ("fx::" + name, b, true);
                }
                return;
            }
            auto name = spelling (part);
            parent    = i ? find (members (parent), name) : find (env, name);
        }
    }
    void
    inspect (const Node& n, const Env& env) {
        suggest (env);
        if (n.form == Form::name) {
            reference (n, env);
            return;
        }
        if (n.form == Form::import) {
            auto path   = module_path (n, buffers_);
            auto fields = module (path);
            if (contains (n.children.front().span, at_) && programs_.contains (path))
                result_.definition = Span{ std::make_shared<Source> (Source{ path, "" }), 0, 0 };
            for (size_t i = 1; i < n.children.size(); ++i) {
                auto b = find (fields, n.children[i].text);
                if (contains (n.children[i].span, at_)) {
                    suggest (fields, false);
                    result_.definition = b.location;
                    return;
                }
                fields = members (b);
            }
            return;
        }
        if (n.form == Form::with || n.form == Form::context) {
            auto& target = n.form == Form::with ? n : n.children.front();
            auto& body   = n.children.back();
            if (!contains (body.span, at_)) {
                reference (target, env);
                return;
            }
            auto& local = opened (target, env);
            if (n.form == Form::context)
                declarations (body.children, local);
            inspect (body, local);
            return;
        }
        if (n.form == Form::block || is_kit (n, env) || n.form == Form::function ||
            n.form == Form::inst || n.form == Form::effect || n.form == Form::source ||
            n.form == Form::process) {
            const Env* local = &env;
            for (const auto& ch : n.children) {
                if (contains (ch.span, at_)) {
                    inspect (ch, *local);
                    return;
                }
                if (ch.span.end < at_ &&
                    (declares (ch) || ch.form == Form::parameter || ch.form == Form::field)) {
                    auto& next    = scope (*local);
                    next[ch.text] = binding (ch, *local);
                    local         = &next;
                }
            }
            suggest (*local);
            return;
        }
        if (completing_ && (n.form == Form::call || n.form == Form::construct)) {
            for (size_t i = 1; i < n.children.size(); ++i) {
                const auto& arg = n.children[i];
                if (!contains (arg.span, at_))
                    continue;
                const auto target = origin (binding (n.children.front(), env));
                if ((arg.form == Form::field || arg.form == Form::name) &&
                    arg.identifiers.size() == 1 && contains (arg.identifiers.front(), at_)) {
                    if (arg.form == Form::field)
                        result_.completions.clear();
                    argument_names (n, arg, target);
                    return;
                }
                if (n.form == Form::construct && target.playable() && arg.form == Form::field &&
                    arg.text == "effects" && arg.children.front().form == Form::list) {
                    for (const auto& item : arg.children.front().children) {
                        bool        constructed = item.form == Form::construct;
                        const auto& ref         = constructed ? item.children.front() : item;
                        if (ref.form == Form::name && contains (ref.span, at_)) {
                            effect_names (ref, env, constructed);
                            return;
                        }
                    }
                }
                break;
            }
        }
        if ((n.form == Form::call || n.form == Form::construct) &&
            n.children.front().form == Form::name) {
            auto callee = resolve (n.children.front(), env);
            for (const auto& arg : n.children) {
                if (arg.form != Form::field || !contains (arg.identifiers.front(), at_))
                    continue;
                if (callee.node) {
                    for (const auto& param : callee.node->children) {
                        if (param.form == Form::parameter && param.text == arg.text)
                            result_.definition = param.identifiers.front();
                    }
                }
                return;
            }
        }
        for (auto& part : n.identifiers)
            if (contains (part, at_))
                result_.definition = part;
        for (auto& ch : n.children)
            if (contains (ch.span, at_)) {
                inspect (ch, env);
                return;
            }
    }

public:
    Lookup (size_t at, const SourceBuffers& buffers, bool completing = false) :
        buffers_ (buffers), at_ (at), completing_ (completing) {}
    Symbols
    run (const Program& program) {
        for (auto name : native_names())
            base_.emplace (name, Binding{ nullptr, nullptr, {}, name });
        auto prelude = module (source_path (library_directory() / "prelude.sona"));
        for (auto& [name, b] : prelude)
            base_[name] = b;
        auto& env = scope (base_);
        declarations (program.statements, env);
        suggest (env);
        for (auto& n : program.statements)
            if (contains (n.span, at_)) {
                inspect (n, env);
                break;
            }
        return std::move (result_);
    }
};
}  // namespace
Symbols
symbols (const Program& program, size_t offset, const SourceBuffers& buffers) {
    return Lookup (offset, buffers).run (program);
}
Symbols
complete (Source source, size_t offset, const SourceBuffers& buffers) {
    // a name at the cursor gives the real parser a value even in an empty argument or list.
    auto& text = source.text;
    auto  word = [] (char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '_';
    };
    size_t begin = offset, end = offset;
    while (begin && word (text[begin - 1]))
        --begin;
    while (end < text.size() && word (text[end]))
        ++end;
    constexpr std::string_view probe = "__sona_completion";
    text.replace (begin, end - begin, probe);
    auto result = Lookup (begin + 1, buffers, true).run (parse (std::move (source)));
    result.completions.erase (std::string (probe));
    return result;
}
}  // namespace sona::lsp
