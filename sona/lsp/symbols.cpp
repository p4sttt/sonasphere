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
};
bool
declares (const Node& n) {
    return n.form == Form::function || n.form == Form::instrument || n.form == Form::effect ||
           n.form == Form::assignment || n.form == Form::context || n.form == Form::import;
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
            case Form::instrument:
            case Form::effect:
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

class Lookup {
    const SourceBuffers&                     buffers_;
    std::deque<Env>                          scopes_;
    Env                                      base_;
    std::map<std::filesystem::path, Program> programs_;
    std::map<std::filesystem::path, Env>     exports_;
    std::set<const Node*>                    visiting_;
    const size_t                             at_;
    Symbols                                  result_;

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
        for (auto& [name, b] : env)
            result_.completions.emplace (name, kind (b));
        if (keywords)
            for (auto word : { "fn",
                               "effect",
                               "instrument",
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
            n.form == Form::instrument || n.form == Form::effect) {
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
    Lookup (size_t at, const SourceBuffers& buffers) : buffers_ (buffers), at_ (at) {}
    Symbols
    run (const Program& program) {
        for (auto name : native_names())
            base_.emplace (name, Binding{});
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
}  // namespace sona::lsp
