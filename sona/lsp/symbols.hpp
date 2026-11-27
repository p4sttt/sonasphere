#pragma once
#include "sona/language.hpp"

namespace sona::lsp
{
struct Completion {
    int         kind;
    std::string detail{}, insert_text{};
    bool        import_fx = false;
};
struct Symbols {
    std::map<std::string, Completion> completions;
    std::optional<lang::Span>         definition;
};
Symbols complete (lang::Source, size_t offset, const lang::SourceBuffers&);
Symbols symbols (const lang::Program&, size_t offset, const lang::SourceBuffers&);
}  // namespace sona::lsp
